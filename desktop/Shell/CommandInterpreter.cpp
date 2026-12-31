// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "CommandInterpreter.hpp"
#include "BSVersion.hpp"
#include "MachIPC.hpp"
#include "MachOEmulator.hpp"
#include "MachOLoader.hpp"
#include "OsxNetBridge.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace bosx::shell {

namespace {
constexpr size_t MAX_OUTPUT_LINES = 2000;
using Lines = CommandInterpreter::Lines;

// Splits text into terminal lines, replacing control characters.
void appendText(Lines& out, const std::string& text) {
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (out.size() >= MAX_OUTPUT_LINES) {
            out.push_back("... output truncated");
            return;
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        for (char& c : line) if (static_cast<unsigned char>(c) < 32 && c != '\t') c = '?';
        out.push_back(line);
    }
}

std::string hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%llx", static_cast<unsigned long long>(v));
    return b;
}

Lines describeMachO(const std::string& path) {
    const auto parsed = kernel::macho::parseMachO64File(path);
    if (!parsed.valid) return {"macho: not a 64-bit Mach-O file: " + path};
    Lines out;
    out.push_back("Mach-O 64 [" + path + "]: arch=" + parsed.archName + (parsed.isUniversalFat ? " (universal)" : "") +
        " entry=" + (parsed.hasEntry ? hex(parsed.entryVaddr) : "none") + " segments=" + std::to_string(parsed.segmentCount) +
        " dylibs=" + std::to_string(parsed.dylibs.size()));
    for (const auto& seg : parsed.segments) {
        char b[192];
        std::snprintf(b, sizeof(b), "  [LC_SEGMENT_64] %-12s vm=0x%llx size=0x%llx", seg.name.c_str(),
            static_cast<unsigned long long>(seg.vmaddr), static_cast<unsigned long long>(seg.vmsize));
        out.push_back(b);
    }
    for (const auto& dl : parsed.dylibs) out.push_back("  [LC_LOAD_DYLIB] " + dl);
    return out;
}

Lines runGuest(const std::string& path) {
    kernel::emu::MachOUserSandbox sandbox;
    const auto res = path.empty() ? sandbox.runBuiltInDemo() : sandbox.runMachOFile(path);
    Lines out;
    appendText(out, res.stdoutLog);
    std::string status = "[" + (path.empty() ? std::string("built-in demo") : path) + ": ";
    if (res.ok) status += "exit status " + std::to_string(res.exitCode);
    else status += std::string(stopReasonName(res.stopReason)) + (res.stopDetail.empty() ? "" : ": " + res.stopDetail);
    if (res.instructionsExecuted) status += ", " + std::to_string(res.instructionsExecuted) + " instructions";
    out.push_back(status + "]");
    return out;
}

Lines httpGet(std::string url) {
    if (url.rfind("https://", 0) == 0) return {"curl: https is not supported (the network stack has no TLS); try http://"};
    if (url.rfind("http://", 0) == 0) url = url.substr(7);
    const size_t slash = url.find('/');
    const std::string host = url.substr(0, slash);
    const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
    if (host.find(':') != std::string::npos) return {"curl: only port 80 is supported"};
    std::vector<char> buf(256 * 1024);
    const int n = net_http_get(host.c_str(), path.c_str(), buf.data(), static_cast<int>(buf.size()));
    if (n == -1) return {"curl: could not resolve host: " + host};
    if (n == -2) return {"curl: could not connect to " + host + " port 80"};
    if (n == -3) return {"curl: malformed or overlong URL"};
    if (n <= 0) return {"curl: empty reply from server"};
    const std::string reply(buf.data(), static_cast<size_t>(n));
    Lines out;
    const size_t body = reply.find("\r\n\r\n");
    if (body == std::string::npos) {
        appendText(out, reply);
        return out;
    }
    out.push_back("[" + reply.substr(0, reply.find("\r\n")) + "]");
    appendText(out, reply.substr(body + 4));
    return out;
}

const char* const HELP[] = {
    "Files:    ls [dir]  cd [dir]  pwd  cat <file>  open <file>",
    "Mach-O:   macho [file]      inspect a Mach-O binary",
    "          run-macho [file]  run an arm64 Mach-O in the sandbox (no file: built-in demo)",
    "Kernel:   ps  ipc-demo",
    "Network:  ifconfig  nslookup <host>  curl <http-url>",
    "Other:    echo  date  uname  version  help  clear",
};
} // namespace

bool loadTextFile(const fs::path& path, std::string& out, std::string& error) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) { error = "is a directory"; return false; }
    if (!fs::exists(path, ec)) { error = "no such file"; return false; }
    if (!fs::is_regular_file(path, ec)) { error = "not a regular file"; return false; }
    const auto size = fs::file_size(path, ec);
    if (ec) { error = "cannot read"; return false; }
    if (size > MAX_TEXT_FILE) { error = "file is larger than 1 MB"; return false; }
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "cannot read"; return false; }
    std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (in.bad()) { error = "cannot read"; return false; }
    if (data.find('\0') != std::string::npos) { error = "not a text file"; return false; }
    out = std::move(data);
    return true;
}

bool saveTextFile(const fs::path& path, const std::string& text, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) { error = "cannot write"; return false; }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) { error = "write failed"; return false; }
    return true;
}

bool splitCommand(const std::string& line, std::vector<std::string>& out, std::string& error) {
    out.clear();
    std::string cur;
    bool inWord = false;
    char quote = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quote) {
            if (c == quote) quote = 0;
            else if (c == '\\' && quote == '"' && i + 1 < line.size()) cur.push_back(line[++i]);
            else cur.push_back(c);
        } else if (c == '\'' || c == '"') {
            quote = c;
            inWord = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            cur.push_back(line[++i]);
            inWord = true;
        } else if (c == ' ' || c == '\t') {
            if (inWord) out.push_back(cur);
            cur.clear();
            inWord = false;
        } else {
            cur.push_back(c);
            inWord = true;
        }
    }
    if (quote) { error = "unmatched quote"; return false; }
    if (inWord) out.push_back(cur);
    return true;
}

CommandInterpreter::CommandInterpreter(std::string selfPath) : selfPath_(std::move(selfPath)) {
    std::error_code ec;
    cwd_ = fs::current_path(ec);
    if (ec) cwd_ = "/";
    if (!selfPath_.empty()) selfPath_ = fs::absolute(selfPath_, ec).string();
}

fs::path CommandInterpreter::resolve(const std::string& arg) const {
    fs::path p(arg);
    if (arg == "~" || arg.rfind("~/", 0) == 0) {
        if (const char* home = std::getenv("HOME")) p = fs::path(home) / (arg.size() > 2 ? arg.substr(2) : "");
    }
    return (p.is_absolute() ? p : cwd_ / p).lexically_normal();
}

void CommandInterpreter::start(std::function<Lines()> fn) {
    job_ = std::async(std::launch::async, std::move(fn));
}

Lines CommandInterpreter::poll() {
    if (!job_.valid() || job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
    try {
        return job_.get();
    } catch (const std::exception& e) {
        return {std::string("error: ") + e.what()};
    }
}

CommandInterpreter::Result CommandInterpreter::execute(const std::string& line) {
    Result r;
    std::vector<std::string> args;
    std::string error;
    if (!splitCommand(line, args, error)) { r.lines.push_back("bosx: " + error); return r; }
    if (args.empty()) return r;

    const std::string cmd = args[0];
    const std::string arg = args.size() > 1 ? args[1] : "";
    auto say = [&](std::string s) { r.lines.push_back(std::move(s)); };
    std::error_code ec;

    if (cmd == "help") {
        for (const char* h : HELP) say(h);
    } else if (cmd == "clear") {
        r.clear = true;
    } else if (cmd == "uname") {
        say("BriansSoftwareOSX " BOSX_VERSION " Clean-Room Kernel (AGPL-3.0-or-later)");
    } else if (cmd == "version") {
        say("BriansSoftwareOSX v" BOSX_VERSION " (Aqua Compositor + Spotlight + BSAppKit)");
    } else if (cmd == "echo") {
        std::string s;
        for (size_t i = 1; i < args.size(); ++i) s += (i > 1 ? " " : "") + args[i];
        say(s);
    } else if (cmd == "date") {
        const std::time_t now = std::time(nullptr);
        char b[64];
        std::strftime(b, sizeof(b), "%a %b %d %H:%M:%S %Z %Y", std::localtime(&now));
        say(b);
    } else if (cmd == "pwd") {
        say(cwd_.string());
    } else if (cmd == "cd") {
        const fs::path target = resolve(arg.empty() ? "~" : arg);
        if (!fs::is_directory(target, ec)) say("cd: not a directory: " + target.string());
        else {
            cwd_ = fs::canonical(target, ec);
            if (ec) cwd_ = target;
        }
    } else if (cmd == "ls") {
        const fs::path target = arg.empty() ? cwd_ : resolve(arg);
        if (!fs::is_directory(target, ec)) {
            say(fs::exists(target, ec) ? target.filename().string() : "ls: no such file or directory: " + target.string());
        } else {
            for (fs::directory_iterator it(target, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code typeEc;
                say(it->path().filename().string() + (it->is_directory(typeEc) ? "/" : ""));
            }
            if (ec) say("ls: cannot read " + target.string() + ": " + ec.message());
            else std::sort(r.lines.begin(), r.lines.end());
        }
    } else if (cmd == "cat") {
        std::string text;
        if (arg.empty()) say("usage: cat <file>");
        else if (!loadTextFile(resolve(arg), text, error)) say("cat: " + arg + ": " + error);
        else appendText(r.lines, text);
    } else if (cmd == "open") {
        if (arg.empty()) say("usage: open <file>");
        else if (!fs::exists(resolve(arg), ec)) say("open: no such file: " + arg);
        else if (onOpen) onOpen(resolve(arg));
    } else if (cmd == "macho") {
        if (arg.empty() && selfPath_.empty()) say("usage: macho <file>");
        else r.lines = describeMachO(arg.empty() ? selfPath_ : resolve(arg).string());
    } else if (cmd == "ps") {
        say("  PID  PRI   SLICES  COMMAND");
        for (const auto& t : kernel::ipc::MachKernelIPC::shared().tasks()) {
            char b[160];
            std::snprintf(b, sizeof(b), "%5u  %3d  %7llu  %s", t.pid, t.priority,
                static_cast<unsigned long long>(t.scheduledSlices), t.name.c_str());
            say(b);
        }
    } else if (cmd == "ipc-demo") {
        using namespace kernel::ipc;
        auto& ipc = MachKernelIPC::shared();
        const uint32_t server = ipc.spawnTask("com.bosx.FinderServer", 37);
        const uint32_t client = ipc.spawnTask("com.bosx.FinderClient", 31);
        MachPortName port = 0;
        MachMessage rx{};
        const bool ok = ipc.allocatePort(server, MACH_PORT_RIGHT_RECEIVE, port) == KERN_SUCCESS &&
            ipc.sendMessage({port, 0, 1001, client, "kCFRunLoopWakeUp"}) == KERN_SUCCESS &&
            ipc.receiveMessage(server, port, rx) == KERN_SUCCESS && rx.payload == "kCFRunLoopWakeUp";
        ipc.terminateTask(client);
        ipc.terminateTask(server);
        say(ok ? "Mach IPC round trip OK: PID " + std::to_string(client) + " -> port " + hex(port) + " -> PID " +
                     std::to_string(server) + ". Details: Activity Monitor > Mach IPC & Tasks."
               : "Mach IPC round trip FAILED");
    } else if (cmd == "run-macho" || cmd == "ifconfig" || cmd == "nslookup" || cmd == "curl") {
        if (busy()) { say(cmd + ": another command is still running"); return r; }
        if ((cmd == "nslookup" || cmd == "curl") && arg.empty()) { say("usage: " + cmd + (cmd == "curl" ? " <http-url>" : " <host>")); return r; }
        if (cmd == "run-macho") {
            const std::string path = arg.empty() ? "" : resolve(arg).string();
            start([path] { return runGuest(path); });
        } else if (cmd == "curl") {
            start([arg] { return httpGet(arg); });
        } else if (cmd == "nslookup") {
            start([arg]() -> Lines {
                char ip[20] = {0};
                if (!net_nslookup(arg.c_str(), ip)) return {"nslookup: cannot find " + arg};
                return {"Server:   10.0.2.3", "Name:     " + arg, "Address:  " + std::string(ip)};
            });
        } else {
            start([]() -> Lines {
                const NetStatus s = net_status();
                return {"en0: " + std::string(s.dhcpBound ? "up (DHCP)" : "up (static fallback)"),
                        "  ether " + s.mac, "  inet " + s.localIp + " netmask 255.255.255.0",
                        "  gateway " + s.gatewayIp + "  dns " + s.dnsIp};
            });
        }
    } else {
        say("bosx: command not found: " + cmd);
    }
    return r;
}

} // namespace bosx::shell
