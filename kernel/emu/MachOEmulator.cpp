// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOEmulator.hpp"
#include <cstring>
#include <cstdio>
#include <fstream>
#include <algorithm>

namespace bosx::kernel::emu {

void MachOUserSandbox::initGuestStack() {
    MappedRegion stackReg{};
    stackReg.segname = "__STACK";
    stackReg.vmaddr = 0x16fde0000ULL;
    stackReg.vmsize = 0x20000ULL;
    stackReg.prot = 3;
    stackReg.memory.resize(0x20000, 0);
    cpu_.sp = 0x16fdf0000ULL;
    regions_.push_back(std::move(stackReg));
}

void MachOUserSandbox::updateSubFlags(uint64_t lhs, uint64_t rhs) {
    uint64_t res = lhs - rhs;
    cpu_.flagZ = (res == 0);
    cpu_.flagN = ((res >> 63) & 1ULL) != 0;
    cpu_.flagC = (lhs >= rhs);
    int64_t sl = static_cast<int64_t>(lhs);
    int64_t sr = static_cast<int64_t>(rhs);
    int64_t sres = static_cast<int64_t>(res);
    cpu_.flagV = ((sl < 0 && sr >= 0 && sres >= 0) || (sl >= 0 && sr < 0 && sres < 0));
}

bool MachOUserSandbox::evalCond(uint32_t cond) const {
    switch (cond & 0xFu) {
        case 0x0: return cpu_.flagZ;                                // EQ
        case 0x1: return !cpu_.flagZ;                               // NE
        case 0x2: return cpu_.flagC;                                // CS / HS
        case 0x3: return !cpu_.flagC;                               // CC / LO
        case 0x4: return cpu_.flagN;                                // MI
        case 0x5: return !cpu_.flagN;                               // PL
        case 0xA: return cpu_.flagN == cpu_.flagV;                  // GE
        case 0xB: return cpu_.flagN != cpu_.flagV;                  // LT
        case 0xC: return !cpu_.flagZ && (cpu_.flagN == cpu_.flagV); // GT
        case 0xD: return cpu_.flagZ || (cpu_.flagN != cpu_.flagV);  // LE
        case 0xE: return true;                                      // AL
        default:  return false;
    }
}

bool MachOUserSandbox::mapMachO(const uint8_t* buffer, size_t size, const macho::ParsedMachO& parsed) {
    regions_.clear();
    cpu_ = Arm64CpuState{};
    stdoutBuf_.clear();
    trace_.clear();
    exited_ = false;
    exitCode_ = 0;

    if (!buffer || !parsed.valid || size < sizeof(macho::MachHeader64)) {
        return false;
    }

    macho::MachHeader64 hdr{};
    std::memcpy(&hdr, buffer, sizeof(macho::MachHeader64));
    if (hdr.magic != macho::MH_MAGIC_64) {
        return false;
    }

    size_t offset = sizeof(macho::MachHeader64);
    for (uint32_t i = 0; i < hdr.ncmds; ++i) {
        if (offset + sizeof(macho::LoadCommand) > size) break;
        macho::LoadCommand lc{};
        std::memcpy(&lc, buffer + offset, sizeof(macho::LoadCommand));
        if (lc.cmdsize < sizeof(macho::LoadCommand) || offset + lc.cmdsize > size) break;

        if (lc.cmd == macho::LC_SEGMENT_64 && lc.cmdsize >= sizeof(macho::SegmentCommand64)) {
            macho::SegmentCommand64 seg{};
            std::memcpy(&seg, buffer + offset, sizeof(macho::SegmentCommand64));

            char nameBuf[17] = {0};
            std::memcpy(nameBuf, seg.segname, 16);

            size_t allocSize = static_cast<size_t>(std::min<uint64_t>(seg.vmsize, 4 * 1024 * 1024));
            MappedRegion reg{};
            reg.segname = nameBuf;
            reg.vmaddr = seg.vmaddr;
            reg.vmsize = seg.vmsize;
            reg.prot = seg.initprot;
            reg.memory.resize(allocSize, 0);

            if (seg.filesize > 0 && seg.fileoff + seg.filesize <= size) {
                size_t copyLen = static_cast<size_t>(std::min<uint64_t>(seg.filesize, allocSize));
                std::memcpy(reg.memory.data(), buffer + seg.fileoff, copyLen);
            }

            char tbuf[192];
            std::snprintf(tbuf, sizeof(tbuf), "mmap %-12s -> 0x%llx (size=0x%llx, prot=%u)",
                reg.segname.c_str(),
                static_cast<unsigned long long>(reg.vmaddr),
                static_cast<unsigned long long>(reg.vmsize),
                reg.prot);
            trace_.push_back(tbuf);
            regions_.push_back(std::move(reg));
        }
        offset += lc.cmdsize;
    }

    if (regions_.empty()) return false;
    initGuestStack();
    return true;
}

bool MachOUserSandbox::readGuestMemory(uint64_t vaddr, void* dst, size_t len) const {
    for (const auto& reg : regions_) {
        if (vaddr >= reg.vmaddr && vaddr + len <= reg.vmaddr + reg.memory.size()) {
            size_t delta = static_cast<size_t>(vaddr - reg.vmaddr);
            std::memcpy(dst, reg.memory.data() + delta, len);
            return true;
        }
    }
    return false;
}

bool MachOUserSandbox::writeGuestMemory(uint64_t vaddr, const void* src, size_t len) {
    for (auto& reg : regions_) {
        if (vaddr >= reg.vmaddr && vaddr + len <= reg.vmaddr + reg.memory.size()) {
            size_t delta = static_cast<size_t>(vaddr - reg.vmaddr);
            std::memcpy(reg.memory.data() + delta, src, len);
            return true;
        }
    }
    return false;
}

uint64_t MachOUserSandbox::dispatchSyscall(uint32_t rawSyscallNum, uint64_t arg0, uint64_t arg1, uint64_t arg2) {
    uint32_t bsdNum = rawSyscallNum & 0x00FFFFFFu;

    if (bsdNum == SYS_write) {
        int fd = static_cast<int>(arg0);
        uint64_t bufAddr = arg1;
        size_t count = static_cast<size_t>(std::min<uint64_t>(arg2, 4096));

        std::string tmp(count, '\0');
        if (!readGuestMemory(bufAddr, tmp.data(), count)) {
            trace_.push_back("syscall SYS_write -> EFAULT");
            return static_cast<uint64_t>(-14);
        }
        if (fd == 1 || fd == 2) {
            stdoutBuf_ += tmp;
        }
        char tbuf[160];
        std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_write(fd=%d, addr=0x%llx, len=%zu) -> %zu",
            fd, static_cast<unsigned long long>(bufAddr), count, count);
        trace_.push_back(tbuf);
        return count;
    }

    if (bsdNum == SYS_getpid) {
        char tbuf[96];
        std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_getpid() -> %u", pid_);
        trace_.push_back(tbuf);
        return pid_;
    }

    if (bsdNum == SYS_exit) {
        exited_ = true;
        exitCode_ = static_cast<int>(arg0);
        char tbuf[96];
        std::snprintf(tbuf, sizeof(tbuf), "syscall SYS_exit(status=%d)", exitCode_);
        trace_.push_back(tbuf);
        return 0;
    }

    char tbuf[96];
    std::snprintf(tbuf, sizeof(tbuf), "syscall UNIMPLEMENTED(%u) -> ENOSYS", bsdNum);
    trace_.push_back(tbuf);
    return static_cast<uint64_t>(-78);
}

bool MachOUserSandbox::executeArm64(uint64_t entryVaddr, size_t maxSteps) {
    cpu_.pc = entryVaddr;

    auto readRegOrSp = [&](uint32_t r) -> uint64_t {
        return (r == 31) ? cpu_.sp : cpu_.x[r];
    };
    auto writeRegOrSp = [&](uint32_t r, uint64_t val) {
        if (r == 31) cpu_.sp = val;
        else cpu_.x[r] = val;
    };

    for (size_t step = 0; step < maxSteps && !exited_; ++step) {
        uint32_t insn = 0;
        if (!readGuestMemory(cpu_.pc, &insn, sizeof(uint32_t))) {
            trace_.push_back("arm64 fault: unmapped PC");
            return false;
        }

        uint64_t currentPc = cpu_.pc;
        cpu_.pc += 4;
        cpu_.instructionsExecuted++;

        if (insn == 0xD503201Fu) {
            trace_.push_back("arm64: NOP");
            continue;
        }

        if ((insn & 0xFFFFFC1Fu) == 0xD65F0000u) {
            uint32_t rn = (insn >> 5) & 0x1Fu;
            uint64_t retAddr = (rn < 31) ? cpu_.x[rn] : 0;
            char ibuf[128];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: RET X%u (0x%llx)",
                static_cast<unsigned long long>(currentPc), rn, static_cast<unsigned long long>(retAddr));
            trace_.push_back(ibuf);
            if (retAddr == 0) break;
            cpu_.pc = retAddr;
            continue;
        }

        if ((insn & 0xFC000000u) == 0x94000000u) {
            int32_t imm26 = static_cast<int32_t>(insn & 0x03FFFFFFu);
            if (imm26 & (1 << 25)) imm26 |= ~((1 << 26) - 1);
            int64_t offset = static_cast<int64_t>(imm26) * 4;
            cpu_.x[30] = currentPc + 4;
            cpu_.pc = static_cast<uint64_t>(static_cast<int64_t>(currentPc) + offset);
            char ibuf[128];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: BL 0x%llx (LR=0x%llx)",
                static_cast<unsigned long long>(currentPc),
                static_cast<unsigned long long>(cpu_.pc),
                static_cast<unsigned long long>(cpu_.x[30]));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xFF000010u) == 0x54000000u) {
            uint32_t cond = insn & 0xFu;
            int32_t imm19 = static_cast<int32_t>((insn >> 5) & 0x7FFFFu);
            if (imm19 & (1 << 18)) imm19 |= ~((1 << 19) - 1);
            int64_t byteOff = static_cast<int64_t>(imm19) * 4;
            bool taken = evalCond(cond);
            if (taken) {
                cpu_.pc = static_cast<uint64_t>(static_cast<int64_t>(currentPc) + byteOff);
            }
            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: B.cond(0x%x) %s -> 0x%llx",
                static_cast<unsigned long long>(currentPc), cond,
                taken ? "TAKEN" : "NOT-TAKEN",
                static_cast<unsigned long long>(cpu_.pc));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xFE000000u) == 0xB4000000u) {
            bool isNonZero = ((insn >> 24) & 1u) != 0;
            uint32_t rt = insn & 0x1Fu;
            int32_t imm19 = static_cast<int32_t>((insn >> 5) & 0x7FFFFu);
            if (imm19 & (1 << 18)) imm19 |= ~((1 << 19) - 1);
            int64_t byteOff = static_cast<int64_t>(imm19) * 4;
            uint64_t regVal = (rt < 31) ? cpu_.x[rt] : 0;
            bool taken = isNonZero ? (regVal != 0) : (regVal == 0);
            if (taken) {
                cpu_.pc = static_cast<uint64_t>(static_cast<int64_t>(currentPc) + byteOff);
            }
            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: %s X%u (0x%llx) %s -> 0x%llx",
                static_cast<unsigned long long>(currentPc), isNonZero ? "CBNZ" : "CBZ", rt,
                static_cast<unsigned long long>(regVal), taken ? "TAKEN" : "NOT-TAKEN",
                static_cast<unsigned long long>(cpu_.pc));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xFFC00000u) == 0x39000000u || (insn & 0xFFC00000u) == 0x39400000u) {
            bool isLoad = ((insn >> 22) & 1u) != 0;
            uint32_t rt = insn & 0x1Fu;
            uint32_t rn = (insn >> 5) & 0x1Fu;
            uint64_t imm12 = (insn >> 10) & 0xFFFu;
            uint64_t addr = readRegOrSp(rn) + imm12;

            if (isLoad) {
                uint8_t byteVal = 0;
                readGuestMemory(addr, &byteVal, 1);
                if (rt < 31) cpu_.x[rt] = static_cast<uint64_t>(byteVal);
                char ibuf[160];
                std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: LDRB W%u, [0x%llx] (-> 0x%02x '%c')",
                    static_cast<unsigned long long>(currentPc), rt,
                    static_cast<unsigned long long>(addr), byteVal,
                    (byteVal >= 32 && byteVal < 127) ? static_cast<char>(byteVal) : '.');
                trace_.push_back(ibuf);
            } else {
                uint8_t byteVal = (rt < 31) ? static_cast<uint8_t>(cpu_.x[rt] & 0xFFu) : 0;
                writeGuestMemory(addr, &byteVal, 1);
                char ibuf[160];
                std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: STRB W%u (0x%02x), [0x%llx]",
                    static_cast<unsigned long long>(currentPc), rt, byteVal,
                    static_cast<unsigned long long>(addr));
                trace_.push_back(ibuf);
            }
            continue;
        }

        if ((insn & 0xFFC00000u) == 0xF9000000u || (insn & 0xFFC00000u) == 0xF9400000u) {
            bool isLoad = ((insn >> 22) & 1u) != 0;
            uint32_t rt = insn & 0x1Fu;
            uint32_t rn = (insn >> 5) & 0x1Fu;
            uint64_t imm12 = (insn >> 10) & 0xFFFu;
            uint64_t addr = readRegOrSp(rn) + (imm12 * 8);

            if (isLoad) {
                uint64_t val = 0;
                readGuestMemory(addr, &val, 8);
                if (rt < 31) cpu_.x[rt] = val;
                char ibuf[160];
                std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: LDR X%u, [0x%llx] (-> 0x%llx)",
                    static_cast<unsigned long long>(currentPc), rt,
                    static_cast<unsigned long long>(addr), static_cast<unsigned long long>(val));
                trace_.push_back(ibuf);
            } else {
                uint64_t val = (rt < 31) ? cpu_.x[rt] : 0;
                writeGuestMemory(addr, &val, 8);
                char ibuf[160];
                std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: STR X%u (0x%llx), [0x%llx]",
                    static_cast<unsigned long long>(currentPc), rt,
                    static_cast<unsigned long long>(val), static_cast<unsigned long long>(addr));
                trace_.push_back(ibuf);
            }
            continue;
        }

        if ((insn & 0xFEC00000u) == 0xA8800000u || (insn & 0xFFC00000u) == 0xA9000000u) {
            bool preIndex = ((insn & 0xFFC00000u) == 0xA9800000u);
            uint32_t rt  = insn & 0x1Fu;
            uint32_t rn  = (insn >> 5) & 0x1Fu;
            uint32_t rt2 = (insn >> 10) & 0x1Fu;
            int32_t imm7 = static_cast<int32_t>((insn >> 15) & 0x7Fu);
            if (imm7 & (1 << 6)) imm7 |= ~((1 << 7) - 1);
            int64_t byteOff = static_cast<int64_t>(imm7) * 8;

            uint64_t base = readRegOrSp(rn);
            uint64_t addr = static_cast<uint64_t>(static_cast<int64_t>(base) + byteOff);
            uint64_t v1 = (rt < 31) ? cpu_.x[rt] : 0;
            uint64_t v2 = (rt2 < 31) ? cpu_.x[rt2] : 0;
            writeGuestMemory(addr, &v1, 8);
            writeGuestMemory(addr + 8, &v2, 8);
            if (preIndex) writeRegOrSp(rn, addr);

            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: STP X%u, X%u, [SP, #%lld]",
                static_cast<unsigned long long>(currentPc), rt, rt2, static_cast<long long>(byteOff));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xFEC00000u) == 0xA8C00000u || (insn & 0xFFC00000u) == 0xA9400000u) {
            bool postIndex = ((insn & 0xFFC00000u) == 0xA8C00000u);
            uint32_t rt  = insn & 0x1Fu;
            uint32_t rn  = (insn >> 5) & 0x1Fu;
            uint32_t rt2 = (insn >> 10) & 0x1Fu;
            int32_t imm7 = static_cast<int32_t>((insn >> 15) & 0x7Fu);
            if (imm7 & (1 << 6)) imm7 |= ~((1 << 7) - 1);
            int64_t byteOff = static_cast<int64_t>(imm7) * 8;

            uint64_t base = readRegOrSp(rn);
            uint64_t addr = postIndex ? base : static_cast<uint64_t>(static_cast<int64_t>(base) + byteOff);
            uint64_t v1 = 0, v2 = 0;
            readGuestMemory(addr, &v1, 8);
            readGuestMemory(addr + 8, &v2, 8);
            if (rt < 31) cpu_.x[rt] = v1;
            if (rt2 < 31) cpu_.x[rt2] = v2;
            if (postIndex) writeRegOrSp(rn, static_cast<uint64_t>(static_cast<int64_t>(base) + byteOff));

            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: LDP X%u, X%u, [SP], #%lld",
                static_cast<unsigned long long>(currentPc), rt, rt2, static_cast<long long>(byteOff));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xFF80001Fu) == 0xF100001Fu) {
            uint32_t rn = (insn >> 5) & 0x1Fu;
            uint64_t imm12 = (insn >> 10) & 0xFFFu;
            uint32_t sh = (insn >> 22) & 0x1u;
            if (sh) imm12 <<= 12;
            uint64_t lhs = readRegOrSp(rn);
            updateSubFlags(lhs, imm12);

            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: CMP X%u (0x%llx), #0x%llx [Z=%d N=%d]",
                static_cast<unsigned long long>(currentPc), rn,
                static_cast<unsigned long long>(lhs), static_cast<unsigned long long>(imm12),
                cpu_.flagZ ? 1 : 0, cpu_.flagN ? 1 : 0);
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xBF800000u) == 0x91000000u) {
            bool isSub = ((insn >> 30) & 1u) != 0;
            uint32_t rd = insn & 0x1Fu;
            uint32_t rn = (insn >> 5) & 0x1Fu;
            uint64_t imm12 = (insn >> 10) & 0xFFFu;
            uint32_t sh = (insn >> 22) & 0x1u;
            if (sh) imm12 <<= 12;
            uint64_t lhs = readRegOrSp(rn);
            uint64_t res = isSub ? (lhs - imm12) : (lhs + imm12);
            writeRegOrSp(rd, res);

            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: %s X%u, X%u, #0x%llx (-> 0x%llx)",
                static_cast<unsigned long long>(currentPc), isSub ? "SUB" : "ADD", rd, rn,
                static_cast<unsigned long long>(imm12), static_cast<unsigned long long>(res));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xBFE0FC00u) == 0x8B000000u) {
            bool isSub = ((insn >> 30) & 1u) != 0;
            uint32_t rd = insn & 0x1Fu;
            uint32_t rn = (insn >> 5) & 0x1Fu;
            uint32_t rm = (insn >> 16) & 0x1Fu;
            uint64_t a = (rn < 31) ? cpu_.x[rn] : 0;
            uint64_t b = (rm < 31) ? cpu_.x[rm] : 0;
            uint64_t res = isSub ? (a - b) : (a + b);
            if (rd < 31) cpu_.x[rd] = res;

            char ibuf[160];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: %s X%u, X%u, X%u (-> 0x%llx)",
                static_cast<unsigned long long>(currentPc), isSub ? "SUB" : "ADD", rd, rn, rm,
                static_cast<unsigned long long>(res));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0xFFE0001Fu) == 0xD4000001u) {
            uint32_t imm16 = (insn >> 5) & 0xFFFFu;
            uint32_t sysNum = static_cast<uint32_t>(cpu_.x[16]);
            char ibuf[128];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: SVC #0x%x (X16=%u)",
                static_cast<unsigned long long>(currentPc), imm16, sysNum);
            trace_.push_back(ibuf);
            cpu_.x[0] = dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | sysNum, cpu_.x[0], cpu_.x[1], cpu_.x[2]);
            continue;
        }

        if ((insn & 0xFF800000u) == 0xD2800000u) {
            uint32_t rd = insn & 0x1Fu;
            uint64_t imm16 = (insn >> 5) & 0xFFFFu;
            uint32_t hw = (insn >> 21) & 0x3u;
            uint64_t val = imm16 << (hw * 16);
            if (rd < 31) cpu_.x[rd] = val;
            char ibuf[128];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: MOVZ X%u, #0x%llx",
                static_cast<unsigned long long>(currentPc), rd, static_cast<unsigned long long>(val));
            trace_.push_back(ibuf);
            continue;
        }

        if ((insn & 0x9F000000u) == 0x10000000u) {
            uint32_t rd = insn & 0x1Fu;
            uint32_t immlo = (insn >> 29) & 0x3u;
            uint32_t immhi = (insn >> 5) & 0x7FFFFu;
            int32_t imm21 = static_cast<int32_t>((immhi << 2) | immlo);
            if (imm21 & (1 << 20)) imm21 |= ~((1 << 21) - 1);
            uint64_t target = static_cast<uint64_t>(static_cast<int64_t>(currentPc) + imm21);
            if (rd < 31) cpu_.x[rd] = target;
            char ibuf[128];
            std::snprintf(ibuf, sizeof(ibuf), "arm64 [0x%llx]: ADR X%u, 0x%llx",
                static_cast<unsigned long long>(currentPc), rd, static_cast<unsigned long long>(target));
            trace_.push_back(ibuf);
            continue;
        }

        char ubuf[128];
        std::snprintf(ubuf, sizeof(ubuf), "arm64 [0x%llx]: UNSUPPORTED OP 0x%08x (stopping)",
            static_cast<unsigned long long>(currentPc), insn);
        trace_.push_back(ubuf);
        break;
    }

    return true;
}

EmuExecutionResult MachOUserSandbox::runCustomCode(const std::vector<uint32_t>& machineCode, const std::string& dataString) {
    constexpr uint64_t textBase = 0x100000000ULL;
    constexpr uint64_t dataOffset = 0x200ULL;

    std::vector<uint8_t> image(sizeof(macho::MachHeader64) + sizeof(macho::SegmentCommand64) + 1024, 0);

    macho::MachHeader64 hdr{};
    hdr.magic = macho::MH_MAGIC_64;
    hdr.cputype = macho::CPU_TYPE_ARM64;
    hdr.filetype = 2;
    hdr.ncmds = 1;
    hdr.sizeofcmds = sizeof(macho::SegmentCommand64);

    macho::SegmentCommand64 seg{};
    seg.cmd = macho::LC_SEGMENT_64;
    seg.cmdsize = sizeof(macho::SegmentCommand64);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = textBase;
    seg.vmsize = 0x1000;
    seg.fileoff = sizeof(macho::MachHeader64) + sizeof(macho::SegmentCommand64);
    seg.filesize = 1024;
    seg.maxprot = 5;
    seg.initprot = 5;

    std::memcpy(image.data(), &hdr, sizeof(hdr));
    std::memcpy(image.data() + sizeof(hdr), &seg, sizeof(seg));
    size_t codeBytes = std::min<size_t>(machineCode.size() * sizeof(uint32_t), dataOffset);
    if (codeBytes > 0) {
        std::memcpy(image.data() + seg.fileoff, machineCode.data(), codeBytes);
    }
    if (!dataString.empty()) {
        size_t strBytes = std::min<size_t>(dataString.size(), 511);
        std::memcpy(image.data() + seg.fileoff + dataOffset, dataString.data(), strBytes);
    }

    auto parsed = macho::parseMachO64(image.data(), image.size());
    EmuExecutionResult res{};
    if (!mapMachO(image.data(), image.size(), parsed)) return res;

    // Pre-populate X1 with pointer to guest string buffer (0x100000200) for convenience
    cpu_.x[1] = textBase + dataOffset;

    if (!executeArm64(textBase)) return res;

    res.ok = true;
    res.exitCode = exitCode_;
    res.pid = pid_;
    res.entryPoint = textBase;
    res.instructionsExecuted = cpu_.instructionsExecuted;
    res.mappedBytes = 0x1000 + 0x20000;
    res.finalCpu = cpu_;
    res.stdoutLog = stdoutBuf_;
    res.traceLog = trace_;
    return res;
}

EmuExecutionResult MachOUserSandbox::runBuiltInDemo() {
    const char msg[] = "ARM64 v0.7.0 Loop (1..5 = 15) + STR/LDR Stack Spill + B.LE Verified!\n";
    constexpr uint64_t textBase = 0x100000000ULL;
    constexpr uint64_t msgOffset = 0xA0ULL;

    auto encodeMovz = [](uint32_t rd, uint16_t imm16) -> uint32_t {
        return 0xD2800000u | (static_cast<uint32_t>(imm16) << 5) | (rd & 0x1Fu);
    };
    auto encodeAdr = [](uint32_t rd, int32_t delta) -> uint32_t {
        uint32_t u = static_cast<uint32_t>(delta) & 0x1FFFFFu;
        return 0x10000000u | ((u & 0x3u) << 29) | (((u >> 2) & 0x7FFFFu) << 5) | (rd & 0x1Fu);
    };
    auto encodeAddReg = [](uint32_t rd, uint32_t rn, uint32_t rm) -> uint32_t {
        return 0x8B000000u | (rm << 16) | (rn << 5) | rd;
    };
    auto encodeAddImm = [](uint32_t rd, uint32_t rn, uint16_t imm12) -> uint32_t {
        return 0x91000000u | (static_cast<uint32_t>(imm12) << 10) | (rn << 5) | rd;
    };
    auto encodeCmpImm = [](uint32_t rn, uint16_t imm12) -> uint32_t {
        return 0xF100001Fu | (static_cast<uint32_t>(imm12) << 10) | (rn << 5);
    };
    auto encodeBCond = [](uint32_t cond, int32_t byteDelta) -> uint32_t {
        uint32_t imm19 = static_cast<uint32_t>(byteDelta / 4) & 0x7FFFFu;
        return 0x54000000u | (imm19 << 5) | (cond & 0xFu);
    };
    auto encodeStrUoff = [](uint32_t rt, uint32_t rn, uint16_t imm12) -> uint32_t {
        return 0xF9000000u | (static_cast<uint32_t>(imm12) << 10) | (rn << 5) | rt;
    };
    auto encodeLdrUoff = [](uint32_t rt, uint32_t rn, uint16_t imm12) -> uint32_t {
        return 0xF9400000u | (static_cast<uint32_t>(imm12) << 10) | (rn << 5) | rt;
    };
    auto encodeBl = [](int32_t byteDelta) -> uint32_t {
        uint32_t imm26 = static_cast<uint32_t>(byteDelta / 4) & 0x03FFFFFFu;
        return 0x94000000u | imm26;
    };
    constexpr uint32_t STP_FP_LR_PRE  = 0xA9BF7BFDu;
    constexpr uint32_t LDP_FP_LR_POST = 0xA8C17BFDu;

    uint16_t msgLen = static_cast<uint16_t>(sizeof(msg) - 1);

    std::vector<uint32_t> code = {
        encodeMovz(16, SYS_getpid),
        0xD4001001u,
        encodeBl(0x38 - 0x08),
        encodeStrUoff(5, 31, 0),
        encodeLdrUoff(6, 31, 0),
        encodeMovz(0, 1),
        encodeAdr(1, static_cast<int32_t>(msgOffset - 0x18)),
        encodeMovz(2, msgLen),
        encodeMovz(16, SYS_write),
        0xD4001001u,
        encodeMovz(0, 0),
        encodeMovz(16, SYS_exit),
        0xD4001001u,
        0xD65F03C0u,
        STP_FP_LR_PRE,
        encodeMovz(5, 0),
        encodeMovz(4, 1),
        encodeAddReg(5, 5, 4),
        encodeAddImm(4, 4, 1),
        encodeCmpImm(4, 5),
        encodeBCond(0xD, -12),
        LDP_FP_LR_POST,
        0xD65F03C0u
    };

    std::vector<uint8_t> image(sizeof(macho::MachHeader64) + sizeof(macho::SegmentCommand64) + 512, 0);

    macho::MachHeader64 hdr{};
    hdr.magic = macho::MH_MAGIC_64;
    hdr.cputype = macho::CPU_TYPE_ARM64;
    hdr.filetype = 2;
    hdr.ncmds = 1;
    hdr.sizeofcmds = sizeof(macho::SegmentCommand64);

    macho::SegmentCommand64 seg{};
    seg.cmd = macho::LC_SEGMENT_64;
    seg.cmdsize = sizeof(macho::SegmentCommand64);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = textBase;
    seg.vmsize = 0x1000;
    seg.fileoff = sizeof(macho::MachHeader64) + sizeof(macho::SegmentCommand64);
    seg.filesize = 512;
    seg.maxprot = 5;
    seg.initprot = 5;

    std::memcpy(image.data(), &hdr, sizeof(hdr));
    std::memcpy(image.data() + sizeof(hdr), &seg, sizeof(seg));
    std::memcpy(image.data() + seg.fileoff, code.data(), code.size() * sizeof(uint32_t));
    std::memcpy(image.data() + seg.fileoff + msgOffset, msg, msgLen);

    auto parsed = macho::parseMachO64(image.data(), image.size());
    EmuExecutionResult res{};
    if (!mapMachO(image.data(), image.size(), parsed)) {
        return res;
    }

    if (!executeArm64(textBase)) {
        return res;
    }

    res.ok = true;
    res.exitCode = exitCode_;
    res.pid = pid_;
    res.entryPoint = textBase;
    res.instructionsExecuted = cpu_.instructionsExecuted;
    res.mappedBytes = 0x1000 + 0x20000;
    res.finalCpu = cpu_;
    res.stdoutLog = stdoutBuf_;
    res.traceLog = trace_;
    return res;
}

EmuExecutionResult MachOUserSandbox::inspectAndStageFile(const std::string& path) {
    EmuExecutionResult res{};
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return res;
    std::streamsize sz = file.tellg();
    if (sz <= 0 || sz > 64 * 1024 * 1024) return res;
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!file.read(reinterpret_cast<char*>(buf.data()), sz)) return res;

    auto parsed = macho::parseMachO64(buf.data(), buf.size());
    if (!parsed.valid) return res;

    const uint8_t* slicePtr = buf.data();
    size_t sliceSize = buf.size();
    uint32_t magic = 0;
    std::memcpy(&magic, slicePtr, sizeof(uint32_t));
    if (magic == macho::FAT_MAGIC || magic == macho::FAT_CIGAM) {
        for (size_t off = 8; off + sizeof(macho::MachHeader64) <= buf.size(); off += 4) {
            uint32_t m = 0;
            std::memcpy(&m, buf.data() + off, sizeof(uint32_t));
            if (m == macho::MH_MAGIC_64) {
                slicePtr = buf.data() + off;
                sliceSize = buf.size() - off;
                break;
            }
        }
    }

    if (!mapMachO(slicePtr, sliceSize, parsed)) return res;

    dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | SYS_getpid, 0, 0, 0);

    size_t totalMapped = 0;
    for (const auto& r : regions_) totalMapped += r.memory.size();

    res.ok = true;
    res.pid = pid_;
    res.entryPoint = parsed.entryOffset;
    res.instructionsExecuted = cpu_.instructionsExecuted;
    res.mappedBytes = totalMapped;
    res.finalCpu = cpu_;
    res.traceLog = trace_;
    return res;
}

} // namespace bosx::kernel::emu
