// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOEmulator.hpp"
#include "Arm64Assembler.hpp"
#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace bosx::kernel::emu {

namespace {
constexpr uint64_t STACK_BASE = 0x16fd00000ULL;
constexpr uint64_t STACK_SIZE = 0x100000ULL;
constexpr uint64_t STACK_ARGS = 0x16fdf0000ULL;  // argc/argv live here; SP starts here
constexpr uint64_t MMAP_BASE  = 0x300000000ULL;
constexpr uint64_t PAGE_SIZE_16K = 0x4000ULL;

int64_t signExtend(uint64_t v, unsigned bits) {
    const uint64_t sign = 1ULL << (bits - 1);
    v &= (bits == 64) ? ~0ULL : ((1ULL << bits) - 1);
    return static_cast<int64_t>((v ^ sign) - sign);
}

uint64_t truncate(uint64_t v, bool sf) { return sf ? v : (v & 0xFFFFFFFFULL); }

uint64_t shiftValue(uint64_t v, uint32_t type, uint32_t amount, bool sf) {
    const uint32_t width = sf ? 64 : 32;
    v = truncate(v, sf);
    amount %= width;
    if (amount == 0) return v;
    switch (type) {
        case 0: return truncate(v << amount, sf);
        case 1: return v >> amount;
        case 2: return truncate(static_cast<uint64_t>(signExtend(v, width) >> amount), sf);
        default: return truncate((v >> amount) | (v << (width - amount)), sf);
    }
}

uint64_t extendValue(uint64_t v, uint32_t option, uint32_t shift) {
    switch (option) {
        case 0: v &= 0xFFu; break;
        case 1: v &= 0xFFFFu; break;
        case 2: v &= 0xFFFFFFFFu; break;
        case 4: v = static_cast<uint64_t>(signExtend(v, 8)); break;
        case 5: v = static_cast<uint64_t>(signExtend(v, 16)); break;
        case 6: v = static_cast<uint64_t>(signExtend(v, 32)); break;
        default: break;  // UXTX / SXTX
    }
    return v << shift;
}

// A64 "bitmask immediate" (N:immr:imms). Returns false for reserved encodings.
bool decodeBitmask(uint32_t n, uint32_t immr, uint32_t imms, bool sf, uint64_t& out) {
    const uint32_t combined = (n << 6) | (~imms & 0x3Fu);
    if (combined < 2) return false;
    const uint32_t len = 31u - static_cast<uint32_t>(std::countl_zero(combined));
    if (!sf && len == 6) return false;
    const uint32_t esize = 1u << len;
    const uint32_t levels = esize - 1;
    const uint32_t s = imms & levels;
    const uint32_t r = immr & levels;
    if (s == levels) return false;
    uint64_t elem = (1ULL << (s + 1)) - 1;
    const uint64_t mask = esize == 64 ? ~0ULL : ((1ULL << esize) - 1);
    if (r != 0) elem = ((elem >> r) | (elem << (esize - r))) & mask;
    uint64_t result = 0;
    for (uint32_t i = 0; i < 64; i += esize) result |= elem << i;
    out = truncate(result, sf);
    return true;
}

uint64_t mulHighUnsigned(uint64_t a, uint64_t b) {
    const uint64_t al = a & 0xFFFFFFFFu, ah = a >> 32, bl = b & 0xFFFFFFFFu, bh = b >> 32;
    const uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    const uint64_t mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl & 0xFFFFFFFFu);
    return hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
}

std::string hexStr(uint64_t v) {
    char b[32];
    std::snprintf(b, sizeof(b), "0x%llx", static_cast<unsigned long long>(v));
    return b;
}

std::string rn(uint32_t r, bool sf) {
    if (r == 31) return sf ? "XZR" : "WZR";
    return (sf ? "X" : "W") + std::to_string(r);
}
std::string rnSp(uint32_t r, bool sf) { return r == 31 ? (sf ? "SP" : "WSP") : rn(r, sf); }

const char* const COND_NAMES[16] = {"EQ", "NE", "HS", "LO", "MI", "PL", "VS", "VC",
                                    "HI", "LS", "GE", "LT", "GT", "LE", "AL", "NV"};

unsigned long long ull(uint64_t v) { return static_cast<unsigned long long>(v); }
} // namespace

const char* stopReasonName(StopReason r) {
    switch (r) {
        case StopReason::NotRun:      return "not run";
        case StopReason::Exited:      return "exited";
        case StopReason::Returned:    return "returned";
        case StopReason::StepLimit:   return "step limit reached";
        case StopReason::Fault:       return "fault";
        case StopReason::Unsupported: return "unsupported instruction";
        case StopReason::LoadError:   return "load error";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// Tracing
// ---------------------------------------------------------------------------

void MachOUserSandbox::addTrace(std::string line) {
    if (trace_.size() < kMaxTraceLines) trace_.push_back(std::move(line));
    else if (trace_.size() == kMaxTraceLines) trace_.push_back("... trace truncated; execution continues");
}

void MachOUserSandbox::traceInsn(uint64_t pc, const char* fmt, ...) {
    char body[192];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    addTrace("arm64 [" + hexStr(pc) + "]: " + body);
}

#define BOSX_TRACE(...) do { if (tracing()) traceInsn(__VA_ARGS__); \
                             else if (trace_.size() == kMaxTraceLines) addTrace({}); } while (0)

// ---------------------------------------------------------------------------
// Guest memory
// ---------------------------------------------------------------------------

void MachOUserSandbox::resetState() {
    regions_.clear();
    cpu_ = Arm64CpuState{};
    stdoutBuf_.clear();
    stdinPos_ = 0;
    trace_.clear();
    exited_ = false;
    exitCode_ = 0;
    nextMmap_ = MMAP_BASE;
    stopReason_ = StopReason::NotRun;
    stopDetail_.clear();
}

size_t MachOUserSandbox::mappedBytes() const {
    size_t total = 0;
    for (const auto& r : regions_) total += r.memory.size();
    return total;
}

const MappedRegion* MachOUserSandbox::findRegion(uint64_t vaddr, size_t len, uint32_t prot) const {
    for (const auto& reg : regions_) {
        if (vaddr < reg.vmaddr) continue;
        const uint64_t delta = vaddr - reg.vmaddr;
        if (delta > reg.memory.size() || len > reg.memory.size() - delta) continue;
        return (reg.prot & prot) == prot ? &reg : nullptr;
    }
    return nullptr;
}

bool MachOUserSandbox::readGuestMemory(uint64_t vaddr, void* dst, size_t len, uint32_t prot) const {
    if (len == 0) return true;
    const MappedRegion* reg = findRegion(vaddr, len, prot);
    if (!reg) return false;
    std::memcpy(dst, reg->memory.data() + (vaddr - reg->vmaddr), len);
    return true;
}

bool MachOUserSandbox::writeGuestMemory(uint64_t vaddr, const void* src, size_t len) {
    if (len == 0) return true;
    const MappedRegion* reg = findRegion(vaddr, len, VM_PROT_WRITE);
    if (!reg) return false;
    std::memcpy(const_cast<uint8_t*>(reg->memory.data()) + (vaddr - reg->vmaddr), src, len);
    return true;
}

void MachOUserSandbox::initGuestStack(const std::string& arg0) {
    MappedRegion stackReg{};
    stackReg.segname = "__STACK";
    stackReg.vmaddr = STACK_BASE;
    stackReg.vmsize = STACK_SIZE;
    stackReg.prot = VM_PROT_READ | VM_PROT_WRITE;
    stackReg.memory.resize(STACK_SIZE, 0);
    regions_.push_back(std::move(stackReg));

    // Darwin process entry layout: argc, argv[0], NULL, envp NULL, apple NULL, strings.
    cpu_.sp = STACK_ARGS;
    const uint64_t strAddr = STACK_ARGS + 0x40;
    const std::string name = arg0.substr(0, 1023);
    const uint64_t argc = 1;
    writeGuestMemory(STACK_ARGS, &argc, 8);
    writeGuestMemory(STACK_ARGS + 8, &strAddr, 8);
    writeGuestMemory(strAddr, name.c_str(), name.size() + 1);
}

bool MachOUserSandbox::mapMachO(const uint8_t* buffer, size_t size, const macho::ParsedMachO& parsed) {
    resetState();
    auto fail = [&](const std::string& why) {
        regions_.clear();
        stopReason_ = StopReason::LoadError;
        stopDetail_ = why;
        addTrace("load error: " + why);
        return false;
    };

    if (!buffer || !parsed.valid || size < sizeof(macho::MachHeader64)) return fail("not a 64-bit Mach-O image");
    macho::MachHeader64 hdr{};
    std::memcpy(&hdr, buffer, sizeof(hdr));
    if (hdr.magic != macho::MH_MAGIC_64) return fail("bad Mach-O magic");

    uint64_t total = 0;
    size_t offset = sizeof(macho::MachHeader64);
    for (uint32_t i = 0; i < hdr.ncmds; ++i) {
        if (offset + sizeof(macho::LoadCommand) > size) break;
        macho::LoadCommand lc{};
        std::memcpy(&lc, buffer + offset, sizeof(lc));
        if (lc.cmdsize < sizeof(macho::LoadCommand) || lc.cmdsize > size - offset) break;

        if (lc.cmd == macho::LC_SEGMENT_64 && lc.cmdsize >= sizeof(macho::SegmentCommand64)) {
            macho::SegmentCommand64 seg{};
            std::memcpy(&seg, buffer + offset, sizeof(seg));
            char nameBuf[17] = {0};
            std::memcpy(nameBuf, seg.segname, 16);

            MappedRegion reg{};
            reg.segname = nameBuf;
            reg.vmaddr = seg.vmaddr;
            reg.vmsize = seg.vmsize;
            reg.prot = seg.initprot;

            // __PAGEZERO and other no-access segments reserve addresses but hold no memory,
            // so a guest NULL dereference faults.
            if (seg.initprot != 0 && seg.vmsize != 0) {
                if (seg.vmaddr + seg.vmsize < seg.vmaddr) return fail(reg.segname + " wraps the address space");
                if (seg.vmsize > kMaxMappedBytes - total) return fail("segments exceed the sandbox memory limit");
                if (seg.fileoff > size || seg.filesize > size - seg.fileoff) return fail(reg.segname + " runs past end of file");
                if (seg.filesize > seg.vmsize) return fail(reg.segname + " filesize exceeds vmsize");
                total += seg.vmsize;
                reg.memory.resize(static_cast<size_t>(seg.vmsize), 0);
                std::memcpy(reg.memory.data(), buffer + seg.fileoff, static_cast<size_t>(seg.filesize));
            }
            char tbuf[192];
            std::snprintf(tbuf, sizeof(tbuf), "mmap %-12s -> 0x%llx (size=0x%llx, prot=%u)",
                reg.segname.c_str(), ull(reg.vmaddr), ull(reg.vmsize), reg.prot);
            addTrace(tbuf);
            regions_.push_back(std::move(reg));
        }
        offset += lc.cmdsize;
    }

    if (regions_.empty()) return fail("no segments to map");
    initGuestStack("guest");
    return true;
}

// ---------------------------------------------------------------------------
// Darwin/BSD system calls
// ---------------------------------------------------------------------------

uint64_t MachOUserSandbox::dispatchSyscall(uint32_t rawSyscallNum, const std::array<uint64_t, 6>& a) {
    const uint32_t num = rawSyscallNum & 0x00FFFFFFu;
    char tbuf[192];
    auto succeed = [&](uint64_t v) { cpu_.flagC = false; return v; };
    auto fail = [&](const char* name, uint32_t err, const char* errName) {
        cpu_.flagC = true;
        addTrace(std::string("syscall ") + name + " -> " + errName);
        return static_cast<uint64_t>(err);
    };
    auto identity = [&](const char* name, uint64_t v) {
        std::snprintf(tbuf, sizeof(tbuf), "syscall %s() -> %llu", name, ull(v));
        addTrace(tbuf);
        return succeed(v);
    };

    switch (num) {
        case DARWIN_SYS_exit:
            exited_ = true;
            exitCode_ = static_cast<int>(a[0] & 0xFFu);  // wait4() only ever reports 8 bits
            std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_exit(status=%d)", exitCode_);
            addTrace(tbuf);
            return succeed(0);

        case DARWIN_SYS_read: {
            if (static_cast<int32_t>(a[0]) != 0) return fail("SYS_read", DARWIN_EBADF, "EBADF");
            const size_t n = static_cast<size_t>(std::min<uint64_t>(a[2], stdin_.size() - stdinPos_));
            if (!writeGuestMemory(a[1], stdin_.data() + stdinPos_, n)) return fail("SYS_read", DARWIN_EFAULT, "EFAULT");
            stdinPos_ += n;
            std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_read(fd=0, len=%llu) -> %zu", ull(a[2]), n);
            addTrace(tbuf);
            return succeed(n);
        }

        case DARWIN_SYS_write: {
            const int fd = static_cast<int32_t>(a[0]);
            if (fd != 1 && fd != 2) return fail("SYS_write", DARWIN_EBADF, "EBADF");
            const size_t count = static_cast<size_t>(std::min<uint64_t>(a[2], 65536));
            std::string tmp(count, '\0');
            if (!readGuestMemory(a[1], tmp.data(), count)) return fail("SYS_write", DARWIN_EFAULT, "EFAULT");
            if (stdoutBuf_.size() < kMaxStdoutBytes) stdoutBuf_.append(tmp, 0, kMaxStdoutBytes - stdoutBuf_.size());
            std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_write(fd=%d, addr=0x%llx, len=%zu) -> %zu",
                fd, ull(a[1]), count, count);
            addTrace(tbuf);
            return succeed(count);
        }

        case DARWIN_SYS_getpid:  return identity("SYS_getpid", pid_);
        case DARWIN_SYS_getppid: return identity("SYS_getppid", 1);
        case DARWIN_SYS_getuid:  return identity("SYS_getuid", 501);
        case DARWIN_SYS_geteuid: return identity("SYS_geteuid", 501);
        case DARWIN_SYS_getgid:  return identity("SYS_getgid", 20);
        case DARWIN_SYS_getegid: return identity("SYS_getegid", 20);

        case DARWIN_SYS_mmap: {
            constexpr uint64_t MAP_FIXED = 0x10, MAP_ANON = 0x1000;
            if (!(a[3] & MAP_ANON) || (a[3] & MAP_FIXED)) return fail("SYS_mmap", DARWIN_EINVAL, "EINVAL (anonymous, non-fixed only)");
            if (a[1] == 0) return fail("SYS_mmap", DARWIN_EINVAL, "EINVAL");
            if (a[1] > kMaxMappedBytes) return fail("SYS_mmap", DARWIN_ENOMEM, "ENOMEM");
            const uint64_t len = (a[1] + PAGE_SIZE_16K - 1) & ~(PAGE_SIZE_16K - 1);
            if (len > kMaxMappedBytes - std::min(mappedBytes(), kMaxMappedBytes) || regions_.size() >= 4096)
                return fail("SYS_mmap", DARWIN_ENOMEM, "ENOMEM");
            MappedRegion reg{};
            reg.segname = "mmap";
            reg.vmaddr = nextMmap_;
            reg.vmsize = len;
            reg.prot = static_cast<uint32_t>(a[2]) & 7u;
            reg.memory.resize(static_cast<size_t>(len), 0);
            nextMmap_ += len + PAGE_SIZE_16K;
            std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_mmap(len=0x%llx, prot=%u) -> 0x%llx", ull(len), reg.prot, ull(reg.vmaddr));
            addTrace(tbuf);
            const uint64_t addr = reg.vmaddr;
            regions_.push_back(std::move(reg));
            return succeed(addr);
        }

        case DARWIN_SYS_munmap: {
            auto it = std::find_if(regions_.begin(), regions_.end(),
                [&](const MappedRegion& r) { return r.segname == "mmap" && r.vmaddr == a[0]; });
            if (it == regions_.end() || a[1] > it->vmsize || a[1] + PAGE_SIZE_16K <= it->vmsize)
                return fail("SYS_munmap", DARWIN_EINVAL, "EINVAL (whole mappings only)");
            regions_.erase(it);
            addTrace("syscall SYS_munmap(" + hexStr(a[0]) + ") -> 0");
            return succeed(0);
        }

        default:
            std::snprintf(tbuf, sizeof(tbuf), "UNIMPLEMENTED(%u)", num);
            return fail(tbuf, DARWIN_ENOSYS, "ENOSYS");
    }
}

// ---------------------------------------------------------------------------
// CPU helpers
// ---------------------------------------------------------------------------

void MachOUserSandbox::setReg(uint32_t r, uint64_t v, bool sf) { if (r < 31) cpu_.x[r] = truncate(v, sf); }

void MachOUserSandbox::setRegSp(uint32_t r, uint64_t v, bool sf) {
    if (r < 31) cpu_.x[r] = truncate(v, sf);
    else cpu_.sp = truncate(v, sf);
}

uint64_t MachOUserSandbox::addWithCarry(uint64_t a, uint64_t b, bool carry, bool sf, bool setFlags) {
    a = truncate(a, sf);
    b = truncate(b, sf);
    const uint64_t res = truncate(a + b + (carry ? 1 : 0), sf);
    if (setFlags) {
        const unsigned top = sf ? 63 : 31;
        cpu_.flagN = ((res >> top) & 1u) != 0;
        cpu_.flagZ = res == 0;
        cpu_.flagC = res < a || (carry && res == a);
        cpu_.flagV = ((~(a ^ b) & (a ^ res)) >> top) & 1u;
    }
    return res;
}

void MachOUserSandbox::setLogicFlags(uint64_t v, bool sf) {
    cpu_.flagN = ((v >> (sf ? 63 : 31)) & 1u) != 0;
    cpu_.flagZ = truncate(v, sf) == 0;
    cpu_.flagC = false;
    cpu_.flagV = false;
}

bool MachOUserSandbox::evalCond(uint32_t cond) const {
    bool r = true;
    switch ((cond >> 1) & 7u) {
        case 0: r = cpu_.flagZ; break;                                  // EQ / NE
        case 1: r = cpu_.flagC; break;                                  // HS / LO
        case 2: r = cpu_.flagN; break;                                  // MI / PL
        case 3: r = cpu_.flagV; break;                                  // VS / VC
        case 4: r = cpu_.flagC && !cpu_.flagZ; break;                   // HI / LS
        case 5: r = cpu_.flagN == cpu_.flagV; break;                    // GE / LT
        case 6: r = !cpu_.flagZ && cpu_.flagN == cpu_.flagV; break;     // GT / LE
        default: return true;                                           // AL / NV
    }
    return (cond & 1u) ? !r : r;
}

MachOUserSandbox::Step MachOUserSandbox::stop(StopReason why, uint64_t pc, const std::string& detail) {
    stopReason_ = why;
    stopDetail_ = detail;
    cpu_.pc = pc;
    // The reason the guest stopped is always recorded, even when the trace is full.
    trace_.push_back("arm64 [" + hexStr(pc) + "]: " + detail);
    return Step::Stop;
}

MachOUserSandbox::Step MachOUserSandbox::unsupported(uint32_t insn, uint64_t pc) {
    char b[64];
    std::snprintf(b, sizeof(b), "UNSUPPORTED OP 0x%08x (stopping)", insn);
    return stop(StopReason::Unsupported, pc, b);
}

MachOUserSandbox::Step MachOUserSandbox::dataFault(uint64_t pc, uint64_t addr, bool write) {
    return stop(StopReason::Fault, pc, std::string("EXC_BAD_ACCESS ") + (write ? "writing " : "reading ") + hexStr(addr));
}

// ---------------------------------------------------------------------------
// Execution
// ---------------------------------------------------------------------------

bool MachOUserSandbox::executeArm64(uint64_t entryVaddr, size_t maxSteps) {
    cpu_.pc = entryVaddr;
    exited_ = false;
    stopReason_ = StopReason::NotRun;
    for (size_t i = 0; i < maxSteps; ++i) {
        if (step() == Step::Stop) return stopReason_ == StopReason::Exited || stopReason_ == StopReason::Returned;
    }
    stop(StopReason::StepLimit, cpu_.pc, "stopped after " + std::to_string(maxSteps) + " instructions");
    return false;
}

MachOUserSandbox::Step MachOUserSandbox::step() {
    const uint64_t pc = cpu_.pc;
    uint32_t insn = 0;
    if (pc & 3u) return stop(StopReason::Fault, pc, "misaligned PC");
    if (!readGuestMemory(pc, &insn, sizeof(insn), VM_PROT_EXECUTE))
        return stop(StopReason::Fault, pc, "EXC_BAD_ACCESS fetching from non-executable or unmapped memory");

    cpu_.pc = pc + 4;
    cpu_.instructionsExecuted++;

    switch ((insn >> 25) & 0xFu) {
        case 0x8: case 0x9:                     return execDataImmediate(insn, pc);
        case 0xA: case 0xB:                     return execBranchSystem(insn, pc);
        case 0x4: case 0x6: case 0xC: case 0xE: return execLoadStore(insn, pc);
        case 0x5: case 0xD:                     return execDataRegister(insn, pc);
        default:                                return unsupported(insn, pc);  // SIMD/FP, SVE, reserved
    }
}

MachOUserSandbox::Step MachOUserSandbox::execDataImmediate(uint32_t insn, uint64_t pc) {
    const bool sf = (insn >> 31) & 1u;
    const uint32_t rd = insn & 0x1Fu;
    const uint32_t n = (insn >> 5) & 0x1Fu;

    switch ((insn >> 23) & 7u) {
        case 0: case 1: {  // ADR, ADRP
            const bool page = sf;
            const uint64_t imm = (((insn >> 5) & 0x7FFFFu) << 2) | ((insn >> 29) & 3u);
            const uint64_t off = static_cast<uint64_t>(signExtend(imm, 21));
            const uint64_t target = page ? (pc & ~0xFFFULL) + (off << 12) : pc + off;
            setReg(rd, target, true);
            BOSX_TRACE(pc, "%s X%u, 0x%llx", page ? "ADRP" : "ADR", rd, ull(target));
            return Step::Continue;
        }
        case 2: {  // ADD/SUB immediate
            const bool sub = (insn >> 30) & 1u, flags = (insn >> 29) & 1u;
            uint64_t imm = (insn >> 10) & 0xFFFu;
            if ((insn >> 22) & 1u) imm <<= 12;
            const uint64_t lhs = regSp(n);
            const uint64_t res = addWithCarry(lhs, sub ? ~imm : imm, sub, sf, flags);
            if (flags) setReg(rd, res, sf); else setRegSp(rd, res, sf);
            if (flags && rd == 31) {
                BOSX_TRACE(pc, "%s %s (0x%llx), #0x%llx [N=%d Z=%d C=%d V=%d]", sub ? "CMP" : "CMN", rnSp(n, sf).c_str(),
                    ull(truncate(lhs, sf)), ull(imm), cpu_.flagN, cpu_.flagZ, cpu_.flagC, cpu_.flagV);
            } else {
                BOSX_TRACE(pc, "%s%s %s, %s, #0x%llx (-> 0x%llx)", sub ? "SUB" : "ADD", flags ? "S" : "",
                    (flags ? rn(rd, sf) : rnSp(rd, sf)).c_str(), rnSp(n, sf).c_str(), ull(imm), ull(res));
            }
            return Step::Continue;
        }
        case 4: {  // Logical immediate
            uint64_t imm = 0;
            const uint32_t opc = (insn >> 29) & 3u;
            if (!decodeBitmask((insn >> 22) & 1u, (insn >> 16) & 0x3Fu, (insn >> 10) & 0x3Fu, sf, imm)) return unsupported(insn, pc);
            const uint64_t a = truncate(reg(n), sf);
            const uint64_t res = opc == 1 ? (a | imm) : opc == 2 ? (a ^ imm) : (a & imm);
            if (opc == 3) { setLogicFlags(res, sf); setReg(rd, res, sf); }
            else setRegSp(rd, res, sf);
            static const char* const names[] = {"AND", "ORR", "EOR", "ANDS"};
            BOSX_TRACE(pc, "%s %s, %s, #0x%llx (-> 0x%llx)", names[opc], (opc == 3 ? rn(rd, sf) : rnSp(rd, sf)).c_str(),
                rn(n, sf).c_str(), ull(imm), ull(res));
            return Step::Continue;
        }
        case 5: {  // MOVN, MOVZ, MOVK
            const uint32_t opc = (insn >> 29) & 3u, hw = (insn >> 21) & 3u;
            if (opc == 1 || (!sf && hw > 1)) return unsupported(insn, pc);
            const uint64_t imm = static_cast<uint64_t>((insn >> 5) & 0xFFFFu) << (hw * 16);
            uint64_t res = imm;
            if (opc == 0) res = ~imm;
            if (opc == 3) res = (reg(rd) & ~(0xFFFFULL << (hw * 16))) | imm;
            setReg(rd, res, sf);
            BOSX_TRACE(pc, "%s %s, #0x%llx (-> 0x%llx)", opc == 0 ? "MOVN" : opc == 2 ? "MOVZ" : "MOVK",
                rn(rd, sf).c_str(), ull(imm), ull(truncate(res, sf)));
            return Step::Continue;
        }
        case 6: {  // SBFM, BFM, UBFM
            const uint32_t opc = (insn >> 29) & 3u, r = (insn >> 16) & 0x3Fu, s = (insn >> 10) & 0x3Fu;
            const uint32_t width = sf ? 64 : 32;
            if (opc == 3 || ((insn >> 22) & 1u) != (sf ? 1u : 0u) || r >= width || s >= width) return unsupported(insn, pc);
            const uint64_t src = truncate(reg(n), sf);
            uint32_t len, pos;       // field length, destination position
            uint64_t field;
            if (s >= r) { len = s - r + 1; pos = 0; field = src >> r; }
            else        { len = s + 1; pos = width - r; field = src; }
            const uint64_t ones = len == 64 ? ~0ULL : ((1ULL << len) - 1);
            field &= ones;
            uint64_t res;
            if (opc == 1) res = (reg(rd) & ~(ones << pos)) | (field << pos);
            else if (opc == 0) res = static_cast<uint64_t>(signExtend(field, len)) << pos;
            else res = field << pos;
            setReg(rd, res, sf);
            BOSX_TRACE(pc, "%s %s, %s, #%u, #%u (-> 0x%llx)", opc == 0 ? "SBFM" : opc == 1 ? "BFM" : "UBFM",
                rn(rd, sf).c_str(), rn(n, sf).c_str(), r, s, ull(truncate(res, sf)));
            return Step::Continue;
        }
        case 7: {  // EXTR
            const uint32_t m = (insn >> 16) & 0x1Fu, lsb = (insn >> 10) & 0x3Fu;
            if (((insn >> 29) & 3u) != 0 || ((insn >> 21) & 1u) || ((insn >> 22) & 1u) != (sf ? 1u : 0u) || (!sf && lsb > 31))
                return unsupported(insn, pc);
            const uint64_t lo = truncate(reg(m), sf), hi = truncate(reg(n), sf);
            const uint64_t res = lsb == 0 ? lo : (lo >> lsb) | (hi << ((sf ? 64 : 32) - lsb));
            setReg(rd, res, sf);
            BOSX_TRACE(pc, "EXTR %s, %s, %s, #%u (-> 0x%llx)", rn(rd, sf).c_str(), rn(n, sf).c_str(), rn(m, sf).c_str(),
                lsb, ull(truncate(res, sf)));
            return Step::Continue;
        }
        default: return unsupported(insn, pc);
    }
}

MachOUserSandbox::Step MachOUserSandbox::execBranchSystem(uint32_t insn, uint64_t pc) {
    if ((insn & 0x7C000000u) == 0x14000000u) {  // B, BL
        const bool link = insn >> 31;
        cpu_.pc = pc + static_cast<uint64_t>(signExtend(insn & 0x03FFFFFFu, 26) * 4);
        if (link) cpu_.x[30] = pc + 4;
        BOSX_TRACE(pc, "%s 0x%llx", link ? "BL" : "B", ull(cpu_.pc));
        return Step::Continue;
    }
    if ((insn & 0xFF000010u) == 0x54000000u) {  // B.cond
        const uint32_t cond = insn & 0xFu;
        const bool taken = evalCond(cond);
        if (taken) cpu_.pc = pc + static_cast<uint64_t>(signExtend((insn >> 5) & 0x7FFFFu, 19) * 4);
        BOSX_TRACE(pc, "B.%s %s -> 0x%llx", COND_NAMES[cond], taken ? "TAKEN" : "NOT-TAKEN", ull(cpu_.pc));
        return Step::Continue;
    }
    if ((insn & 0x7E000000u) == 0x34000000u) {  // CBZ, CBNZ
        const bool sf = insn >> 31, nonZero = (insn >> 24) & 1u;
        const uint32_t rt = insn & 0x1Fu;
        const uint64_t v = truncate(reg(rt), sf);
        const bool taken = (v != 0) == nonZero;
        if (taken) cpu_.pc = pc + static_cast<uint64_t>(signExtend((insn >> 5) & 0x7FFFFu, 19) * 4);
        BOSX_TRACE(pc, "%s %s (0x%llx) %s -> 0x%llx", nonZero ? "CBNZ" : "CBZ", rn(rt, sf).c_str(), ull(v),
            taken ? "TAKEN" : "NOT-TAKEN", ull(cpu_.pc));
        return Step::Continue;
    }
    if ((insn & 0x7E000000u) == 0x36000000u) {  // TBZ, TBNZ
        const bool nonZero = (insn >> 24) & 1u;
        const uint32_t rt = insn & 0x1Fu, bit = ((insn >> 31) << 5) | ((insn >> 19) & 0x1Fu);
        const bool taken = (((reg(rt) >> bit) & 1u) != 0) == nonZero;
        if (taken) cpu_.pc = pc + static_cast<uint64_t>(signExtend((insn >> 5) & 0x3FFFu, 14) * 4);
        BOSX_TRACE(pc, "%s X%u, #%u %s -> 0x%llx", nonZero ? "TBNZ" : "TBZ", rt, bit, taken ? "TAKEN" : "NOT-TAKEN", ull(cpu_.pc));
        return Step::Continue;
    }
    if ((insn & 0xFF9FFC1Fu) == 0xD61F0000u && ((insn >> 21) & 3u) != 3u) {  // BR, BLR, RET
        const uint32_t kind = (insn >> 21) & 3u, n = (insn >> 5) & 0x1Fu;
        const uint64_t target = reg(n);
        BOSX_TRACE(pc, "%s X%u (0x%llx)", kind == 0 ? "BR" : kind == 1 ? "BLR" : "RET", n, ull(target));
        if (kind == 1) cpu_.x[30] = pc + 4;
        if (kind == 2 && target == 0) {  // LR starts at 0: the entry function returned
            stopReason_ = StopReason::Returned;
            exitCode_ = static_cast<int>(cpu_.x[0] & 0xFFu);
            cpu_.pc = 0;
            return Step::Stop;
        }
        cpu_.pc = target;
        return Step::Continue;
    }
    if ((insn & 0xFFE0001Fu) == 0xD4000001u) {  // SVC
        const uint64_t num = cpu_.x[16];
        BOSX_TRACE(pc, "SVC #0x%x (X16=%lld)", (insn >> 5) & 0xFFFFu, static_cast<long long>(num));
        const uint64_t ret = dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | (static_cast<uint32_t>(num) & 0x00FFFFFFu),
            {cpu_.x[0], cpu_.x[1], cpu_.x[2], cpu_.x[3], cpu_.x[4], cpu_.x[5]});
        if (exited_) {
            stopReason_ = StopReason::Exited;
            return Step::Stop;
        }
        cpu_.x[0] = ret;
        return Step::Continue;
    }
    if ((insn & 0xFFE0001Fu) == 0xD4200000u) {  // BRK
        char b[48];
        std::snprintf(b, sizeof(b), "EXC_BREAKPOINT BRK #0x%x", (insn >> 5) & 0xFFFFu);
        return stop(StopReason::Fault, pc, b);
    }
    if ((insn & 0xFFFFF01Fu) == 0xD503201Fu) {  // NOP and the hint space (BTI, PAC on SP, YIELD...)
        BOSX_TRACE(pc, "NOP");
        return Step::Continue;
    }
    if ((insn & 0xFFFFF01Fu) == 0xD503301Fu && ((insn >> 5) & 7u) >= 4 && ((insn >> 5) & 7u) <= 6) {  // DSB, DMB, ISB
        BOSX_TRACE(pc, "barrier (no-op: single core)");
        return Step::Continue;
    }
    return unsupported(insn, pc);
}

MachOUserSandbox::Step MachOUserSandbox::execDataRegister(uint32_t insn, uint64_t pc) {
    const bool sf = (insn >> 31) & 1u;
    const uint32_t rd = insn & 0x1Fu, n = (insn >> 5) & 0x1Fu, m = (insn >> 16) & 0x1Fu;
    const uint32_t width = sf ? 64 : 32;

    if ((insn & 0x1F000000u) == 0x0A000000u) {  // Logical (shifted register)
        const uint32_t opc = (insn >> 29) & 3u, amount = (insn >> 10) & 0x3Fu;
        const bool invert = (insn >> 21) & 1u;
        if (!sf && amount > 31) return unsupported(insn, pc);
        const uint64_t a = truncate(reg(n), sf);
        uint64_t b = shiftValue(reg(m), (insn >> 22) & 3u, amount, sf);
        if (invert) b = truncate(~b, sf);
        const uint64_t res = opc == 1 ? (a | b) : opc == 2 ? (a ^ b) : (a & b);
        if (opc == 3) setLogicFlags(res, sf);
        setReg(rd, res, sf);
        static const char* const names[2][4] = {{"AND", "ORR", "EOR", "ANDS"}, {"BIC", "ORN", "EON", "BICS"}};
        BOSX_TRACE(pc, "%s %s, %s, %s (-> 0x%llx)", names[invert][opc], rn(rd, sf).c_str(), rn(n, sf).c_str(),
            rn(m, sf).c_str(), ull(res));
        return Step::Continue;
    }

    if ((insn & 0x1F000000u) == 0x0B000000u) {  // ADD/SUB (shifted or extended register)
        const bool sub = (insn >> 30) & 1u, flags = (insn >> 29) & 1u, extended = (insn >> 21) & 1u;
        uint64_t a, b;
        if (extended) {
            const uint32_t shift = (insn >> 10) & 7u;
            if (((insn >> 22) & 3u) != 0 || shift > 4) return unsupported(insn, pc);
            a = regSp(n);
            b = extendValue(reg(m), (insn >> 13) & 7u, shift);
        } else {
            const uint32_t type = (insn >> 22) & 3u, amount = (insn >> 10) & 0x3Fu;
            if (type == 3 || (!sf && amount > 31)) return unsupported(insn, pc);
            a = reg(n);
            b = shiftValue(reg(m), type, amount, sf);
        }
        const uint64_t res = addWithCarry(a, sub ? ~b : b, sub, sf, flags);
        if (extended && !flags) setRegSp(rd, res, sf); else setReg(rd, res, sf);
        const std::string nName = extended ? rnSp(n, sf) : rn(n, sf);
        if (flags && rd == 31) {
            BOSX_TRACE(pc, "%s %s, %s [N=%d Z=%d C=%d V=%d]", sub ? "CMP" : "CMN", nName.c_str(), rn(m, sf).c_str(),
                cpu_.flagN, cpu_.flagZ, cpu_.flagC, cpu_.flagV);
        } else {
            BOSX_TRACE(pc, "%s%s %s, %s, %s (-> 0x%llx)", sub ? "SUB" : "ADD", flags ? "S" : "",
                (extended && !flags ? rnSp(rd, sf) : rn(rd, sf)).c_str(), nName.c_str(), rn(m, sf).c_str(), ull(res));
        }
        return Step::Continue;
    }

    if ((insn & 0x1FE0FC00u) == 0x1A000000u) {  // ADC, SBC
        const bool sub = (insn >> 30) & 1u, flags = (insn >> 29) & 1u;
        const uint64_t res = addWithCarry(reg(n), sub ? ~reg(m) : reg(m), cpu_.flagC, sf, flags);
        setReg(rd, res, sf);
        BOSX_TRACE(pc, "%s%s %s, %s, %s (-> 0x%llx)", sub ? "SBC" : "ADC", flags ? "S" : "", rn(rd, sf).c_str(),
            rn(n, sf).c_str(), rn(m, sf).c_str(), ull(res));
        return Step::Continue;
    }

    if ((insn & 0x3FE00410u) == 0x3A400000u) {  // CCMP, CCMN
        const bool sub = (insn >> 30) & 1u, isImm = (insn >> 11) & 1u;
        const uint32_t cond = (insn >> 12) & 0xFu;
        if (evalCond(cond)) {
            const uint64_t b = isImm ? m : reg(m);
            addWithCarry(reg(n), sub ? ~b : b, sub, sf, true);
        } else {
            cpu_.flagN = (insn >> 3) & 1u;
            cpu_.flagZ = (insn >> 2) & 1u;
            cpu_.flagC = (insn >> 1) & 1u;
            cpu_.flagV = insn & 1u;
        }
        BOSX_TRACE(pc, "%s %s, %s, %s [N=%d Z=%d C=%d V=%d]", sub ? "CCMP" : "CCMN", rn(n, sf).c_str(),
            isImm ? ("#" + std::to_string(m)).c_str() : rn(m, sf).c_str(), COND_NAMES[cond],
            cpu_.flagN, cpu_.flagZ, cpu_.flagC, cpu_.flagV);
        return Step::Continue;
    }

    if ((insn & 0x3FE00800u) == 0x1A800000u) {  // CSEL, CSINC, CSINV, CSNEG
        const uint32_t kind = ((insn >> 29) & 2u) | ((insn >> 10) & 1u), cond = (insn >> 12) & 0xFu;
        uint64_t res = reg(n);
        if (!evalCond(cond)) {
            res = reg(m);
            if (kind == 1) res += 1;
            else if (kind == 2) res = ~res;
            else if (kind == 3) res = 0 - res;
        }
        setReg(rd, res, sf);
        static const char* const names[] = {"CSEL", "CSINC", "CSINV", "CSNEG"};
        BOSX_TRACE(pc, "%s %s, %s, %s, %s (-> 0x%llx)", names[kind], rn(rd, sf).c_str(), rn(n, sf).c_str(),
            rn(m, sf).c_str(), COND_NAMES[cond], ull(truncate(res, sf)));
        return Step::Continue;
    }

    if ((insn & 0x7FE00000u) == 0x1AC00000u) {  // Two-source
        const uint64_t a = truncate(reg(n), sf), b = truncate(reg(m), sf);
        const char* name = nullptr;
        uint64_t res = 0;
        switch ((insn >> 10) & 0x3Fu) {
            case 2: name = "UDIV"; res = b ? a / b : 0; break;
            case 3: {
                name = "SDIV";
                const int64_t sa = signExtend(a, width), sb = signExtend(b, width);
                res = sb == 0 ? 0 : sb == -1 ? 0 - a : static_cast<uint64_t>(sa / sb);
                break;
            }
            case 8:  name = "LSLV"; res = shiftValue(a, 0, static_cast<uint32_t>(b % width), sf); break;
            case 9:  name = "LSRV"; res = shiftValue(a, 1, static_cast<uint32_t>(b % width), sf); break;
            case 10: name = "ASRV"; res = shiftValue(a, 2, static_cast<uint32_t>(b % width), sf); break;
            case 11: name = "RORV"; res = shiftValue(a, 3, static_cast<uint32_t>(b % width), sf); break;
            default: return unsupported(insn, pc);
        }
        setReg(rd, res, sf);
        BOSX_TRACE(pc, "%s %s, %s, %s (-> 0x%llx)", name, rn(rd, sf).c_str(), rn(n, sf).c_str(), rn(m, sf).c_str(),
            ull(truncate(res, sf)));
        return Step::Continue;
    }

    if ((insn & 0x7FFF0000u) == 0x5AC00000u) {  // One-source
        const uint64_t a = truncate(reg(n), sf);
        const uint32_t op = (insn >> 10) & 0x3Fu;
        const char* name = nullptr;
        uint64_t res = 0;
        auto reverseBytes = [&](uint32_t group) {
            uint64_t r = 0;
            for (uint32_t i = 0; i < width / 8; ++i) {
                const uint32_t j = (i / group) * group + (group - 1 - i % group);
                r |= ((a >> (i * 8)) & 0xFFu) << (j * 8);
            }
            return r;
        };
        auto countZeros = [&](uint64_t v) {
            return static_cast<uint64_t>(std::countl_zero(v)) - (sf ? 0 : 32);
        };
        if (op == 0) { name = "RBIT"; for (uint32_t i = 0; i < width; ++i) res |= ((a >> i) & 1u) << (width - 1 - i); }
        else if (op == 1) { name = "REV16"; res = reverseBytes(2); }
        else if (op == 2) { name = sf ? "REV32" : "REV"; res = reverseBytes(4); }
        else if (op == 3 && sf) { name = "REV"; res = reverseBytes(8); }
        else if (op == 4) { name = "CLZ"; res = countZeros(a); }
        else if (op == 5) {
            name = "CLS";
            const uint64_t s = static_cast<uint64_t>(signExtend(a, width) >> 63);
            res = countZeros(truncate(a ^ s, sf)) - 1;
        } else return unsupported(insn, pc);
        setReg(rd, res, sf);
        BOSX_TRACE(pc, "%s %s, %s (-> 0x%llx)", name, rn(rd, sf).c_str(), rn(n, sf).c_str(), ull(res));
        return Step::Continue;
    }

    if ((insn & 0x7F000000u) == 0x1B000000u) {  // Three-source multiply
        const uint32_t op31 = (insn >> 21) & 7u, ra = (insn >> 10) & 0x1Fu;
        const bool sub = (insn >> 15) & 1u;
        uint64_t res = 0;
        const char* name = nullptr;
        if (op31 == 0) {
            const uint64_t p = reg(n) * reg(m);
            res = sub ? reg(ra) - p : reg(ra) + p;
            name = sub ? "MSUB" : "MADD";
        } else if (sf && (op31 == 1 || op31 == 5)) {
            const uint64_t p = op31 == 1
                ? static_cast<uint64_t>(signExtend(reg(n), 32) * signExtend(reg(m), 32))
                : (reg(n) & 0xFFFFFFFFu) * (reg(m) & 0xFFFFFFFFu);
            res = sub ? reg(ra) - p : reg(ra) + p;
            name = op31 == 1 ? (sub ? "SMSUBL" : "SMADDL") : (sub ? "UMSUBL" : "UMADDL");
        } else if (sf && !sub && (op31 == 2 || op31 == 6)) {
            const uint64_t a = reg(n), b = reg(m);
            res = mulHighUnsigned(a, b);
            if (op31 == 2) {
                if (a >> 63) res -= b;
                if (b >> 63) res -= a;
            }
            name = op31 == 2 ? "SMULH" : "UMULH";
        } else return unsupported(insn, pc);
        setReg(rd, res, sf);
        BOSX_TRACE(pc, "%s %s, %s, %s, %s (-> 0x%llx)", name, rn(rd, sf).c_str(), rn(n, sf).c_str(), rn(m, sf).c_str(),
            rn(ra, sf).c_str(), ull(truncate(res, sf)));
        return Step::Continue;
    }
    return unsupported(insn, pc);
}

MachOUserSandbox::Step MachOUserSandbox::execLoadStore(uint32_t insn, uint64_t pc) {
    if ((insn >> 26) & 1u) return unsupported(insn, pc);  // SIMD/FP registers
    const uint32_t rt = insn & 0x1Fu, n = (insn >> 5) & 0x1Fu, size = insn >> 30;

    if ((insn & 0x3B000000u) == 0x18000000u) {  // LDR (literal)
        const uint64_t addr = pc + static_cast<uint64_t>(signExtend((insn >> 5) & 0x7FFFFu, 19) * 4);
        if (size == 3) return Step::Continue;  // PRFM
        uint64_t v = 0;
        if (!readGuestMemory(addr, &v, size == 1 ? 8 : 4)) return dataFault(pc, addr, false);
        if (size == 2) v = static_cast<uint64_t>(signExtend(v, 32));
        setReg(rt, v, true);
        BOSX_TRACE(pc, "LDR %s, [0x%llx] (-> 0x%llx)", rn(rt, size != 0).c_str(), ull(addr), ull(v));
        return Step::Continue;
    }

    if ((insn & 0x3A000000u) == 0x28000000u) {  // STP, LDP
        const uint32_t mode = (insn >> 23) & 3u, rt2 = (insn >> 10) & 0x1Fu;  // 0 no-alloc, 1 post, 2 offset, 3 pre
        const bool load = (insn >> 22) & 1u;
        if (size == 3 || (size == 1 && (!load || mode == 0))) return unsupported(insn, pc);
        const bool sf = size == 2;
        const size_t bytes = sf ? 8 : 4;
        const int64_t off = signExtend((insn >> 15) & 0x7Fu, 7) * static_cast<int64_t>(bytes);
        const uint64_t base = regSp(n);
        const uint64_t moved = base + static_cast<uint64_t>(off);
        const uint64_t addr = mode == 1 ? base : moved;
        const uint64_t addr2 = addr + bytes;
        if (load) {
            uint64_t v1 = 0, v2 = 0;
            if (!readGuestMemory(addr, &v1, bytes)) return dataFault(pc, addr, false);
            if (!readGuestMemory(addr2, &v2, bytes)) return dataFault(pc, addr2, false);
            if (size == 1) {  // LDPSW
                v1 = static_cast<uint64_t>(signExtend(v1, 32));
                v2 = static_cast<uint64_t>(signExtend(v2, 32));
            }
            setReg(rt, v1, true);
            setReg(rt2, v2, true);
        } else {
            const uint64_t v1 = reg(rt), v2 = reg(rt2);
            if (!writeGuestMemory(addr, &v1, bytes)) return dataFault(pc, addr, true);
            if (!writeGuestMemory(addr2, &v2, bytes)) return dataFault(pc, addr2, true);
        }
        if (mode & 1u) setRegSp(n, moved, true);
        const char* fmt = mode == 1 ? "%s %s, %s, [%s], #%lld" : mode == 3 ? "%s %s, %s, [%s, #%lld]!" : "%s %s, %s, [%s, #%lld]";
        BOSX_TRACE(pc, fmt, load ? (size == 1 ? "LDPSW" : "LDP") : "STP", rn(rt, size != 0).c_str(), rn(rt2, size != 0).c_str(),
            rnSp(n, true).c_str(), static_cast<long long>(off));
        return Step::Continue;
    }

    const size_t bytes = size_t{1} << size;
    static const char* const suffix[] = {"B", "H", "", ""};

    if ((insn & 0x3F000000u) == 0x08000000u) {  // Exclusive and ordered; one core, so always succeeds
        const bool load = (insn >> 22) & 1u, ordered = (insn >> 23) & 1u;
        if ((insn >> 21) & 1u) return unsupported(insn, pc);  // pairs and CAS
        const uint64_t addr = regSp(n);
        if (addr % bytes) return stop(StopReason::Fault, pc, "EXC_ARM_DA_ALIGN at " + hexStr(addr));
        if (load) {
            uint64_t v = 0;
            if (!readGuestMemory(addr, &v, bytes)) return dataFault(pc, addr, false);
            setReg(rt, v, true);
        } else {
            const uint64_t v = reg(rt);
            if (!writeGuestMemory(addr, &v, bytes)) return dataFault(pc, addr, true);
            if (!ordered) setReg((insn >> 16) & 0x1Fu, 0, true);
        }
        BOSX_TRACE(pc, "%s%s %s, [%s]", load ? (ordered ? "LDAR" : "LDXR") : (ordered ? "STLR" : "STXR"), suffix[size],
            rn(rt, size == 3).c_str(), rnSp(n, true).c_str());
        return Step::Continue;
    }

    if ((insn & 0x3B200C00u) == 0x38200000u) {  // LSE atomics
        const uint32_t op = (insn >> 12) & 0xFu, rs = (insn >> 16) & 0x1Fu;
        const uint64_t addr = regSp(n);
        if (op > 3 && op != 8) return unsupported(insn, pc);
        if (addr % bytes) return stop(StopReason::Fault, pc, "EXC_ARM_DA_ALIGN at " + hexStr(addr));
        uint64_t old = 0;
        if (!readGuestMemory(addr, &old, bytes)) return dataFault(pc, addr, false);
        const uint64_t s = reg(rs);
        const uint64_t v = op == 0 ? old + s : op == 1 ? (old & ~s) : op == 2 ? (old ^ s) : op == 3 ? (old | s) : s;
        if (!writeGuestMemory(addr, &v, bytes)) return dataFault(pc, addr, true);
        setReg(rt, old, true);
        static const char* const names[] = {"LDADD", "LDCLR", "LDEOR", "LDSET"};
        BOSX_TRACE(pc, "%s%s %s, %s, [%s]", op == 8 ? "SWP" : names[op], suffix[size], rn(rs, size == 3).c_str(),
            rn(rt, size == 3).c_str(), rnSp(n, true).c_str());
        return Step::Continue;
    }

    // Single register: unsigned offset, unscaled, pre/post-index, register offset
    const uint32_t opc = (insn >> 22) & 3u;
    const uint64_t base = regSp(n);
    uint64_t addr = base, writeback = base;
    bool hasWriteback = false;
    const char* form = "";
    if ((insn & 0x3B000000u) == 0x39000000u) {
        addr = base + (static_cast<uint64_t>((insn >> 10) & 0xFFFu) << size);
    } else if ((insn & 0x3B200000u) == 0x38000000u) {
        const uint64_t moved = base + static_cast<uint64_t>(signExtend((insn >> 12) & 0x1FFu, 9));
        switch ((insn >> 10) & 3u) {
            case 0: addr = moved; break;
            case 1: hasWriteback = true; writeback = moved; form = " post-index"; break;
            case 3: hasWriteback = true; writeback = moved; addr = moved; form = " pre-index"; break;
            default: return unsupported(insn, pc);
        }
    } else if ((insn & 0x3B200C00u) == 0x38200800u) {
        const uint32_t option = (insn >> 13) & 7u;
        if (!(option & 2u)) return unsupported(insn, pc);
        addr = base + extendValue(reg((insn >> 16) & 0x1Fu), option, ((insn >> 12) & 1u) ? size : 0);
    } else {
        return unsupported(insn, pc);
    }

    if (size == 3 && opc == 2 && !hasWriteback) { BOSX_TRACE(pc, "PRFM (no-op)"); return Step::Continue; }
    if ((size == 3 && opc >= 2) || (size == 2 && opc == 3)) return unsupported(insn, pc);

    if (opc == 0) {
        const uint64_t v = reg(rt);
        if (!writeGuestMemory(addr, &v, bytes)) return dataFault(pc, addr, true);
        BOSX_TRACE(pc, "STR%s %s (0x%llx), [0x%llx]%s", suffix[size], rn(rt, size == 3).c_str(), ull(v), ull(addr), form);
    } else {
        uint64_t v = 0;
        if (!readGuestMemory(addr, &v, bytes)) return dataFault(pc, addr, false);
        const bool sf = size == 3 || opc == 2;
        if (opc >= 2) v = truncate(static_cast<uint64_t>(signExtend(v, static_cast<unsigned>(bytes * 8))), sf);
        setReg(rt, v, true);
        BOSX_TRACE(pc, "LDR%s%s%s %s, [0x%llx]%s (-> 0x%llx)", opc >= 2 ? "S" : "", suffix[size],
            (opc >= 2 && size == 2) ? "W" : "", rn(rt, sf).c_str(), ull(addr), form, ull(v));
    }
    if (hasWriteback) setRegSp(n, writeback, true);
    return Step::Continue;
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

EmuExecutionResult MachOUserSandbox::finish(uint64_t entry) const {
    EmuExecutionResult res{};
    res.ok = stopReason_ == StopReason::Exited || stopReason_ == StopReason::Returned;
    res.exitCode = exitCode_;
    res.pid = pid_;
    res.entryPoint = entry;
    res.instructionsExecuted = cpu_.instructionsExecuted;
    res.mappedBytes = mappedBytes();
    res.finalCpu = cpu_;
    res.stdoutLog = stdoutBuf_;
    res.traceLog = trace_;
    res.stopReason = stopReason_;
    res.stopDetail = stopDetail_;
    return res;
}

EmuExecutionResult MachOUserSandbox::runCustomCode(const std::vector<uint32_t>& machineCode, const std::string& dataString) {
    constexpr uint64_t textBase = 0x100000000ULL;
    constexpr size_t maxCode = 1024 * 1024;
    const size_t codeBytes = machineCode.size() * sizeof(uint32_t);

    resetState();
    if (codeBytes == 0 || codeBytes > maxCode) {
        stopReason_ = StopReason::LoadError;
        stopDetail_ = codeBytes == 0 ? "no instructions to run" : "program is larger than 1 MiB";
        addTrace("load error: " + stopDetail_);
        return finish(textBase);
    }

    // The string sits at 0x100000200 unless the program is long enough to reach it.
    const size_t dataOffset = std::max<size_t>(0x200, (codeBytes + 15) & ~size_t{15});
    const size_t payload = dataOffset + dataString.size() + 1;
    const size_t fileOff = sizeof(macho::MachHeader64) + sizeof(macho::SegmentCommand64);
    std::vector<uint8_t> image(fileOff + payload, 0);

    macho::MachHeader64 hdr{};
    hdr.magic = macho::MH_MAGIC_64;
    hdr.cputype = macho::CPU_TYPE_ARM64;
    hdr.filetype = macho::MH_EXECUTE;
    hdr.ncmds = 1;
    hdr.sizeofcmds = sizeof(macho::SegmentCommand64);

    // One read/write/execute segment, so playground code can also modify its string.
    macho::SegmentCommand64 seg{};
    seg.cmd = macho::LC_SEGMENT_64;
    seg.cmdsize = sizeof(macho::SegmentCommand64);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = textBase;
    seg.vmsize = (payload + 0xFFF) & ~size_t{0xFFF};
    seg.fileoff = fileOff;
    seg.filesize = payload;
    seg.maxprot = 7;
    seg.initprot = 7;

    std::memcpy(image.data(), &hdr, sizeof(hdr));
    std::memcpy(image.data() + sizeof(hdr), &seg, sizeof(seg));
    std::memcpy(image.data() + fileOff, machineCode.data(), codeBytes);
    std::memcpy(image.data() + fileOff + dataOffset, dataString.data(), dataString.size());

    auto parsed = macho::parseMachO64(image.data(), image.size());
    if (!mapMachO(image.data(), image.size(), parsed)) return finish(textBase);
    cpu_.x[1] = textBase + dataOffset;
    executeArm64(textBase, 200'000);
    return finish(textBase);
}

EmuExecutionResult MachOUserSandbox::runBuiltInDemo() {
    static const char* const source = R"(
        MOV  X16, #20            // SYS_getpid
        SVC  #0x80
        SUB  SP, SP, #16
        BL   sum
        STR  X5, [SP]
        LDR  X6, [SP]
        ADD  SP, SP, #16
        MOV  X0, #1
        ADR  X1, msg
        MOV  X2, #64
        MOV  X16, #4             // SYS_write
        SVC  #0x80
        MOV  X0, #0
        MOV  X16, #1             // SYS_exit
        SVC  #0x80
    sum:
        STP  X29, X30, [SP, #-16]!
        MOV  X5, #0
        MOV  X4, #1
    again:
        ADD  X5, X5, X4
        ADD  X4, X4, #1
        CMP  X4, #5
        B.LE again
        LDP  X29, X30, [SP], #16
        RET
    msg:
        .ascii "ARM64 sandbox: loop 1..5 = 15, BL/RET, STP/LDP and stack all OK\n"
    )";
    const AssembleResult assembled = assembleArm64Text(source);
    if (!assembled.ok) {
        EmuExecutionResult res{};
        res.stopReason = StopReason::LoadError;
        res.stopDetail = assembled.errorMessage;
        return res;
    }
    return runCustomCode(assembled.machineCode);
}

bool MachOUserSandbox::loadFile(const std::string& path, macho::ParsedMachO& parsed) {
    resetState();
    auto fail = [&](const std::string& why) {
        stopReason_ = StopReason::LoadError;
        stopDetail_ = why;
        addTrace("load error: " + why);
        return false;
    };
    std::vector<uint8_t> buf;
    if (!macho::readImageFile(path, buf)) return fail("cannot read " + path);
    parsed = macho::parseMachO64(buf.data(), buf.size());
    if (!parsed.valid) return fail(path + " is not a 64-bit Mach-O file");
    if (!mapMachO(buf.data() + parsed.sliceOffset, parsed.sliceSize, parsed)) return false;
    regions_.pop_back();  // replace the default stack with one that carries argv[0]
    initGuestStack(path);
    return true;
}

EmuExecutionResult MachOUserSandbox::inspectAndStageFile(const std::string& path) {
    macho::ParsedMachO parsed;
    if (!loadFile(path, parsed)) return finish(0);
    dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | DARWIN_SYS_getpid, {});
    EmuExecutionResult res = finish(parsed.entryVaddr);
    res.ok = true;
    return res;
}

EmuExecutionResult MachOUserSandbox::runMachOFile(const std::string& path, size_t maxSteps) {
    macho::ParsedMachO parsed;
    if (!loadFile(path, parsed)) return finish(0);
    auto refuse = [&](const std::string& why) {
        stopReason_ = StopReason::LoadError;
        stopDetail_ = why;
        addTrace("load error: " + why);
        return finish(parsed.entryVaddr);
    };
    if (parsed.cputype != macho::CPU_TYPE_ARM64) return refuse("only arm64 code can run here (this is " + parsed.archName + ")");
    if (parsed.filetype != macho::MH_EXECUTE) return refuse("not an executable (Mach-O filetype " + std::to_string(parsed.filetype) + ")");
    if (!parsed.hasEntry) return refuse("no LC_MAIN or LC_UNIXTHREAD entry point");
    if (!parsed.dylibs.empty()) {
        addTrace("note: " + std::to_string(parsed.dylibs.size()) + " dylib(s) are not loaded; calls into them will fault");
    }
    if (!parsed.entryIsUnixThread) {  // LC_MAIN is called like main(argc, argv, envp, apple)
        cpu_.x[0] = 1;
        cpu_.x[1] = STACK_ARGS + 8;
        cpu_.x[2] = STACK_ARGS + 24;
        cpu_.x[3] = STACK_ARGS + 32;
    }
    const bool ok = executeArm64(parsed.entryVaddr, maxSteps);
    if (!ok && stopReason_ == StopReason::Fault && !parsed.dylibs.empty()) {
        stopDetail_ += " (this program needs " + parsed.dylibs.front() + ", which the sandbox does not provide)";
    }
    return finish(parsed.entryVaddr);
}

} // namespace bosx::kernel::emu
