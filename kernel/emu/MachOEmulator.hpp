// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include "MachOLoader.hpp"
#include <cstdint>
#include <string>
#include <vector>
#include <array>

namespace bosx::kernel::emu {

constexpr uint32_t DARWIN_SYSCALL_CLASS_UNIX = 0x2000000u;
constexpr uint32_t SYS_exit   = 1u;
constexpr uint32_t SYS_read   = 3u;
constexpr uint32_t SYS_write  = 4u;
constexpr uint32_t SYS_getpid = 20u;

struct MappedRegion {
    std::string segname;
    uint64_t vmaddr = 0;
    uint64_t vmsize = 0;
    uint32_t prot = 0;
    std::vector<uint8_t> memory;
};

struct Arm64CpuState {
    std::array<uint64_t, 31> x{};
    uint64_t sp = 0x16fdf0000ULL;
    uint64_t pc = 0;
    bool flagN = false;
    bool flagZ = false;
    bool flagC = false;
    bool flagV = false;
    uint64_t instructionsExecuted = 0;
};

struct EmuExecutionResult {
    bool ok = false;
    int exitCode = 0;
    uint32_t pid = 1001;
    uint64_t entryPoint = 0;
    uint64_t instructionsExecuted = 0;
    size_t mappedBytes = 0;
    Arm64CpuState finalCpu{};
    std::string stdoutLog;
    std::vector<std::string> traceLog;
};

class MachOUserSandbox {
public:
    bool mapMachO(const uint8_t* buffer, size_t size, const macho::ParsedMachO& parsed);
    uint64_t dispatchSyscall(uint32_t rawSyscallNum, uint64_t arg0, uint64_t arg1, uint64_t arg2);
    bool executeArm64(uint64_t entryVaddr, size_t maxSteps = 1024);
    EmuExecutionResult runBuiltInDemo();
    EmuExecutionResult runCustomCode(const std::vector<uint32_t>& machineCode, const std::string& dataString = "");
    EmuExecutionResult inspectAndStageFile(const std::string& path);

private:
    std::vector<MappedRegion> regions_;
    Arm64CpuState cpu_{};
    std::string stdoutBuf_;
    std::vector<std::string> trace_;
    bool exited_ = false;
    int exitCode_ = 0;
    uint32_t pid_ = 1001;

    void initGuestStack();
    void updateSubFlags(uint64_t lhs, uint64_t rhs);
    bool evalCond(uint32_t cond) const;
    bool readGuestMemory(uint64_t vaddr, void* dst, size_t len) const;
    bool writeGuestMemory(uint64_t vaddr, const void* src, size_t len);
};

} // namespace bosx::kernel::emu
