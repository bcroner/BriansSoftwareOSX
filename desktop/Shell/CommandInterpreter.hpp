// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <vector>

namespace bosx::shell {

constexpr size_t MAX_TEXT_FILE = 1024 * 1024;

// Reads a text file, refusing anything binary or over MAX_TEXT_FILE so that an editor can
// never save back a truncated or mangled copy.
bool loadTextFile(const std::filesystem::path& path, std::string& out, std::string& error);
bool saveTextFile(const std::filesystem::path& path, const std::string& text, std::string& error);

// Splits on spaces; single and double quotes group words and a backslash escapes.
bool splitCommand(const std::string& line, std::vector<std::string>& out, std::string& error);

// The Terminal's brain, kept free of UI code so it can be tested.
class CommandInterpreter {
public:
    using Lines = std::vector<std::string>;
    struct Result {
        Lines lines;
        bool clear = false;
    };

    explicit CommandInterpreter(std::string selfPath = "");

    // Slow commands (network, guest programs) return at once and deliver through poll().
    Result execute(const std::string& line);
    Lines poll();
    bool busy() const { return job_.valid(); }
    void wait() { if (job_.valid()) job_.wait(); }

    const std::filesystem::path& cwd() const noexcept { return cwd_; }

    // `open <file>` hands the path to the desktop.
    std::function<void(const std::filesystem::path&)> onOpen;

private:
    std::filesystem::path cwd_;
    std::string selfPath_;
    std::future<Lines> job_;

    std::filesystem::path resolve(const std::string& arg) const;
    void start(std::function<Lines()> fn);
};

} // namespace bosx::shell
