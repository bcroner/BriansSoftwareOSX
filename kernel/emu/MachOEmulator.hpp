// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include "MachOLoader.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bosx::kernel::emu {

constexpr uint32_t DARWIN_SYSCALL_CLASS_UNIX = 0x2000000u;
constexpr uint32_t DARWIN_SYS_exit    = 1u;
constexpr uint32_t DARWIN_SYS_read    = 3u;
constexpr uint32_t DARWIN_SYS_write   = 4u;
constexpr uint32_t DARWIN_SYS_getpid  = 20u;
constexpr uint32_t DARWIN_SYS_getuid  = 24u;
constexpr uint32_t DARWIN_SYS_geteuid = 25u;
constexpr uint32_t DARWIN_SYS_getppid = 39u;
constexpr uint32_t DARWIN_SYS_getegid = 43u;
constexpr uint32_t DARWIN_SYS_getgid  = 47u;
constexpr uint32_t DARWIN_SYS_munmap  = 73u;
constexpr uint32_t DARWIN_SYS_mmap    = 197u;

constexpr uint32_t DARWIN_EBADF  = 9u;
constexpr uint32_t DARWIN_ENOMEM = 12u;
constexpr uint32_t DARWIN_EFAULT = 14u;
constexpr uint32_t DARWIN_EINVAL = 22u;
constexpr uint32_t DARWIN_ENOSYS = 78u;

constexpr uint32_t VM_PROT_READ    = 1u;
constexpr uint32_t VM_PROT_WRITE   = 2u;
constexpr uint32_t VM_PROT_EXECUTE = 4u;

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

enum class StopReason {
    NotRun,
    Exited,       // SYS_exit
    Returned,     // the entry function returned; X0 is the exit status
    StepLimit,
    Fault,        // memory or alignment fault, or BRK
    Unsupported,  // instruction outside the implemented A64 subset
    LoadError
};

const char* stopReasonName(StopReason r);

struct EmuExecutionResult {
    bool ok = false;              // true only for Exited / Returned (or a successful stage)
    int exitCode = 0;
    uint32_t pid = 1001;
    uint64_t entryPoint = 0;
    uint64_t instructionsExecuted = 0;
    size_t mappedBytes = 0;
    Arm64CpuState finalCpu{};
    std::string stdoutLog;
    std::vector<std::string> traceLog;
    StopReason stopReason = StopReason::NotRun;
    std::string stopDetail;
};

class MachOUserSandbox {
public:
    static constexpr size_t kDefaultMaxSteps = 1024;
    static constexpr size_t kFileMaxSteps = 20'000'000;
    static constexpr size_t kMaxTraceLines = 4096;
    static constexpr size_t kMaxMappedBytes = 256u * 1024u * 1024u;
    static constexpr size_t kMaxStdoutBytes = 1024u * 1024u;

    // `buffer` is a thin slice: pass file + parsed.sliceOffset for universal binaries.
    bool mapMachO(const uint8_t* buffer, size_t size, const macho::ParsedMachO& parsed);

    // Darwin convention: on failure the carry flag is set and the positive errno is returned.
    uint64_t dispatchSyscall(uint32_t rawSyscallNum, const std::array<uint64_t, 6>& args);

    // Returns true when the guest exited or returned; see stopReason() otherwise.
    bool executeArm64(uint64_t entryVaddr, size_t maxSteps = kDefaultMaxSteps);

    EmuExecutionResult runBuiltInDemo();
    EmuExecutionResult runCustomCode(const std::vector<uint32_t>& machineCode, const std::string& dataString = "");
    EmuExecutionResult inspectAndStageFile(const std::string& path);
    EmuExecutionResult runMachOFile(const std::string& path, size_t maxSteps = kFileMaxSteps);

    void setStdin(std::string data) { stdin_ = std::move(data); stdinPos_ = 0; }
    StopReason stopReason() const noexcept { return stopReason_; }

private:
    std::vector<MappedRegion> regions_;
    Arm64CpuState cpu_{};
    std::string stdoutBuf_;
    std::string stdin_;
    size_t stdinPos_ = 0;
    std::vector<std::string> trace_;
    bool exited_ = false;
    int exitCode_ = 0;
    uint32_t pid_ = 1001;
    uint64_t nextMmap_ = 0;
    StopReason stopReason_ = StopReason::NotRun;
    std::string stopDetail_;

    enum class Step { Continue, Stop };

    void resetState();
    size_t mappedBytes() const;
    void initGuestStack(const std::string& arg0);
    bool loadFile(const std::string& path, macho::ParsedMachO& parsed);
    EmuExecutionResult finish(uint64_t entry) const;

    Step step();
    Step execLoadStore(uint32_t insn, uint64_t pc);
    Step execDataImmediate(uint32_t insn, uint64_t pc);
    Step execDataRegister(uint32_t insn, uint64_t pc);
    Step execBranchSystem(uint32_t insn, uint64_t pc);
    Step stop(StopReason why, uint64_t pc, const std::string& detail);
    Step unsupported(uint32_t insn, uint64_t pc);
    Step dataFault(uint64_t pc, uint64_t addr, bool write);

    uint64_t reg(uint32_t r) const { return r < 31 ? cpu_.x[r] : 0; }
    uint64_t regSp(uint32_t r) const { return r < 31 ? cpu_.x[r] : cpu_.sp; }
    void setReg(uint32_t r, uint64_t v, bool sf);
    void setRegSp(uint32_t r, uint64_t v, bool sf);
    uint64_t addWithCarry(uint64_t a, uint64_t b, bool carry, bool sf, bool setFlags);
    void setLogicFlags(uint64_t v, bool sf);
    bool evalCond(uint32_t cond) const;

    void addTrace(std::string line);
    void traceInsn(uint64_t pc, const char* fmt, ...);
    bool tracing() const { return trace_.size() < kMaxTraceLines; }

    const MappedRegion* findRegion(uint64_t vaddr, size_t len, uint32_t prot) const;
    bool readGuestMemory(uint64_t vaddr, void* dst, size_t len, uint32_t prot = VM_PROT_READ) const;
    bool writeGuestMemory(uint64_t vaddr, const void* src, size_t len);
};

} // namespace bosx::kernel::emu
