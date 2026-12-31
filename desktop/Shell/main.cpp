// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "BSFoundation.hpp"
#include "BSAppKit.hpp"
#include "MachOLoader.hpp"
#include "MachOEmulator.hpp"
#include "Arm64Assembler.hpp"
#include "MachIPC.hpp"
#include "BSVersion.hpp"
#include "CommandInterpreter.hpp"

#include <SDL.h>
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#include <filesystem>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>
#include <functional>
#include <cctype>
#include <cfloat>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace fs = std::filesystem;
using namespace bosx::foundation;
using namespace bosx::appkit;

namespace {
// ImGui::InputTextMultiline over a std::string that grows with the text.
int growString(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
}

bool inputTextMultiline(const char* label, std::string& text, ImVec2 size) {
    return ImGui::InputTextMultiline(label, text.data(), text.capacity() + 1, size,
        ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_AllowTabInput, growString, &text);
}
} // namespace

class FinderWindow : public BSWindow {
public:
    FinderWindow() : BSWindow("finder", "Finder", {70.0f, 55.0f, 650.0f, 410.0f}) {
        std::error_code ec;
        startPath_ = fs::current_path(ec);
        if (ec) startPath_ = "/";
        goTo(startPath_);
    }

    std::function<void(const fs::path&)> onOpenText;

    void goTo(const fs::path& dir) {
        currentPath_ = dir;
        selectedName_.clear();
        status_.clear();
        selectedMachO_ = {};
        refresh();
    }

    void refresh() {
        entries_.clear();
        std::error_code ec;
        for (fs::directory_iterator it(currentPath_, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code typeEc;
            const bool isDir = it->is_directory(typeEc);
            const bool isFile = it->is_regular_file(typeEc);
            const auto size = isFile ? it->file_size(typeEc) : 0;
            entries_.push_back({it->path(), it->path().filename().string(), isDir, isFile, typeEc ? 0 : size});
        }
        if (ec) status_ = "Cannot read this folder: " + ec.message();
        std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
            return a.isDir != b.isDir ? a.isDir : a.name < b.name;
        });
    }

    // Folders open here, Mach-O files open the inspector, and text files open in TextEdit.
    void open(const fs::path& path) {
        std::error_code ec;
        setVisible(true);
        if (fs::is_directory(path, ec)) {
            goTo(path);
            return;
        }
        if (path.parent_path() != currentPath_) goTo(path.parent_path());
        select(path);
        if (!selectedMachO_.valid && onOpenText) onOpenText(path);
    }

    struct Entry {
        fs::path path;
        std::string name;
        bool isDir = false;
        bool isFile = false;
        std::uintmax_t size = 0;
    };

    const std::vector<Entry>& entries() const noexcept { return entries_; }

    void renderContent() override {
        ImGui::BeginChild("Sidebar", ImVec2(145, 0), true);
        ImGui::TextDisabled("Favorites");
        if (ImGui::Selectable("Home")) {
            if (const char* home = std::getenv("HOME")) {
                goTo(home);
            }
        }
        if (ImGui::Selectable("Project Root")) {
            goTo(startPath_);
        }
        if (ImGui::Selectable("/tmp")) {
            goTo("/tmp");
        }
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("FileView", ImVec2(0, 0), true);
        if (ImGui::Button("< Up") && currentPath_.has_parent_path()) {
            goTo(currentPath_.parent_path());
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) refresh();
        ImGui::SameLine();
        ImGui::Text("%s", currentPath_.string().c_str());
        ImGui::Separator();

        if (ImGui::BeginTable("FinderTable", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn("Name");
            ImGui::TableSetupColumn("Kind");
            ImGui::TableSetupColumn("Size");
            ImGui::TableHeadersRow();

            fs::path toOpen;
            for (const auto& entry : entries_) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                const std::string label = (entry.isDir ? "[DIR] " : "      ") + entry.name + "##" + entry.name;
                if (ImGui::Selectable(label.c_str(), entry.name == selectedName_,
                        ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                    if (entry.isDir || ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) toOpen = entry.path;
                    else select(entry.path);
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(entry.isDir ? "Folder" : entry.isFile ? "Document" : "Special");
                ImGui::TableSetColumnIndex(2);
                if (entry.isFile) ImGui::Text("%llu B", static_cast<unsigned long long>(entry.size));
                else ImGui::TextUnformatted("--");
            }
            ImGui::EndTable();
            if (!toOpen.empty()) open(toOpen);  // after the loop: this replaces entries_
        }
        if (!status_.empty()) ImGui::TextDisabled("%s", status_.c_str());
        if (selectedMachO_.valid) {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.4f, 0.85f, 1.0f, 1.0f),
                "Mach-O 64 Inspector: %s | Arch: %s%s | Entry: 0x%llx | Segments: %u | Dylibs: %zu",
                selectedName_.c_str(),
                selectedMachO_.archName.c_str(),
                selectedMachO_.isUniversalFat ? " (Universal Fat)" : "",
                static_cast<unsigned long long>(selectedMachO_.entryVaddr),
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
    fs::path startPath_;
    fs::path currentPath_;
    std::vector<Entry> entries_;
    std::string selectedName_;
    std::string status_;
    bosx::kernel::macho::ParsedMachO selectedMachO_;

    void select(const fs::path& path) {
        selectedName_ = path.filename().string();
        selectedMachO_ = bosx::kernel::macho::parseMachO64File(path.string());
    }
};

class TerminalWindow : public BSWindow {
public:
    explicit TerminalWindow(const std::string& selfPath)
        : BSWindow("terminal", "Terminal", {210.0f, 130.0f, 580.0f, 350.0f}), shell_(selfPath) {
        history_.push_back("BriansSoftwareOSX Darwin-Compatible Clean-Room Shell v" BOSX_VERSION);
        history_.push_back("Type 'help' to list commands. Up and Down recall earlier ones.");
    }

    bosx::shell::CommandInterpreter& shell() noexcept { return shell_; }

    void renderContent() override {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.11f, 0.96f));
        ImGui::BeginChild("TermScroll", ImVec2(0, -32), true);
        for (const auto& line : history_) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(line.c_str());
            ImGui::PopTextWrapPos();
        }
        if (shell_.busy()) ImGui::TextDisabled("running...");
        if (scrollToBottom_) {
            ImGui::SetScrollHereY(1.0f);
            scrollToBottom_ = false;
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        const std::string dir = shell_.cwd().filename().string();
        ImGui::Text("%s bosx%%", dir.empty() ? "/" : dir.c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##TermInput", inputBuf_, sizeof(inputBuf_),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, recall, this)) {
            const std::string cmd(inputBuf_);
            inputBuf_[0] = '\0';
            run(cmd);
            ImGui::SetKeyboardFocusHere(-1);
        }
    }

    void run(const std::string& cmd) {
        append({"bosx% " + cmd});
        if (!cmd.empty() && (commands_.empty() || commands_.back() != cmd)) commands_.push_back(cmd);
        recallIndex_ = commands_.size();
        const auto result = shell_.execute(cmd);
        if (result.clear) history_.clear();
        append(result.lines);
    }

    // Collects output from slow commands, even while the window is hidden.
    void pollShell() {
        const auto lines = shell_.poll();
        if (!lines.empty()) append(lines);
    }

private:
    static constexpr size_t kMaxLines = 5000;

    void append(const std::vector<std::string>& lines) {
        history_.insert(history_.end(), lines.begin(), lines.end());
        if (history_.size() > kMaxLines) history_.erase(history_.begin(), history_.end() - kMaxLines);
        scrollToBottom_ = true;
    }

    static int recall(ImGuiInputTextCallbackData* data) {
        auto* self = static_cast<TerminalWindow*>(data->UserData);
        size_t& i = self->recallIndex_;
        if (data->EventKey == ImGuiKey_UpArrow && i > 0) --i;
        else if (data->EventKey == ImGuiKey_DownArrow && i < self->commands_.size()) ++i;
        else return 0;
        data->DeleteChars(0, data->BufTextLen);
        if (i < self->commands_.size()) data->InsertChars(0, self->commands_[i].c_str());
        return 0;
    }

    bosx::shell::CommandInterpreter shell_;
    char inputBuf_[512] = {0};
    std::vector<std::string> history_;
    std::vector<std::string> commands_;
    size_t recallIndex_ = 0;
    bool scrollToBottom_ = false;
};

class TextEditWindow : public BSWindow {
public:
    TextEditWindow() : BSWindow("textedit", "TextEdit", {340.0f, 160.0f, 520.0f, 340.0f}) {
        setVisible(false);
        std::snprintf(pathBuf_, sizeof(pathBuf_), "/tmp/bosx_note.txt");
        text_ = "Welcome to BriansSoftwareOSX v" BOSX_VERSION " TextEdit!\n";
    }

    // Asks first if there are unsaved changes.
    void openFile(const fs::path& path) {
        setVisible(true);
        pendingOpen_ = path;
        if (!modified_) loadPending();
        else askDiscard_ = true;
    }

    void newDocument() {
        setVisible(true);
        pendingOpen_.clear();
        if (!modified_) loadPending();
        else askDiscard_ = true;
    }

    void save() {
        std::string error;
        if (bosx::shell::saveTextFile(pathBuf_, text_, error)) {
            modified_ = false;
            status_ = "Saved";
        } else {
            status_ = "Not saved: " + error;
        }
    }

    void renderContent() override {
        ImGui::SetNextItemWidth(260.0f);
        ImGui::InputText("##Path", pathBuf_, sizeof(pathBuf_));
        ImGui::SameLine();
        if (ImGui::Button("Open")) openFile(pathBuf_);
        ImGui::SameLine();
        if (ImGui::Button("Save")) save();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu bytes%s  %s", text_.size(), modified_ ? ", edited" : "", status_.c_str());

        if (inputTextMultiline("##Editor", text_, ImVec2(-1, -1))) {
            modified_ = true;
            status_.clear();
        }

        if (askDiscard_) {
            ImGui::OpenPopup("Discard changes?");
            askDiscard_ = false;
        }
        if (ImGui::BeginPopupModal("Discard changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("The current document has changes that are not saved.");
            if (ImGui::Button("Discard Them")) { loadPending(); ImGui::CloseCurrentPopup(); }
            ImGui::SameLine();
            if (ImGui::Button("Keep Editing")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

private:
    void loadPending() {
        if (pendingOpen_.empty()) {
            text_.clear();
            std::snprintf(pathBuf_, sizeof(pathBuf_), "/tmp/untitled.txt");
            modified_ = false;
            status_ = "New document";
            return;
        }
        const std::string path = pendingOpen_.string();
        std::string error;
        if (path.size() >= sizeof(pathBuf_)) error = "path is too long";
        if (error.empty() && bosx::shell::loadTextFile(pendingOpen_, text_, error)) {
            std::snprintf(pathBuf_, sizeof(pathBuf_), "%s", path.c_str());
            modified_ = false;
            status_ = "Opened";
        } else {
            status_ = "Cannot open " + pendingOpen_.filename().string() + ": " + error;
        }
    }

    char pathBuf_[1024] = {0};
    std::string text_;
    std::string status_;
    fs::path pendingOpen_;
    bool modified_ = false;
    bool askDiscard_ = false;
};

class ActivityMonitorWindow : public BSWindow {
public:
    ActivityMonitorWindow(std::vector<BSWindow*>& allWindows)
        : BSWindow("activity", "Activity Monitor", {250.0f, 85.0f, 620.0f, 410.0f}), windows_(allWindows) {
        setVisible(false);
    }

    void renderContent() override {
        auto& ipc = bosx::kernel::ipc::MachKernelIPC::shared();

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
                    ipc.deallocatePort(100, p);
                    ipc.terminateTask(senderPid);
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

        if (lastResult_.ok) {
            ImGui::TextDisabled("%s, status %d", bosx::kernel::emu::stopReasonName(lastResult_.stopReason), lastResult_.exitCode);
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.70f, 0.30f, 1.0f), "Stopped: %s. %s",
                bosx::kernel::emu::stopReasonName(lastResult_.stopReason), lastResult_.stopDetail.c_str());
        }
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
        ImGui::BeginChild("TracePane", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextDisabled("Execution & Syscall Trace");
        ImGui::Separator();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(lastResult_.traceLog.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                ImGui::TextUnformatted(lastResult_.traceLog[static_cast<size_t>(i)].c_str());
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
        ImGui::Text("BriansSoftwareOSX v" BOSX_VERSION);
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

bool lightButton(const std::string& id, ImVec4 color, const char* tip) {
    ImGui::PushStyleColor(ImGuiCol_Button, color);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(color.x + 0.1f, color.y + 0.1f, color.z + 0.1f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(color.x * 0.8f, color.y * 0.8f, color.z * 0.8f, 1.0f));
    const bool clicked = ImGui::Button(("##" + id).c_str(), ImVec2(14, 14));
    ImGui::PopStyleColor(3);
    ImGui::SetItemTooltip("%s", tip);
    return clicked;
}

void toggleZoom(BSWindow* w, const ImGuiViewport* vp) {
    if (!w->isZoomed()) {
        w->setSavedFrame(w->frame());
        w->frame() = {12.0f, 34.0f, vp->Size.x - 24.0f, vp->Size.y - 115.0f};
        w->setZoomed(true);
    } else {
        w->frame() = w->savedFrame();
        w->setZoomed(false);
        w->setFrameDirty(true);  // move the window back on the next frame
    }
}

// The window's title bar: close, minimize, zoom, then the title.
void renderTrafficLights(BSWindow* w, const ImGuiViewport* vp) {
    const std::string id = w->id().str();
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);  // or Return could close a window that just opened
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f);
    if (lightButton("close_" + id, ImVec4(0.95f, 0.30f, 0.28f, 1.0f), "Close")) w->setVisible(false);
    ImGui::SameLine(0.0f, 6.0f);
    if (lightButton("min_" + id, ImVec4(0.96f, 0.74f, 0.18f, 1.0f), "Minimize")) w->setMinimized(true);
    ImGui::SameLine(0.0f, 6.0f);
    if (lightButton("zoom_" + id, ImVec4(0.20f, 0.78f, 0.35f, 1.0f), "Zoom")) toggleZoom(w, vp);
    ImGui::PopStyleVar();
    ImGui::PopItemFlag();

    ImGui::SameLine(0.0f, 12.0f);
    ImGui::TextUnformatted(w->title().c_str());
    ImGui::Separator();
}

bool saveScreenshot(SDL_Renderer* renderer, const std::string& path) {
    int w = 0, h = 0;
    SDL_GetRendererOutputSize(renderer, &w, &h);
    SDL_Surface* shot = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    const bool ok = shot && SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ARGB8888, shot->pixels, shot->pitch) == 0 &&
                    SDL_SaveBMP(shot, path.c_str()) == 0;
    if (!ok) std::fprintf(stderr, "screenshot failed: %s\n", SDL_GetError());
    if (shot) SDL_FreeSurface(shot);
    return ok;
}
} // namespace

int main(int argc, char** argv) {
    bool headless = false;
    std::string screenshotPath;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--headless") == 0) {
            headless = true;
        } else if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            headless = true;
            screenshotPath = argv[++i];
        } else if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("BriansSoftwareOSX v%s\n", BOSX_VERSION);
            return 0;
        } else {
            std::fprintf(stderr, "usage: %s [--headless] [--screenshot file.bmp] [--version]\n", argv[0]);
            return std::strcmp(argv[i], "--help") == 0 ? 0 : 2;
        }
    }

    if (headless) {
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    }
    SDL_SetHint("SDL_QUIT_ON_LAST_WINDOW_CLOSE", "0");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    Uint32 winFlags = headless ? SDL_WINDOW_HIDDEN : (SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Window* window = SDL_CreateWindow(
        "BriansSoftwareOSX v" BOSX_VERSION " Desktop Compositor",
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

    // Window layout belongs to the user, not to whatever folder the shell was started from.
    std::string iniPath;
    if (!headless) {
        if (char* pref = SDL_GetPrefPath("BriansSoftware", "BriansSoftwareOSX")) {
            iniPath = std::string(pref) + "imgui.ini";
            SDL_free(pref);
        }
    }
    io.IniFilename = iniPath.empty() ? nullptr : iniPath.c_str();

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
    TerminalWindow terminal(argv[0]);
    TextEditWindow textEdit;
    ActivityMonitorWindow activity(windows);
    CpuInspectorWindow cpuInspector;
    SettingsWindow settings;
    windows = {&finder, &terminal, &textEdit, &activity, &cpuInspector, &settings};

    finder.onOpenText = [&](const fs::path& p) {
        textEdit.openFile(p);
        ImGui::SetWindowFocus(textEdit.title().c_str());
    };
    terminal.shell().onOpen = [&](const fs::path& p) { finder.open(p); };

    auto& runLoop = BSApplication::shared().mainRunLoop();
    runLoop.scheduleTimer(std::chrono::milliseconds(50), [&] { terminal.pollShell(); }, true);
    runLoop.scheduleTimer(std::chrono::milliseconds(10),
        [] { bosx::kernel::ipc::MachKernelIPC::shared().runSchedulerTick(); }, true);

    auto activeWindow = [&]() -> BSWindow* {
        for (auto* w : windows) {
            if (w->title() == BSApplication::shared().activeAppName()) return w;
        }
        return nullptr;
    };
    auto activate = [&](BSWindow* w) {
        w->setVisible(true);
        BSApplication::shared().setActiveAppName(w->title());
        ImGui::SetWindowFocus(w->title().c_str());
    };

    if (headless) terminal.run("run-macho");  // so the smoke test covers the sandbox too

    bool spotlightOpen = false;
    bool focusSpotlight = false;
    char spotlightQuery[128] = {0};

    bool running = true;
    int frameCount = 0;
    int exitCode = 0;

    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) {
                running = false;
            } else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE) {
                // SDL's macOS menu also turns Cmd+W into a close request; that shortcut is ours.
                if (!(SDL_GetModState() & KMOD_GUI)) running = false;
            } else if (event.type == SDL_KEYDOWN) {
                bool mod = (event.key.keysym.mod & KMOD_CTRL) || (event.key.keysym.mod & KMOD_GUI);
                if (mod && event.key.keysym.sym == SDLK_SPACE) {
                    spotlightOpen = !spotlightOpen;
                    focusSpotlight = spotlightOpen;
                } else if (event.key.keysym.sym == SDLK_ESCAPE && spotlightOpen) {
                    spotlightOpen = false;
                } else if (mod && event.key.repeat == 0) {
                    BSWindow* active = activeWindow();
                    switch (event.key.keysym.sym) {
                        case SDLK_q: running = false; break;
                        // Cmd+M belongs to macOS, which minimizes the whole desktop window.
                        case SDLK_m: if (active && (event.key.keysym.mod & KMOD_CTRL)) active->setMinimized(true); break;
                        case SDLK_w: if (active) active->setVisible(false); break;
                        case SDLK_n: activate(&finder); break;
                        case SDLK_s: if (textEdit.isVisible() && active == &textEdit) textEdit.save(); break;
                        default: break;
                    }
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
                    activate(&settings);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("System Settings...")) {
                    activate(&settings);
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Shut Down...", "Cmd+Q")) {
                    running = false;
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu(BSApplication::shared().activeAppName().c_str())) {
                if (ImGui::MenuItem("Close Window", "Cmd+W")) {
                    if (BSWindow* w = activeWindow()) w->setVisible(false);
                }
                if (ImGui::MenuItem("Minimize Active", "Ctrl+M")) {
                    if (BSWindow* w = activeWindow()) w->setMinimized(true);
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("New Finder Window", "Cmd+N")) {
                    activate(&finder);
                }
                if (ImGui::MenuItem("New TextEdit Document")) {
                    activate(&textEdit);
                    textEdit.newDocument();
                }
                if (ImGui::MenuItem("Save TextEdit Document", "Cmd+S", false, textEdit.isVisible())) {
                    textEdit.save();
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
            const ImGuiCond cond = (w->isZoomed() || w->isFrameDirty()) ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
            ImGui::SetNextWindowPos(ImVec2(w->frame().x, w->frame().y), cond);
            ImGui::SetNextWindowSize(ImVec2(w->frame().width, w->frame().height), cond);
            ImGui::SetNextWindowSizeConstraints(ImVec2(240.0f, 140.0f), ImVec2(FLT_MAX, FLT_MAX));
            w->setFrameDirty(false);

            // Closing or minimizing changes the window's own state, which is read next frame.
            if (ImGui::Begin(w->title().c_str(), nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse)) {
                if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
                    BSApplication::shared().setActiveAppName(w->title());
                }
                if (!w->isZoomed()) {
                    ImVec2 pos = ImGui::GetWindowPos();
                    ImVec2 sz = ImGui::GetWindowSize();
                    // Keep the title bar reachable if the desktop shrank or the saved layout is off-screen.
                    const ImVec2 kept(std::clamp(pos.x, 60.0f - sz.x, std::max(0.0f, vp->Size.x - 60.0f)),
                                      std::clamp(pos.y, 20.0f, std::max(20.0f, vp->Size.y - 110.0f)));
                    if (kept.x != pos.x || kept.y != pos.y) {
                        ImGui::SetWindowPos(kept);
                        pos = kept;
                    }
                    w->frame() = {pos.x, pos.y, sz.x, sz.y};
                }
                renderTrafficLights(w, vp);
                w->renderContent();
            }
            ImGui::End();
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
                const bool enter = ImGui::InputTextWithHint("##SpotlightInput", "Spotlight Search (Apps & Workspace Files)...",
                    spotlightQuery, sizeof(spotlightQuery), ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::Separator();

                std::string q(spotlightQuery);
                if (enter && !q.empty()) {  // Return opens the first matching app
                    for (auto* w : windows) {
                        if (!containsCaseInsensitive(w->title().str(), q)) continue;
                        activate(w);
                        spotlightOpen = false;
                        spotlightQuery[0] = '\0';
                        q.clear();
                        break;
                    }
                }
                for (auto* w : windows) {
                    if (containsCaseInsensitive(w->title().str(), q)) {
                        std::string itemLabel = std::string("[App] ") + w->title().c_str();
                        if (ImGui::Selectable(itemLabel.c_str())) {
                            activate(w);
                            spotlightOpen = false;
                            spotlightQuery[0] = '\0';
                        }
                    }
                }
                if (!q.empty()) {
                    fs::path toOpen;  // opening can replace finder.entries()
                    for (const auto& entry : finder.entries()) {
                        const std::string& fname = entry.name;
                        if (containsCaseInsensitive(fname, q)) {
                            std::string fileLabel = "[File] " + fname;
                            if (ImGui::Selectable(fileLabel.c_str())) {
                                toOpen = entry.path;
                                spotlightOpen = false;
                                spotlightQuery[0] = '\0';
                            }
                        }
                    }
                    if (!toOpen.empty()) {
                        activate(&finder);
                        finder.open(toOpen);
                    }
                }
            }
            ImGui::End();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
        }

        constexpr float dockButton = 124.0f;
        const float dockWidth = static_cast<float>(windows.size()) * (dockButton + ImGui::GetStyle().ItemSpacing.x) +
                                2.0f * ImGui::GetStyle().WindowPadding.x - ImGui::GetStyle().ItemSpacing.x;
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
                if (ImGui::Button(w->title().c_str(), ImVec2(dockButton, 36))) {
                    if (w->isVisible() && !w->isMinimized()) {
                        w->setMinimized(true);
                    } else {
                        activate(w);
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
        // On Retina displays the drawable has more pixels than the window has points.
        SDL_RenderSetScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        if (headless && ++frameCount >= 5) {
            terminal.shell().wait();
            terminal.pollShell();
            if (frameCount >= 8) {
                if (!screenshotPath.empty() && !saveScreenshot(renderer, screenshotPath)) exitCode = 1;
                running = false;
            }
        }
        SDL_RenderPresent(renderer);
    }

    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return exitCode;
}
