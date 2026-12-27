// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "BSFoundation.hpp"
#include "BSAppKit.hpp"
#include "MachOLoader.hpp"
#include "MachOEmulator.hpp"
#include "Arm64Assembler.hpp"
#include "MachIPC.hpp"

#include <SDL.h>
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#include <filesystem>
#include <fstream>
#include <vector>
#include <string>
#include <algorithm>
#include <cctype>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace fs = std::filesystem;
using namespace bosx::foundation;
using namespace bosx::appkit;

class FinderWindow : public BSWindow {
public:
    FinderWindow() : BSWindow("finder", "Finder", {70.0f, 55.0f, 650.0f, 410.0f}) {
        currentPath_ = fs::current_path();
        refresh();
    }

    void refresh() {
        entries_.clear();
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(currentPath_, ec)) {
            entries_.push_back(entry);
        }
    }

    const std::vector<fs::directory_entry>& entries() const noexcept { return entries_; }

    void renderContent() override {
        ImGui::BeginChild("Sidebar", ImVec2(145, 0), true);
        ImGui::TextDisabled("Favorites");
        if (ImGui::Selectable("Home")) {
            if (const char* home = std::getenv("HOME")) {
                currentPath_ = home;
                refresh();
            }
        }
        if (ImGui::Selectable("Project Root")) {
            currentPath_ = fs::current_path();
            refresh();
        }
        if (ImGui::Selectable("/tmp")) {
            currentPath_ = "/tmp";
            refresh();
        }
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("FileView", ImVec2(0, 0), true);
        if (ImGui::Button("< Up") && currentPath_.has_parent_path()) {
            currentPath_ = currentPath_.parent_path();
            refresh();
        }
        ImGui::SameLine();
        ImGui::Text("%s", currentPath_.string().c_str());
        ImGui::Separator();

        if (ImGui::BeginTable("FinderTable", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn("Name");
            ImGui::TableSetupColumn("Kind");
            ImGui::TableSetupColumn("Size");
            ImGui::TableHeadersRow();

            for (const auto& entry : entries_) {
                std::error_code ec;
                bool isDir = entry.is_directory(ec);
                std::string name = entry.path().filename().string();

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                std::string label = (isDir ? "[DIR] " : "      ") + name;
                if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
                    if (isDir) {
                        currentPath_ = entry.path();
                        selectedMachO_ = {};
                        refresh();
                        break;
                    } else {
                        selectedFileName_ = name;
                        selectedMachO_ = bosx::kernel::macho::parseMachO64File(entry.path().string());
                    }
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(isDir ? "Folder" : "Document");
                ImGui::TableSetColumnIndex(2);
                if (!isDir) {
                    auto sz = entry.file_size(ec);
                    ImGui::Text("%llu B", static_cast<unsigned long long>(sz));
                } else {
                    ImGui::TextUnformatted("--");
                }
            }
            ImGui::EndTable();
        }
        if (selectedMachO_.valid) {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.4f, 0.85f, 1.0f, 1.0f),
                "Mach-O 64 Inspector: %s | Arch: %s%s | Entry: 0x%llx | Segments: %u | Dylibs: %zu",
                selectedFileName_.c_str(),
                selectedMachO_.archName.c_str(),
                selectedMachO_.isUniversalFat ? " (Universal Fat)" : "",
                static_cast<unsigned long long>(selectedMachO_.entryOffset),
                selectedMachO_.segmentCount,
                selectedMachO_.dylibs.size());
            for (const auto& seg : selectedMachO_.segments) {
                ImGui::BulletText("Segment %-12s vmaddr=0x%llx vmsize=0x%llx (%u sections)",
                    seg.name.c_str(),
                    static_cast<unsigned long long>(seg.vmaddr),
                    static_cast<unsigned long long>(seg.vmsize),
                    seg.nsects);
            }
            for (const auto& dl : selectedMachO_.dylibs) {
                ImGui::BulletText("Dylib: %s", dl.c_str());
            }
        }
        ImGui::EndChild();
    }

private:
    fs::path currentPath_;
    std::vector<fs::directory_entry> entries_;
    std::string selectedFileName_;
    bosx::kernel::macho::ParsedMachO selectedMachO_;
};

class TerminalWindow : public BSWindow {
public:
    TerminalWindow() : BSWindow("terminal", "Terminal", {210.0f, 130.0f, 580.0f, 350.0f}) {
        history_.push_back("BriansSoftwareOSX Darwin-Compatible Clean-Room Shell v0.9.0");
        history_.push_back("Type 'help', 'uname', 'macho', 'version', or 'clear'.");
    }

    void renderContent() override {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.11f, 0.96f));
        ImGui::BeginChild("TermScroll", ImVec2(0, -32), true);
        for (const auto& line : history_) {
            ImGui::TextWrapped("%s", line.c_str());
        }
        if (scrollToBottom_) {
            ImGui::SetScrollHereY(1.0f);
            scrollToBottom_ = false;
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::Text("bosx%%");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##TermInput", inputBuf_, sizeof(inputBuf_), ImGuiInputTextFlags_EnterReturnsTrue)) {
            std::string cmd(inputBuf_);
            inputBuf_[0] = '\0';
            history_.push_back("bosx% " + cmd);
            execute(cmd);
            scrollToBottom_ = true;
            ImGui::SetKeyboardFocusHere(-1);
        }
    }

private:
    void execute(const std::string& cmd) {
        if (cmd == "help") {
            history_.push_back("Available commands: help, uname, macho [path], run-macho [path], ipc-demo, version, clear");
        } else if (cmd == "uname") {
            history_.push_back("BriansSoftwareOSX 0.2.0 Clean-Room Kernel (AGPL-3.0-or-later)");
        } else if (cmd == "version") {
            history_.push_back("BriansSoftwareOSX v0.9.0 (Aqua Compositor + Spotlight + BSAppKit)");
        } else if (cmd == "macho" || cmd.rfind("macho ", 0) == 0) {
            std::string target = (cmd.size() > 6) ? cmd.substr(6) : "./build/bosx-shell";
            auto parsed = bosx::kernel::macho::parseMachO64File(target);
            if (!parsed.valid) {
                history_.push_back("Mach-O 64: Not a valid 64-bit Mach-O binary -> " + target);
            } else {
                char buf[256];
                std::snprintf(buf, sizeof(buf),
                    "Mach-O 64 [%s]: arch=%s%s entry=0x%llx segments=%u dylibs=%zu",
                    target.c_str(), parsed.archName.c_str(),
                    parsed.isUniversalFat ? " (FAT)" : "",
                    static_cast<unsigned long long>(parsed.entryOffset),
                    parsed.segmentCount, parsed.dylibs.size());
                history_.push_back(buf);
                for (const auto& seg : parsed.segments) {
                    char sbuf[192];
                    std::snprintf(sbuf, sizeof(sbuf), "  [LC_SEGMENT_64] %-12s vm=0x%llx size=0x%llx",
                        seg.name.c_str(),
                        static_cast<unsigned long long>(seg.vmaddr),
                        static_cast<unsigned long long>(seg.vmsize));
                    history_.push_back(sbuf);
                }
                for (const auto& dl : parsed.dylibs) {
                    history_.push_back("  [LC_LOAD_DYLIB] " + dl);
                }
            }
        } else if (cmd == "ipc-demo") {
            auto& ipc = bosx::kernel::ipc::MachKernelIPC::shared();
            uint32_t clientPid = ipc.spawnTask("com.bosx.FinderClient", 31);
            bosx::kernel::ipc::MachPortName serverPort = 0;
            ipc.allocatePort(100, bosx::kernel::ipc::MACH_PORT_RIGHT_RECEIVE, serverPort);
            bosx::kernel::ipc::MachMessage msg{serverPort, 0, 1001, clientPid, "kCFRunLoopWakeUp"};
            ipc.sendMessage(msg);
            bosx::kernel::ipc::MachMessage rx{};
            ipc.receiveMessage(100, serverPort, rx);
            history_.push_back("Mach IPC round-trip completed! Check Activity Monitor -> Mach IPC & Tasks.");
        } else if (cmd == "clear") {
            history_.clear();
        } else if (!cmd.empty()) {
            history_.push_back("zsh: command not found: " + cmd);
        }
    }

    char inputBuf_[256] = {0};
    std::vector<std::string> history_;
    bool scrollToBottom_ = false;
};

class TextEditWindow : public BSWindow {
public:
    TextEditWindow() : BSWindow("textedit", "TextEdit", {340.0f, 160.0f, 520.0f, 340.0f}) {
        setVisible(false);
        std::snprintf(pathBuf_, sizeof(pathBuf_), "/tmp/bosx_note.txt");
        std::snprintf(textBuf_, sizeof(textBuf_),
            "// SPDX-License-Identifier: AGPL-3.0-or-later\nWelcome to BriansSoftwareOSX v0.9.0 TextEdit!\n");
    }

    void renderContent() override {
        ImGui::SetNextItemWidth(280.0f);
        ImGui::InputText("##SavePath", pathBuf_, sizeof(pathBuf_));
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            std::ofstream out(pathBuf_);
            if (out) {
                out << textBuf_;
                status_ = "Saved!";
            } else {
                status_ = "Save failed";
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%zu chars  %s", std::strlen(textBuf_), status_.c_str());

        ImGui::InputTextMultiline("##Editor", textBuf_, sizeof(textBuf_), ImVec2(-1, -1));
    }

private:
    char pathBuf_[256] = {0};
    char textBuf_[16384] = {0};
    std::string status_;
};

class ActivityMonitorWindow : public BSWindow {
public:
    ActivityMonitorWindow(std::vector<BSWindow*>& allWindows)
        : BSWindow("activity", "Activity Monitor", {250.0f, 85.0f, 620.0f, 410.0f}), windows_(allWindows) {
        setVisible(false);
    }

    void renderContent() override {
        auto& ipc = bosx::kernel::ipc::MachKernelIPC::shared();
        ipc.runSchedulerTick();

        if (ImGui::BeginTabBar("ActivityTabs")) {
            if (ImGui::BeginTabItem("GUI Processes")) {
                float fps = ImGui::GetIO().Framerate;
                fpsHistory_[fpsIdx_] = fps;
                fpsIdx_ = (fpsIdx_ + 1) % 90;

                ImGui::Text("Compositor Frame Rate: %.1f FPS (%.2f ms/frame)", fps, fps > 0.0f ? 1000.0f / fps : 0.0f);
                ImGui::PlotLines("##FPSGraph", fpsHistory_, 90, fpsIdx_, "FPS", 0.0f, 144.0f, ImVec2(-1, 60));
                ImGui::Separator();

                if (ImGui::BeginTable("ProcTable", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
                    ImGui::TableSetupColumn("Process Name");
                    ImGui::TableSetupColumn("State");
                    ImGui::TableSetupColumn("Bundle ID");
                    ImGui::TableHeadersRow();

                    for (auto* w : windows_) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(w->title().c_str());
                        ImGui::TableSetColumnIndex(1);
                        if (!w->isVisible()) ImGui::TextDisabled("Inactive");
                        else if (w->isMinimized()) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1.0f), "Minimized");
                        else ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.4f, 1.0f), "Running");
                        ImGui::TableSetColumnIndex(2);
                        ImGui::Text("com.brianssoftware.osx.%s", w->id().c_str());
                    }
                    ImGui::EndTable();
                }
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Mach IPC & Tasks")) {
                if (ImGui::Button("Send Mach IPC Ping")) {
                    uint32_t senderPid = ipc.spawnTask("com.bosx.WindowServer", 37);
                    bosx::kernel::ipc::MachPortName p = 0;
                    ipc.allocatePort(100, bosx::kernel::ipc::MACH_PORT_RIGHT_RECEIVE, p);
                    ipc.sendMessage({p, 0, 42, senderPid, "mach_msg_ping"});
                    bosx::kernel::ipc::MachMessage rx{};
                    ipc.receiveMessage(100, p, rx);
                }
                ImGui::SameLine();
                if (ImGui::Button("Reset Kernel IPC")) {
                    ipc.reset();
                }
                ImGui::Separator();

                if (ImGui::BeginTable("MachTasksTable", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
                    ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 55.0f);
                    ImGui::TableSetupColumn("Darwin Task");
                    ImGui::TableSetupColumn("Priority", ImGuiTableColumnFlags_WidthFixed, 65.0f);
                    ImGui::TableSetupColumn("Slices", ImGuiTableColumnFlags_WidthFixed, 75.0f);
                    ImGui::TableHeadersRow();
                    for (const auto& t : ipc.tasks()) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::Text("%u", t.pid);
                        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(t.name.c_str());
                        ImGui::TableSetColumnIndex(2); ImGui::Text("%d", t.priority);
                        ImGui::TableSetColumnIndex(3); ImGui::Text("%llu", static_cast<unsigned long long>(t.scheduledSlices));
                    }
                    ImGui::EndTable();
                }

                ImGui::Separator();
                ImGui::TextDisabled("Kernel Mach Port & Message Audit Log");
                ImGui::BeginChild("IpcLog", ImVec2(0, 0), true);
                for (const auto& entry : ipc.auditLog()) {
                    ImGui::TextWrapped("%s", entry.c_str());
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }

private:
    std::vector<BSWindow*>& windows_;
    float fpsHistory_[90] = {60.0f};
    int fpsIdx_ = 0;
};

class CpuInspectorWindow : public BSWindow {
public:
    CpuInspectorWindow() : BSWindow("cpuinspector", "CPU Inspector", {150.0f, 70.0f, 760.0f, 470.0f}) {
        setVisible(false);
        std::snprintf(guestDataBuf_, sizeof(guestDataBuf_), "BriansSoftwareOSX!");
        std::snprintf(asmBuf_, sizeof(asmBuf_), "%s", R"(// X1 points to guest string buffer (0x100000200)
// Compute strlen(X1) into X7 using LDRB + CBZ loop:
MOVZ X7, #0
strlen_loop:
LDRB W8, [X1, #0]
CBZ X8, strlen_done
ADD X7, X7, #1
ADD X1, X1, #1
CMP X7, #64
B.LT strlen_loop
strlen_done:
MOVZ X0, #0
MOVZ X16, #1
SVC #0x80
)");
        runCustomAsm();
    }

    void runDemo() {
        asmError_.clear();
        bosx::kernel::emu::MachOUserSandbox sandbox;
        lastResult_ = sandbox.runBuiltInDemo();
    }

    void runCustomAsm() {
        auto assembled = bosx::kernel::emu::assembleArm64Text(asmBuf_);
        if (!assembled.ok) {
            asmError_ = assembled.errorMessage;
            return;
        }
        asmError_.clear();
        bosx::kernel::emu::MachOUserSandbox sandbox;
        lastResult_ = sandbox.runCustomCode(assembled.machineCode, guestDataBuf_);
    }

    void renderContent() override {
        if (ImGui::Button("Assemble & Execute")) {
            runCustomAsm();
        }
        ImGui::SameLine();
        if (ImGui::Button("Run Built-In Loop Demo")) {
            runDemo();
        }
        ImGui::SameLine();
        ImGui::Text("PC: 0x%llx | Insns: %llu | NZCV: %d%d%d%d",
            static_cast<unsigned long long>(lastResult_.finalCpu.pc),
            static_cast<unsigned long long>(lastResult_.instructionsExecuted),
            lastResult_.finalCpu.flagN ? 1 : 0,
            lastResult_.finalCpu.flagZ ? 1 : 0,
            lastResult_.finalCpu.flagC ? 1 : 0,
            lastResult_.finalCpu.flagV ? 1 : 0);

        if (!asmError_.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Assembler Error: %s", asmError_.c_str());
        }
        ImGui::Separator();

        ImGui::BeginChild("AsmPane", ImVec2(260, 0), true);
        ImGui::TextDisabled("Guest String @ X1 (0x100000200)");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##GuestStr", guestDataBuf_, sizeof(guestDataBuf_));
        ImGui::Separator();
        ImGui::TextDisabled("Interactive ARM64 Assembly");
        ImGui::InputTextMultiline("##AsmEditor", asmBuf_, sizeof(asmBuf_), ImVec2(-1, -1));
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("RegPane", ImVec2(230, 0), true);
        ImGui::TextDisabled("Registers (X0 - X30)");
        ImGui::Separator();
        if (ImGui::BeginTable("RegTable", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableSetupColumn("Reg", ImGuiTableColumnFlags_WidthFixed, 52.0f);
            ImGui::TableSetupColumn("64-Bit Value");
            ImGui::TableHeadersRow();
            for (int i = 0; i < 31; ++i) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (i == 29) ImGui::TextUnformatted("X29/FP");
                else if (i == 30) ImGui::TextUnformatted("X30/LR");
                else ImGui::Text("X%d", i);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("0x%016llx", static_cast<unsigned long long>(lastResult_.finalCpu.x[i]));
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("TracePane", ImVec2(0, 0), true);
        ImGui::TextDisabled("Execution & Syscall Trace");
        ImGui::Separator();
        for (const auto& line : lastResult_.traceLog) {
            ImGui::TextWrapped("%s", line.c_str());
        }
        if (!lastResult_.stdoutLog.empty()) {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "stdout: %s", lastResult_.stdoutLog.c_str());
        }
        ImGui::EndChild();
    }

private:
    char guestDataBuf_[256] = {0};
    char asmBuf_[4096] = {0};
    std::string asmError_;
    bosx::kernel::emu::EmuExecutionResult lastResult_{};
};

class SettingsWindow : public BSWindow {
public:
    SettingsWindow() : BSWindow("settings", "System Settings", {310.0f, 110.0f, 500.0f, 320.0f}) {
        setVisible(false);
    }

    void renderContent() override {
        ImGui::Text("BriansSoftwareOSX v0.9.0");
        ImGui::Separator();
        ImGui::BulletText("License: GNU AGPL-3.0-or-later");
        ImGui::BulletText("Compliance: 100%% Clean-Room Implementation");
        ImGui::BulletText("Window Controls: Aqua Traffic-Light Buttons");
        ImGui::BulletText("Launcher: Spotlight Search (Ctrl+Space / Cmd+Space)");
        ImGui::Separator();
        ImGui::ColorEdit3("Desktop Wallpaper Tint", wallpaperColor_);
    }

    const float* wallpaperColor() const noexcept { return wallpaperColor_; }

private:
    float wallpaperColor_[3] = {0.10f, 0.22f, 0.42f};
};

namespace {
bool containsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        }
    );
    return it != haystack.end();
}

void renderTrafficLights(BSWindow* w, ImGuiViewport* vp) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.95f, 0.30f, 0.28f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.42f, 0.40f, 1.0f));
    if (ImGui::Button(("##close_" + w->id().str()).c_str(), ImVec2(14, 14))) {
        w->setVisible(false);
    }
    ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.96f, 0.74f, 0.18f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.84f, 0.30f, 1.0f));
    if (ImGui::Button(("##min_" + w->id().str()).c_str(), ImVec2(14, 14))) {
        w->setMinimized(true);
    }
    ImGui::PopStyleColor(2);

    ImGui::SameLine(0.0f, 6.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.78f, 0.35f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.32f, 0.90f, 0.46f, 1.0f));
    if (ImGui::Button(("##zoom_" + w->id().str()).c_str(), ImVec2(14, 14))) {
        if (!w->isZoomed()) {
            w->setSavedFrame(w->frame());
            w->frame() = {12.0f, 34.0f, vp->Size.x - 24.0f, vp->Size.y - 115.0f};
            w->setZoomed(true);
        } else {
            w->frame() = w->savedFrame();
            w->setZoomed(false);
        }
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    ImGui::SameLine(0.0f, 12.0f);
    ImGui::TextDisabled("%s", w->title().c_str());
    ImGui::Separator();
}
} // namespace

int main(int argc, char** argv) {
    bool headless = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) {
            headless = true;
        }
    }

    if (headless) {
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    Uint32 winFlags = headless ? SDL_WINDOW_HIDDEN : (SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Window* window = SDL_CreateWindow(
        "BriansSoftwareOSX v0.9.0 Desktop Compositor",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        1280, 800, winFlags
    );
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    Uint32 renFlags = headless ? SDL_RENDERER_SOFTWARE : (SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, renFlags);
    if (!renderer && !headless) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 11.0f;
    style.ChildRounding = 7.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 9.0f;
    style.WindowBorderSize = 1.0f;
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.15f, 0.16f, 0.19f, 0.95f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.21f, 0.23f, 0.28f, 0.98f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.12f, 0.13f, 0.16f, 0.94f);

    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    std::vector<BSWindow*> windows;
    FinderWindow finder;
    TerminalWindow terminal;
    TextEditWindow textEdit;
    ActivityMonitorWindow activity(windows);
    CpuInspectorWindow cpuInspector;
    SettingsWindow settings;
    windows = {&finder, &terminal, &textEdit, &activity, &cpuInspector, &settings};

    bool spotlightOpen = false;
    bool focusSpotlight = false;
    char spotlightQuery[128] = {0};

    bool running = true;
    int frameCount = 0;

    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) {
                running = false;
            } else if (event.type == SDL_KEYDOWN) {
                bool mod = (event.key.keysym.mod & KMOD_CTRL) || (event.key.keysym.mod & KMOD_GUI);
                if (mod && event.key.keysym.sym == SDLK_SPACE) {
                    spotlightOpen = !spotlightOpen;
                    focusSpotlight = spotlightOpen;
                } else if (event.key.keysym.sym == SDLK_ESCAPE && spotlightOpen) {
                    spotlightOpen = false;
                }
            }
        }

        BSApplication::shared().mainRunLoop().tick();

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        ImGuiViewport* vp = ImGui::GetMainViewport();

        if (ImGui::BeginMainMenuBar()) {
            if (ImGui::BeginMenu("BOSX")) {
                if (ImGui::MenuItem("About BriansSoftwareOSX")) {
                    settings.setVisible(true);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("System Settings...")) {
                    settings.setVisible(true);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Shut Down...", "Cmd+Q")) {
                    running = false;
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu(BSApplication::shared().activeAppName().c_str())) {
                if (ImGui::MenuItem("Minimize Active", "Cmd+M")) {
                    for (auto* w : windows) {
                        if (w->title() == BSApplication::shared().activeAppName()) {
                            w->setMinimized(true);
                        }
                    }
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("New Finder Window", "Cmd+N")) {
                    finder.setVisible(true);
                }
                if (ImGui::MenuItem("New TextEdit Document")) {
                    textEdit.setVisible(true);
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Window")) {
                for (auto* w : windows) {
                    bool active = w->isVisible() && !w->isMinimized();
                    if (ImGui::MenuItem(w->title().c_str(), nullptr, &active)) {
                        w->setVisible(active);
                    }
                }
                ImGui::EndMenu();
            }

            std::time_t now = std::time(nullptr);
            char timeStr[64];
            std::strftime(timeStr, sizeof(timeStr), "%a %b %d  %I:%M %p", std::localtime(&now));
            float rightWidth = ImGui::CalcTextSize(timeStr).x + 95.0f;
            ImGui::SetCursorPosX(ImGui::GetWindowWidth() - rightWidth);

            if (ImGui::SmallButton("Spotlight")) {
                spotlightOpen = !spotlightOpen;
                focusSpotlight = spotlightOpen;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(timeStr);

            ImGui::EndMainMenuBar();
        }

        for (auto* w : windows) {
            if (!w->isVisible() || w->isMinimized()) continue;
            bool open = w->isVisible();
            ImGui::SetNextWindowPos(ImVec2(w->frame().x, w->frame().y), w->isZoomed() ? ImGuiCond_Always : ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(w->frame().width, w->frame().height), w->isZoomed() ? ImGuiCond_Always : ImGuiCond_FirstUseEver);

            if (ImGui::Begin(w->title().c_str(), &open, ImGuiWindowFlags_NoCollapse)) {
                if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
                    BSApplication::shared().setActiveAppName(w->title());
                }
                if (!w->isZoomed()) {
                    ImVec2 pos = ImGui::GetWindowPos();
                    ImVec2 sz = ImGui::GetWindowSize();
                    w->frame() = {pos.x, pos.y, sz.x, sz.y};
                }
                renderTrafficLights(w, vp);
                w->renderContent();
            }
            ImGui::End();
            w->setVisible(open);
        }

        if (spotlightOpen) {
            float spWidth = 480.0f;
            ImGui::SetNextWindowPos(ImVec2((vp->Size.x - spWidth) * 0.5f, 110.0f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(spWidth, 0.0f), ImGuiCond_Always);
            ImGuiWindowFlags spFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.14f, 0.16f, 0.21f, 0.96f));
            if (ImGui::Begin("##Spotlight", nullptr, spFlags)) {
                if (focusSpotlight) {
                    ImGui::SetKeyboardFocusHere();
                    focusSpotlight = false;
                }
                ImGui::SetNextItemWidth(-1);
                ImGui::InputTextWithHint("##SpotlightInput", "Spotlight Search (Apps & Workspace Files)...", spotlightQuery, sizeof(spotlightQuery));
                ImGui::Separator();

                std::string q(spotlightQuery);
                for (auto* w : windows) {
                    if (containsCaseInsensitive(w->title().str(), q)) {
                        std::string itemLabel = std::string("[App] ") + w->title().c_str();
                        if (ImGui::Selectable(itemLabel.c_str())) {
                            w->setVisible(true);
                            BSApplication::shared().setActiveAppName(w->title());
                            spotlightOpen = false;
                            spotlightQuery[0] = '\0';
                        }
                    }
                }
                if (!q.empty()) {
                    for (const auto& entry : finder.entries()) {
                        std::string fname = entry.path().filename().string();
                        if (containsCaseInsensitive(fname, q)) {
                            std::string fileLabel = "[File] " + fname;
                            if (ImGui::Selectable(fileLabel.c_str())) {
                                finder.setVisible(true);
                                BSApplication::shared().setActiveAppName("Finder");
                                spotlightOpen = false;
                                spotlightQuery[0] = '\0';
                            }
                        }
                    }
                }
            }
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
        }

        float dockWidth = 646.0f;
        float dockHeight = 64.0f;
        ImGui::SetNextWindowPos(
            ImVec2((vp->Size.x - dockWidth) * 0.5f, vp->Size.y - dockHeight - 10.0f),
            ImGuiCond_Always
        );
        ImGui::SetNextWindowSize(ImVec2(dockWidth, dockHeight), ImGuiCond_Always);
        ImGuiWindowFlags dockFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                     ImGuiWindowFlags_NoSavedSettings;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 18.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.18f, 0.20f, 0.25f, 0.84f));
        if (ImGui::Begin("##AquaDock", nullptr, dockFlags)) {
            for (size_t i = 0; i < windows.size(); ++i) {
                BSWindow* w = windows[i];
                if (i > 0) ImGui::SameLine();
                ImGui::BeginGroup();
                if (ImGui::Button(w->title().c_str(), ImVec2(98, 36))) {
                    if (w->isVisible() && !w->isMinimized()) {
                        w->setMinimized(true);
                    } else {
                        w->setVisible(true);
                        BSApplication::shared().setActiveAppName(w->title());
                    }
                }
                float btnCenter = ImGui::GetItemRectMin().x + (ImGui::GetItemRectSize().x * 0.5f);
                if (w->isVisible()) {
                    ImGui::GetWindowDrawList()->AddCircleFilled(
                        ImVec2(btnCenter, ImGui::GetItemRectMax().y + 5.0f),
                        2.5f,
                        w->isMinimized() ? IM_COL32(245, 190, 50, 255) : IM_COL32(120, 210, 255, 255)
                    );
                }
                ImGui::EndGroup();
            }
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        ImGui::Render();
        const float* bg = settings.wallpaperColor();
        SDL_SetRenderDrawColor(
            renderer,
            static_cast<Uint8>(bg[0] * 255.0f),
            static_cast<Uint8>(bg[1] * 255.0f),
            static_cast<Uint8>(bg[2] * 255.0f),
            255
        );
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);

        if (headless && ++frameCount >= 5) {
            running = false;
        }
    }

    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
