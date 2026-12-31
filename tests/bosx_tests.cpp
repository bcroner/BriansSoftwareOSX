// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOLoader.hpp"
#include "MachOEmulator.hpp"
#include "Arm64Assembler.hpp"
#include "MachIPC.hpp"
#include "BSFoundation.hpp"
#include "BSVersion.hpp"
#include "CommandInterpreter.hpp"
#include "HostGateway.hpp"
#include "OsxNetBridge.hpp"
#include "../kernel/ipc/KernelIPC.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace fs = std::filesystem;
using bosx::kernel::emu::MachOUserSandbox;
using bosx::kernel::emu::StopReason;
using bosx::kernel::emu::assembleArm64Text;

#define BOSX_ASSERT(cond, msg) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
            return 1; \
        } \
    } while (0)

int testMachOParser() {
    bosx::kernel::macho::MachHeader64 hdr{};
    hdr.magic = bosx::kernel::macho::MH_MAGIC_64;
    hdr.cputype = bosx::kernel::macho::CPU_TYPE_ARM64;
    hdr.ncmds = 1;
    hdr.sizeofcmds = sizeof(bosx::kernel::macho::SegmentCommand64);

    bosx::kernel::macho::SegmentCommand64 seg{};
    seg.cmd = bosx::kernel::macho::LC_SEGMENT_64;
    seg.cmdsize = sizeof(bosx::kernel::macho::SegmentCommand64);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = 0x100000000ULL;
    seg.vmsize = 0x4000ULL;
    seg.nsects = 2;

    std::vector<uint8_t> image(sizeof(hdr) + sizeof(seg), 0);
    std::memcpy(image.data(), &hdr, sizeof(hdr));
    std::memcpy(image.data() + sizeof(hdr), &seg, sizeof(seg));

    auto parsed = bosx::kernel::macho::parseMachO64(image.data(), image.size());
    BOSX_ASSERT(parsed.valid, "Expected valid Mach-O 64 header");
    BOSX_ASSERT(parsed.archName == "arm64", "Expected arm64 architecture");
    BOSX_ASSERT(parsed.segmentCount == 1, "Expected 1 LC_SEGMENT_64");
    BOSX_ASSERT(parsed.segments[0].name == "__TEXT", "Expected __TEXT segment");
    return 0;
}

int testArm64AssemblerAndSandbox() {
    const char* asmSrc = R"(
        MOVZ X7, #0
        loop:
        LDRB W8, [X1, #0]
        CBZ X8, done
        ADD X7, X7, #1
        ADD X1, X1, #1
        CMP X7, #64
        B.LT loop
        done:
        MOVZ X0, #0
        MOVZ X16, #1
        SVC #0x80
    )";

    auto assembled = bosx::kernel::emu::assembleArm64Text(asmSrc);
    BOSX_ASSERT(assembled.ok, "Expected ARM64 assembly to succeed");

    bosx::kernel::emu::MachOUserSandbox sandbox;
    auto res = sandbox.runCustomCode(assembled.machineCode, "BriansSoftwareOSX");
    BOSX_ASSERT(res.ok, "Expected sandbox execution to succeed");
    BOSX_ASSERT(res.exitCode == 0, "Expected exit code 0");
    BOSX_ASSERT(res.finalCpu.x[7] == 17, "Expected strlen('BriansSoftwareOSX') == 17 in X7");
    return 0;
}

int testMachIPC() {
    auto& ipc = bosx::kernel::ipc::MachKernelIPC::shared();
    ipc.reset();

    uint32_t clientPid = ipc.spawnTask("com.bosx.TestClient", 31);
    bosx::kernel::ipc::MachPortName port = 0;
    auto rcAlloc = ipc.allocatePort(100, bosx::kernel::ipc::MACH_PORT_RIGHT_RECEIVE, port);
    BOSX_ASSERT(rcAlloc == bosx::kernel::ipc::KERN_SUCCESS, "Expected mach_port_allocate KERN_SUCCESS");

    bosx::kernel::ipc::MachMessage tx{port, 0, 777, clientPid, "ping_v1"};
    auto rcSend = ipc.sendMessage(tx);
    BOSX_ASSERT(rcSend == bosx::kernel::ipc::KERN_SUCCESS, "Expected mach_msg SEND KERN_SUCCESS");

    bosx::kernel::ipc::MachMessage rx{};
    auto rcRcv = ipc.receiveMessage(100, port, rx);
    BOSX_ASSERT(rcRcv == bosx::kernel::ipc::KERN_SUCCESS, "Expected mach_msg RCV KERN_SUCCESS");
    BOSX_ASSERT(rx.msgId == 777 && rx.payload == "ping_v1", "Expected matching Mach IPC payload");
    return 0;
}

namespace macho = bosx::kernel::macho;

struct SegSpec { const char* name; uint64_t vmaddr, vmsize; uint32_t prot; std::vector<uint8_t> data; };

template <typename T> void append(std::vector<uint8_t>& v, const T& x) {
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    v.insert(v.end(), p, p + sizeof(T));
}

// Builds a thin arm64 executable. Entry is LC_UNIXTHREAD when unixThread is set, else LC_MAIN.
std::vector<uint8_t> buildMachO(const std::vector<SegSpec>& segs, uint64_t entryInText, bool unixThread,
                                uint32_t cpu = macho::CPU_TYPE_ARM64) {
    std::vector<uint8_t> cmds, body;
    const uint32_t entrySize = unixThread ? 16 + 68 * 4 : sizeof(macho::EntryPointCommand);
    const size_t dataStart = sizeof(macho::MachHeader64) + segs.size() * sizeof(macho::SegmentCommand64) + entrySize;
    uint64_t textVm = 0;
    for (const auto& s : segs) {
        macho::SegmentCommand64 c{};
        c.cmd = macho::LC_SEGMENT_64;
        c.cmdsize = sizeof(c);
        std::memcpy(c.segname, s.name, std::min<size_t>(16, std::strlen(s.name)));
        c.vmaddr = s.vmaddr;
        c.vmsize = s.vmsize;
        c.fileoff = dataStart + body.size();
        c.filesize = s.data.size();
        c.initprot = c.maxprot = s.prot;
        if (!std::strcmp(s.name, "__TEXT")) textVm = c.vmaddr;
        append(cmds, c);
        body.insert(body.end(), s.data.begin(), s.data.end());
    }
    if (unixThread) {
        append(cmds, macho::LC_UNIXTHREAD);
        append(cmds, entrySize);
        append(cmds, macho::ARM_THREAD_STATE64);
        append(cmds, uint32_t{68});
        for (int i = 0; i < 32; ++i) append(cmds, uint64_t{0});
        append(cmds, textVm + entryInText);
        append(cmds, uint64_t{0});
    } else {
        macho::EntryPointCommand e{macho::LC_MAIN, entrySize, entryInText, 0};
        append(cmds, e);
    }
    macho::MachHeader64 h{};
    h.magic = macho::MH_MAGIC_64;
    h.cputype = cpu;
    h.filetype = macho::MH_EXECUTE;
    h.ncmds = static_cast<uint32_t>(segs.size() + 1);
    h.sizeofcmds = static_cast<uint32_t>(cmds.size());
    std::vector<uint8_t> out;
    append(out, h);
    out.insert(out.end(), cmds.begin(), cmds.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::vector<uint8_t> codeBytes(const char* src) {
    auto a = assembleArm64Text(src);
    if (!a.ok) { std::fprintf(stderr, "assembler: %s\n", a.errorMessage.c_str()); return {}; }
    std::vector<uint8_t> b(a.machineCode.size() * 4);
    std::memcpy(b.data(), a.machineCode.data(), b.size());
    return b;
}

fs::path tempDir() {
    static const fs::path dir = [] {
        fs::path d = fs::temp_directory_path() / ("bosx_tests_" + std::to_string(::getpid()));
        fs::create_directories(d);
        return d;
    }();
    return dir;
}

fs::path writeTemp(const std::string& name, const std::vector<uint8_t>& data) {
    const fs::path p = tempDir() / name;
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return p;
}

int testMachOFiles() {
    const auto code = codeBytes(R"(
        CMP X0, #1               // argc
        B.NE bad
        LDR X9, [X1]             // argv[0]
        LDRB W10, [X9]
        CMP W10, #'/'
        B.NE bad
        MOV X0, #42
        RET
    bad:
        MOV X0, #1
        RET
    )");
    const SegSpec zero{"__PAGEZERO", 0, 0x100000000ULL, 0, {}};
    const SegSpec text{"__TEXT", 0x100000000ULL, 0x4000, 5, code};

    const auto thin = buildMachO({zero, text}, 0, false);
    auto r = MachOUserSandbox{}.runMachOFile(writeTemp("lcmain", thin).string());
    BOSX_ASSERT(r.ok && r.stopReason == StopReason::Returned && r.exitCode == 42, "LC_MAIN file returns 42 from main");

    const auto thread = codeBytes("NOP\n LDR X0, [SP]\n ADD X0, X0, #6\n MOV X16, #1\n SVC #0x80");
    const auto ut = buildMachO({zero, {"__TEXT", 0x100000000ULL, 0x4000, 5, thread}}, 4, true);
    r = MachOUserSandbox{}.runMachOFile(writeTemp("unixthread", ut).string());
    BOSX_ASSERT(r.ok && r.stopReason == StopReason::Exited && r.exitCode == 7, "LC_UNIXTHREAD file exits with argc + 6");
    BOSX_ASSERT(r.entryPoint == 0x100000004ULL, "LC_UNIXTHREAD entry point");

    // Universal file with x86_64 first: the arm64 slice has to be both parsed and mapped.
    const auto intel = buildMachO({zero, {"__TEXT", 0x100000000ULL, 0x4000, 5, {0xC3, 0, 0, 0}}}, 0, false, macho::CPU_TYPE_X86_64);
    std::vector<uint8_t> fat;
    auto be = [&](uint32_t v) { for (int s = 24; s >= 0; s -= 8) fat.push_back(static_cast<uint8_t>(v >> s)); };
    const uint32_t off1 = 64, off2 = off1 + static_cast<uint32_t>(intel.size());
    be(macho::FAT_MAGIC); be(2);
    be(macho::CPU_TYPE_X86_64); be(3); be(off1); be(static_cast<uint32_t>(intel.size())); be(0);
    be(macho::CPU_TYPE_ARM64); be(0); be(off2); be(static_cast<uint32_t>(thin.size())); be(0);
    fat.resize(off1, 0);
    fat.insert(fat.end(), intel.begin(), intel.end());
    fat.insert(fat.end(), thin.begin(), thin.end());
    const auto parsed = macho::parseMachO64(fat.data(), fat.size());
    BOSX_ASSERT(parsed.valid && parsed.isUniversalFat && parsed.archName == "arm64" && parsed.sliceOffset == off2, "arm64 slice chosen");
    r = MachOUserSandbox{}.runMachOFile(writeTemp("fat", fat).string());
    BOSX_ASSERT(r.ok && r.exitCode == 42, "universal file runs its arm64 slice");

    r = MachOUserSandbox{}.runMachOFile(writeTemp("intel", intel).string());
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::LoadError, "x86_64 file is refused");
    r = MachOUserSandbox{}.runMachOFile("/nonexistent");
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::LoadError, "missing file is refused");

    // A universal header nested in a slice must not recurse.
    std::vector<uint8_t> nested(4096, 0);
    for (size_t i = 0; i + 28 <= nested.size(); i += 28) {
        const uint32_t rest = static_cast<uint32_t>(nested.size() - i - 28);
        const uint32_t words[] = {macho::FAT_MAGIC, 1, macho::CPU_TYPE_ARM64, 0, 28, rest, 0};
        for (int w = 0; w < 7; ++w)
            for (int b = 0; b < 4; ++b) nested[i + static_cast<size_t>(w * 4 + b)] = static_cast<uint8_t>(words[w] >> (24 - 8 * b));
    }
    BOSX_ASSERT(!macho::parseMachO64(nested.data(), nested.size()).valid, "nested universal headers are rejected");

    // Damaged files must never crash, whatever byte is wrong. (Meaningful under BOSX_SANITIZE.)
    uint32_t rng = 1;
    for (int i = 0; i < 4000; ++i) {
        auto bad = (i & 1) ? fat : ut;
        for (int k = 0; k < 4; ++k) {
            rng = rng * 1664525u + 1013904223u;
            bad[(rng >> 8) % std::min<size_t>(bad.size(), 700)] = static_cast<uint8_t>(rng >> 24);
        }
        rng = rng * 1664525u + 1013904223u;
        if (i % 5 == 0) bad.resize(rng % bad.size());
        const auto p = macho::parseMachO64(bad.data(), bad.size());
        MachOUserSandbox s;
        if (p.valid && s.mapMachO(bad.data() + p.sliceOffset, p.sliceSize, p)) s.executeArm64(p.entryVaddr, 200);
    }
    return 0;
}

int testSandboxBehaviour() {
    auto run = [](const std::string& src, const std::string& data = "") {
        auto a = assembleArm64Text(src);
        if (!a.ok) std::fprintf(stderr, "assembler: %s\n", a.errorMessage.c_str());
        return MachOUserSandbox{}.runCustomCode(a.machineCode, data);
    };
    auto demo = MachOUserSandbox{}.runBuiltInDemo();
    BOSX_ASSERT(demo.ok && demo.finalCpu.x[6] == 15 && demo.stdoutLog.size() == 64 && demo.stdoutLog.back() == '\n', "built-in demo");

    // Pre- and post-index must move SP, and by the same amount.
    auto r = run("MOV X29, #7\n MOV X30, #0\n STP X29, X30, [SP, #-32]!\n MOV X9, SP\n MOV X29, #0\n LDP X29, X30, [SP], #32\n MOV X0, #0\n RET");
    BOSX_ASSERT(r.ok && r.finalCpu.sp - r.finalCpu.x[9] == 32 && r.finalCpu.x[29] == 7, "STP/LDP writeback");

    r = run("MOV X1, #0\n LDR X0, [X1]\n RET");
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::Fault && r.finalCpu.pc == 0x100000004ULL, "NULL read faults at the right PC");
    r = run("MOV X9, SP\n BR X9");
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::Fault, "the stack is not executable");
    r = run("spin: B spin");
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::StepLimit && r.traceLog.size() < 5000, "endless loop hits the limit with a bounded trace");
    r = run(".word 0x1E212820");  // FADD S0, S1, S1
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::Unsupported, "FP is reported as unsupported");
    r = run("");
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::LoadError, "empty program");

    // __TEXT mapped r-x must refuse writes.
    const auto image = buildMachO({{"__TEXT", 0x100000000ULL, 0x4000, 5, codeBytes("ADR X1, here\n here: STR X0, [X1]\n RET")}}, 0, false);
    r = MachOUserSandbox{}.runMachOFile(writeTemp("wx", image).string());
    BOSX_ASSERT(!r.ok && r.stopReason == StopReason::Fault, "read-only code cannot be written");

    // Darwin errors: carry set, positive errno. Success: carry clear.
    r = run("MOV X0, #9\n MOV X2, #1\n MOV X16, #4\n SVC #0x80\n CSET X10, CS\n MOV X11, X0\n MOV X16, #20\n SVC #0x80\n CSET X12, CS\n MOV X0, #0\n RET");
    BOSX_ASSERT(r.ok && r.finalCpu.x[10] == 1 && r.finalCpu.x[11] == 9 && r.finalCpu.x[12] == 0, "EBADF convention");
    r = run("MOV X0, #1\n MOV X1, #0\n MOV X2, #1\n MOV X16, #4\n SVC #0x80\n RET");
    BOSX_ASSERT(r.ok && r.exitCode == 14, "EFAULT from write");
    r = run("MOV X0, #0\n MOV X1, #100\n MOV X2, #3\n MOV X3, #0x1002\n MOV X4, #-1\n MOV X5, #0\n MOV X16, #197\n SVC #0x80\n"
            "MOV X9, X0\n MOV X10, #77\n STR X10, [X9, #8]\n LDR X11, [X9, #8]\n MOV X1, #100\n MOV X16, #73\n SVC #0x80\n LDR X12, [X9]\n RET");
    BOSX_ASSERT(r.finalCpu.x[11] == 77 && r.stopReason == StopReason::Fault, "mmap works and munmap really unmaps");

    // Long programs used to be cut off at 128 instructions.
    std::string big;
    for (int i = 0; i < 1000; ++i) big += "ADD X9, X9, #1\n";
    r = run(big + "LDRB W0, [X1]\n RET", "A");
    BOSX_ASSERT(r.ok && r.finalCpu.x[9] == 1000 && r.exitCode == 'A', "1000-instruction program keeps its data string");
    return 0;
}

int testAssembler() {
    // Expected words come from LLVM's assembler.
    const struct { const char* src; uint32_t word; } good[] = {
        {"mov x29, sp", 0x910003FD}, {"add x0, sp, x1", 0x8B2163E0}, {"sub sp, sp, #4096", 0xD14007FF},
        {"mov w3, #-1", 0x12800003}, {"mov x0, #0xffff0000", 0xD2BFFFE0}, {"and x1, x2, #0xff00", 0x92781C41},
        {"orr w0, w1, w2, ror #3", 0x2AC20C20}, {"ldr x0, [x1, x2, lsl #3]", 0xF8627820}, {"str w5, [sp, #-4]!", 0xB81FCFE5},
        {"nosuchmnemonic x0", 0}, {"stp x29, x30, [sp, #-16]!", 0xA9BF7BFD}, {"ldp x29, x30, [sp], #16", 0xA8C17BFD},
        {"cset x0, lt", 0x9A9FA7E0}, {"lsl x0, x1, #4", 0xD37CEC20}, {"asr w0, w1, #31", 0x131F7C20},
        {"umulh x3, x4, x5", 0x9BC57C83}, {"msub x0, x1, x2, x3", 0x9B028C20}, {"cmp w0, #1", 0x7100041F}, {"ret", 0xD65F03C0}};
    for (const auto& g : good) {
        const auto a = assembleArm64Text(g.src);
        if (g.word == 0) { BOSX_ASSERT(!a.ok, "unknown mnemonic is rejected"); continue; }
        if (!a.ok || a.machineCode.size() != 1 || a.machineCode[0] != g.word) {
            std::fprintf(stderr, "%s: got %08x, want %08x %s\n", g.src, a.ok ? a.machineCode[0] : 0, g.word, a.errorMessage.c_str());
            return 1;
        }
    }
    const char* bad[] = {"MOVZ X0, #70000", "ADD X0, X1, #5000", "ADD X0, W1, W2", "LDR X0, [X1, #32768]", "LDR X0, [W1]", "B nowhere",
        "a: NOP\na: NOP", "LDR X0, [X0], #8", "LDP X1, X1, [SP]", "MOV X0, #0x123456789", "AND X0, X1, #5", "CMP SP, SP", "MOV X31, #0",
        ".ascii \"abc\nNOP", ".byte 1\nNOP", "LSL W0, W1, #32", ".space 99999999", "STR X0", "ADD", ": NOP", "SVC", ".ascii", "MOV X0,", "NOP X0"};
    for (const char* b : bad) {
        const auto a = assembleArm64Text(b);
        if (a.ok || a.errorMessage.rfind("Line ", 0) != 0) { std::fprintf(stderr, "accepted: %s\n", b); return 1; }
    }
    const auto text = assembleArm64Text("B end // skip\nmsg: .asciz \"a; b // c: d\\n\"\n.align 2\nend: RET ; done");
    BOSX_ASSERT(text.ok && text.machineCode.size() == 6 && text.machineCode[0] == 0x14000005u, "strings, comments and alignment");
    return 0;
}

int testIpcLifecycle() {
    using namespace bosx::kernel::ipc;
    auto& ipc = MachKernelIPC::shared();
    ipc.reset();
    const uint32_t a = ipc.spawnTask("a", 31), b = ipc.spawnTask("b", 31);
    MachPortName port = 0;
    BOSX_ASSERT(ipc.allocatePort(a, MACH_PORT_RIGHT_RECEIVE, port) == KERN_SUCCESS, "allocate");
    for (size_t i = 0; i < MACH_PORT_QLIMIT_DEFAULT; ++i) BOSX_ASSERT(ipc.sendMessage({port, 0, 1, b, "m"}) == KERN_SUCCESS, "send");
    BOSX_ASSERT(ipc.sendMessage({port, 0, 1, b, "m"}) == KERN_SEND_TIMED_OUT, "full queue");
    BOSX_ASSERT(ipc.deallocatePort(b, port) == KERN_INVALID_RIGHT, "only the owner destroys a port");
    BOSX_ASSERT(ipc.terminateTask(a) == KERN_SUCCESS && ipc.sendMessage({port, 0, 1, b, "m"}) == KERN_INVALID_NAME, "ports die with their task");
    BOSX_ASSERT(ipc.terminateTask(a) == KERN_INVALID_TASK, "double terminate");

    ipc.reset();
    ipc.terminateTask(100);
    const uint32_t hi = ipc.spawnTask("hi", 40), hi2 = ipc.spawnTask("hi2", 40), lo = ipc.spawnTask("lo", 10);
    BOSX_ASSERT(ipc.runSchedulerTick() == hi && ipc.runSchedulerTick() == hi2 && ipc.runSchedulerTick() == hi, "round robin between equals");
    for (int i = 0; i < 1000; ++i) ipc.runSchedulerTick();
    uint64_t sHi = 0, sLo = 0;
    for (const auto& t : ipc.tasks()) { if (t.pid == hi) sHi = t.scheduledSlices; if (t.pid == lo) sLo = t.scheduledSlices; }
    BOSX_ASSERT(sLo > 0 && sHi > 5 * sLo, "low priority runs less but never starves");
    for (int i = 0; i < 2000; ++i) ipc.terminateTask(ipc.spawnTask("x"));
    BOSX_ASSERT(ipc.auditLog().size() <= AUDIT_LOG_LIMIT, "audit log is bounded");
    ipc.reset();

    auto table = std::make_unique<bosx::kernel::freestanding::PortTable>();
    for (int i = 0; i < 100; ++i) {
        const char* failed = bosx::kernel::freestanding::selfTest(*table);
        BOSX_ASSERT(!failed, failed ? failed : "");
    }
    return 0;
}

int testRunLoop() {
    using namespace std::chrono_literals;
    bosx::foundation::BSRunLoop loop;
    const auto now = bosx::foundation::BSRunLoop::Clock::now();
    int once = 0, many = 0, cancelled = 0;
    loop.scheduleTimer(100ms, [&] { ++once; });
    const auto id = loop.scheduleTimer(10ms, [&] { ++many; }, true);
    const auto victim = loop.scheduleTimer(150ms, [&] { ++cancelled; });
    loop.scheduleTimer(140ms, [&] { loop.cancelTimer(victim); loop.scheduleTimer(0ms, [&] { ++once; }); });
    loop.tick(now);
    BOSX_ASSERT(once == 0 && many == 0, "timers wait");
    loop.tick(now + 1s);
    BOSX_ASSERT(once == 1 && many == 1 && cancelled == 0, "due timers fire once per tick; a callback can cancel another");
    loop.tick(now + 2s);
    BOSX_ASSERT(once == 2 && many == 2 && loop.timerCount() == 1, "timers added by callbacks run later");
    BOSX_ASSERT(loop.cancelTimer(id) && !loop.cancelTimer(id) && loop.timerCount() == 0, "cancel");
    return 0;
}

// Serves one canned HTTP reply per connection on a free loopback port.
class TestServer {
public:
    explicit TestServer(std::string reply) : reply_(std::move(reply)) {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(a);
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || ::listen(fd_, 4) != 0) return;
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&a), &len);
        port = ntohs(a.sin_port);
        thread_ = std::thread([this] {
            for (;;) {
                const int c = ::accept(fd_, nullptr, nullptr);
                if (c < 0) return;
                char buf[1024];
                request.clear();
                while (request.find("\r\n\r\n") == std::string::npos) {
                    const ssize_t n = ::recv(c, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    request.append(buf, static_cast<size_t>(n));
                }
                if (request.empty()) { ::close(c); return; }  // the destructor's wake-up call
                for (size_t off = 0; off < reply_.size();) {
                    const ssize_t n = ::send(c, reply_.data() + off, reply_.size() - off, 0);
                    if (n <= 0) break;
                    off += static_cast<size_t>(n);
                }
                ::shutdown(c, SHUT_WR);
                while (::recv(c, buf, sizeof(buf), 0) > 0) {}
                ::close(c);
            }
        });
    }
    ~TestServer() {
        const int c = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        const bool connected = ::connect(c, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
        ::close(c);
        if (thread_.joinable()) { if (connected) thread_.join(); else thread_.detach(); }
        ::close(fd_);
    }
    uint16_t port = 0;
    std::string request;

private:
    int fd_ = -1;
    std::string reply_;
    std::thread thread_;
};

int testNetwork() {
    const auto st = bosx::net_status();
    BOSX_ASSERT(st.dhcpBound && st.localIp == "10.0.2.15" && st.gatewayIp == "10.0.2.2" && st.dnsIp == "10.0.2.3", "DHCP lease");
    char ip[20] = {0};
    BOSX_ASSERT(bosx::net_nslookup("localhost", ip) && std::string(ip) == "127.0.0.1", "DNS through the host resolver");
    BOSX_ASSERT(!bosx::net_nslookup("no-such-host.invalid", ip), "unknown host");
    BOSX_ASSERT(!bosx::net_nslookup("", ip) && !bosx::net_nslookup("a..b", ip) && !bosx::net_nslookup(std::string(300, 'a').c_str(), ip) &&
                !bosx::net_nslookup(std::string(64, 'a').c_str(), ip) && !bosx::net_nslookup("a b", ip), "malformed names");

    std::string body;
    for (int i = 0; i < 20000; ++i) body += std::to_string(i) + ",";
    TestServer server("HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\n" + body);
    bosx::net_set_port_forward(80, server.port);
    std::vector<char> buf(256 * 1024);
    for (int round = 0; round < 3; ++round) {
        const int n = bosx::net_http_get("localhost", "/hello?x=1", buf.data(), static_cast<int>(buf.size()));
        BOSX_ASSERT(n > 0, "HTTP GET");
        const std::string reply(buf.data(), static_cast<size_t>(n));
        BOSX_ASSERT(reply.substr(reply.find("\r\n\r\n") + 4) == body, "body arrives intact and in order");
        BOSX_ASSERT(server.request.rfind("GET /hello?x=1 HTTP/1.0\r\nHost: localhost\r\n", 0) == 0, "request line and Host header");
    }
    char small[64];
    BOSX_ASSERT(bosx::net_http_get("localhost", "/", small, sizeof(small)) == 63 && small[63] == '\0', "small buffer is filled, not overrun");
    BOSX_ASSERT(bosx::net_http_get("localhost", "/a b", small, sizeof(small)) == -3, "space in path");
    BOSX_ASSERT(bosx::net_http_get("localhost", "/\r\nX: y", small, sizeof(small)) == -3, "header injection");
    BOSX_ASSERT(bosx::net_http_get("localhost", ("/" + std::string(1500, 'a')).c_str(), small, sizeof(small)) == -3, "overlong path");
    bosx::net_set_port_forward(80, 1);  // nothing listens on port 1
    BOSX_ASSERT(bosx::net_http_get("localhost", "/", small, sizeof(small)) == -2, "refused connection");
    bosx::net_set_port_forward(0, 0);

    // The gateway takes raw frames from the guest side; junk must be ignored safely.
    bosx::HostGateway gw;
    uint32_t rng = 7;
    for (int i = 0; i < 20000; ++i) {
        std::vector<uint8_t> f(rng % 400);
        for (auto& x : f) { rng = rng * 1664525u + 1013904223u; x = static_cast<uint8_t>(rng >> 24); }
        rng = rng * 1664525u + 1013904223u;
        if (f.size() > 60) {
            f[12] = 8; f[13] = (i % 3) ? 0 : 6;
            f[14] = 0x45; f[16] = 0; f[17] = static_cast<uint8_t>(f.size() - 14);
            f[23] = 17; f[30] = 10; f[31] = 0; f[32] = 2; f[33] = 3;
            f[36] = 0; f[37] = (i & 1) ? 67 : 53;
            f[38] = 0; f[39] = static_cast<uint8_t>(f.size() - 34);
            if (f[37] == 53) { f[46] = 0; f[47] = 1; f[54] |= 0xC0; }  // compressed name: rejected before any lookup
        }
        gw.fromGuest(f.data(), f.size());
        uint8_t out[1600];
        while (gw.toGuest(out, sizeof(out)) > 0) {}
    }
    return 0;
}

int testShellCommands() {
    using bosx::shell::CommandInterpreter;
    std::vector<std::string> words;
    std::string error;
    BOSX_ASSERT(bosx::shell::splitCommand(R"(a "b c" 'd e'f g\ h "")", words, error) &&
                (words == std::vector<std::string>{"a", "b c", "d ef", "g h", ""}), "quoting");
    BOSX_ASSERT(!bosx::shell::splitCommand("a \"b", words, error), "unmatched quote");

    const fs::path dir = tempDir() / "shell dir";
    fs::create_directories(dir / "sub");
    BOSX_ASSERT(bosx::shell::saveTextFile(dir / "note.txt", "one\ntwo\n", error), "save");
    std::string text;
    BOSX_ASSERT(bosx::shell::loadTextFile(dir / "note.txt", text, error) && text == "one\ntwo\n", "load");
    BOSX_ASSERT(!bosx::shell::saveTextFile(dir / "missing" / "x", "a", error), "save into a missing folder fails");
    std::ofstream(dir / "bin", std::ios::binary) << std::string("a\0b", 3);
    std::ofstream(dir / "huge", std::ios::binary) << std::string(bosx::shell::MAX_TEXT_FILE + 1, 'x');
    text = "kept";
    BOSX_ASSERT(!bosx::shell::loadTextFile(dir / "bin", text, error) && !bosx::shell::loadTextFile(dir / "huge", text, error) &&
                !bosx::shell::loadTextFile(dir, text, error) && text == "kept", "binary, huge and folder are refused");

    CommandInterpreter sh;
    using Lines = CommandInterpreter::Lines;
    BOSX_ASSERT(sh.execute("cd '" + dir.string() + "'").lines.empty() && fs::equivalent(sh.cwd(), dir), "cd");
    BOSX_ASSERT((sh.execute("ls").lines == Lines{"bin", "huge", "note.txt", "sub/"}), "ls");
    BOSX_ASSERT((sh.execute("cat note.txt").lines == Lines{"one", "two"}), "cat");
    BOSX_ASSERT(sh.execute("cat nope").lines[0] == "cat: nope: no such file", "cat missing");
    BOSX_ASSERT(sh.execute("clear").clear && sh.execute("   ").lines.empty(), "clear and blank");
    BOSX_ASSERT(sh.execute("nosuch").lines[0] == "bosx: command not found: nosuch", "unknown command");
    BOSX_ASSERT(sh.execute("uname").lines[0].find(BOSX_VERSION) != std::string::npos, "uname version");
    BOSX_ASSERT(sh.execute("ipc-demo").lines[0].rfind("Mach IPC round trip OK", 0) == 0, "ipc-demo");
    BOSX_ASSERT(sh.execute("ps").lines.size() == 2, "ipc-demo cleans up its tasks");
    fs::path opened;
    sh.onOpen = [&](const fs::path& p) { opened = p; };
    BOSX_ASSERT(sh.execute("open note.txt").lines.empty() && opened.filename() == "note.txt", "open");

    auto slow = [&](const std::string& cmd) { sh.execute(cmd); sh.wait(); return sh.poll(); };
    BOSX_ASSERT(slow("run-macho").back().find("exit status 0") != std::string::npos, "run-macho demo");
    BOSX_ASSERT(slow("run-macho note.txt").back().find("not a 64-bit Mach-O") != std::string::npos, "run-macho on text");
    BOSX_ASSERT(!sh.busy() && sh.poll().empty(), "idle after delivery");
    BOSX_ASSERT(slow("nslookup localhost").back() == "Address:  127.0.0.1", "nslookup");
    BOSX_ASSERT(slow("curl https://example.com")[0].find("https is not supported") != std::string::npos, "curl https");
    TestServer server("HTTP/1.0 200 OK\r\n\r\nhello\r\nworld\n");
    bosx::net_set_port_forward(80, server.port);
    BOSX_ASSERT((slow("curl http://localhost/x") == Lines{"[HTTP/1.0 200 OK]", "hello", "world"}), "curl");
    bosx::net_set_port_forward(0, 0);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--run-macho") == 0) {
        const auto r = MachOUserSandbox{}.runMachOFile(argv[2]);
        std::printf("%s%s: exit status %d %s\n", r.stdoutLog.c_str(), stopReasonName(r.stopReason), r.exitCode, r.stopDetail.c_str());
        return r.ok ? r.exitCode : 1;
    }
    const struct { const char* name; int (*fn)(); } tests[] = {
        {"Mach-O parser", testMachOParser},
        {"assembler and sandbox", testArm64AssemblerAndSandbox},
        {"Mach IPC", testMachIPC},
        {"assembler encodings and errors", testAssembler},
        {"sandbox behaviour", testSandboxBehaviour},
        {"Mach-O files", testMachOFiles},
        {"IPC lifecycle and scheduler", testIpcLifecycle},
        {"run loop timers", testRunLoop},
        {"network bridge", testNetwork},
        {"terminal commands", testShellCommands},
    };
    int failures = 0;
    for (const auto& t : tests) {
        const int rc = t.fn();
        std::printf("%s %s\n", rc ? "[FAIL]" : "[PASS]", t.name);
        failures += rc != 0;
    }
    std::error_code ec;
    fs::remove_all(tempDir(), ec);
    std::printf("BriansSoftwareOSX v%s: %s\n", BOSX_VERSION, failures ? "FAILURES" : "all core tests passed");
    return failures ? 1 : 0;
}
