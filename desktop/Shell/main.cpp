// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "BSFoundation.hpp"
#include "BSAppKit.hpp"
#include "MachOLoader.hpp"

#include <SDL.h>
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#include <filesystem>
#include <vector>
#include <string>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace fs = std::filesystem;
using namespace bosx::foundation;
using namespace bosx::appkit;

class FinderWindow : public BSWindow {
public:
    FinderWindow() : BSWindow("finder", "Finder", {80.0f, 65.0f, 680.0f, 430.0f}) {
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

    void renderContent() override {
        ImGui::BeginChild("Sidebar", ImVec2(150, 0), true);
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
                        refresh();
                        break;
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
        ImGui::EndChild();
    }

private:
    fs::path currentPath_;
    std::vector<fs::directory_entry> entries_;
};

class TerminalWindow : public BSWindow {
public:
    TerminalWindow() : BSWindow("terminal", "Terminal - zsh - 80x24", {220.0f, 140.0f, 600.0f, 360.0f}) {
        history_.push_back("BriansSoftwareOSX Darwin-Compatible Clean-Room Shell v0.1.0");
        history_.push_back("Type 'help', 'uname', 'macho', or 'clear'.");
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
            history_.push_back("Available commands: help, uname, macho, clear");
        } else if (cmd == "uname") {
            history_.push_back("BriansSoftwareOSX 0.1.0 Clean-Room Kernel (AGPL-3.0-or-later)");
        } else if (cmd == "macho") {
            bosx::kernel::macho::MachHeader64 hdr{};
            hdr.magic = bosx::kernel::macho::MH_MAGIC_64;
            hdr.cputype = bosx::kernel::macho::CPU_TYPE_ARM64;
            auto parsed = bosx::kernel::macho::parseMachO64(
                reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr));
            history_.push_back(parsed.valid
                ? "Mach-O 64-bit parser self-test: PASSED (MH_MAGIC_64 verified)"
                : "Mach-O 64-bit parser self-test: FAILED");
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

class SettingsWindow : public BSWindow {
public:
    SettingsWindow() : BSWindow("settings", "System Settings", {310.0f, 110.0f, 520.0f, 340.0f}) {
        setVisible(false);
    }

    void renderContent() override {
        ImGui::Text("BriansSoftwareOSX v0.1.0");
        ImGui::Separator();
        ImGui::BulletText("License: GNU AGPL-3.0-or-later");
        ImGui::BulletText("Compliance: 100%% Clean-Room Implementation");
        ImGui::BulletText("Frameworks: BSFoundation + BSAppKit (C++20)");
        ImGui::BulletText("Compositor: Aqua-Inspired SDL2 + Dear ImGui");
        ImGui::Separator();
        ImGui::ColorEdit3("Desktop Wallpaper Tint", wallpaperColor_);
    }

    const float* wallpaperColor() const noexcept { return wallpaperColor_; }

private:
    float wallpaperColor_[3] = {0.11f, 0.24f, 0.44f};
};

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
        "BriansSoftwareOSX Desktop Compositor",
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
    style.WindowRounding = 10.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 8.0f;
    style.WindowBorderSize = 1.0f;
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.16f, 0.17f, 0.20f, 0.95f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.22f, 0.24f, 0.29f, 0.98f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.13f, 0.14f, 0.17f, 0.94f);

    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    FinderWindow finder;
    TerminalWindow terminal;
    SettingsWindow settings;
    std::vector<BSWindow*> windows = {&finder, &terminal, &settings};

    bool running = true;
    int frameCount = 0;

    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) {
                running = false;
            }
        }

        BSApplication::shared().mainRunLoop().tick();

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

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
                if (ImGui::MenuItem("Hide Window", "Cmd+H")) {
                    for (auto* w : windows) {
                        if (w->title() == BSApplication::shared().activeAppName()) {
                            w->setVisible(false);
                        }
                    }
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("File")) {
                if (ImGui::MenuItem("New Finder Window", "Cmd+N")) {
                    finder.setVisible(true);
                }
                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Window")) {
                for (auto* w : windows) {
                    bool vis = w->isVisible();
                    if (ImGui::MenuItem(w->title().c_str(), nullptr, &vis)) {
                        w->setVisible(vis);
                    }
                }
                ImGui::EndMenu();
            }

            std::time_t now = std::time(nullptr);
            char timeStr[64];
            std::strftime(timeStr, sizeof(timeStr), "%a %b %d  %I:%M %p", std::localtime(&now));
            float textWidth = ImGui::CalcTextSize(timeStr).x;
            ImGui::SetCursorPosX(ImGui::GetWindowWidth() - textWidth - 16.0f);
            ImGui::TextUnformatted(timeStr);

            ImGui::EndMainMenuBar();
        }

        for (auto* w : windows) {
            if (!w->isVisible()) continue;
            bool open = w->isVisible();
            ImGui::SetNextWindowPos(ImVec2(w->frame().x, w->frame().y), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(w->frame().width, w->frame().height), ImGuiCond_FirstUseEver);
            if (ImGui::Begin(w->title().c_str(), &open)) {
                if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
                    BSApplication::shared().setActiveAppName(w->title());
                }
                w->renderContent();
            }
            ImGui::End();
            w->setVisible(open);
        }

        ImGuiViewport* vp = ImGui::GetMainViewport();
        float dockWidth = 360.0f;
        float dockHeight = 56.0f;
        ImGui::SetNextWindowPos(
            ImVec2((vp->Size.x - dockWidth) * 0.5f, vp->Size.y - dockHeight - 12.0f),
            ImGuiCond_Always
        );
        ImGui::SetNextWindowSize(ImVec2(dockWidth, dockHeight), ImGuiCond_Always);
        ImGuiWindowFlags dockFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                     ImGuiWindowFlags_NoSavedSettings;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 16.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.18f, 0.20f, 0.25f, 0.82f));
        if (ImGui::Begin("##AquaDock", nullptr, dockFlags)) {
            if (ImGui::Button("Finder", ImVec2(105, 38))) {
                finder.setVisible(!finder.isVisible());
                BSApplication::shared().setActiveAppName("Finder");
            }
            ImGui::SameLine();
            if (ImGui::Button("Terminal", ImVec2(105, 38))) {
                terminal.setVisible(!terminal.isVisible());
                BSApplication::shared().setActiveAppName(terminal.title());
            }
            ImGui::SameLine();
            if (ImGui::Button("Settings", ImVec2(105, 38))) {
                settings.setVisible(!settings.isVisible());
                BSApplication::shared().setActiveAppName("System Settings");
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
