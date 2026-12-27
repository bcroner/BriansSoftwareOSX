// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOEmulator.hpp"
#include <cstring>
#include <cstdio>
#include <fstream>
#include <algorithm>

namespace bosx::kernel::emu {

bool MachOUserSandbox::mapMachO(const uint8_t* buffer, size_t size, const macho::ParsedMachO& parsed) {
    regions_.clear();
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

            // Cap simulated backing buffer per segment to 4 MiB for safe user-space sandboxing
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

    return !regions_.empty();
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

EmuExecutionResult MachOUserSandbox::runBuiltInDemo() {
    const char msg[] = "Hello from BriansSoftwareOSX v0.4.0 Clean-Room Mach-O User Sandbox!\n";
    constexpr uint64_t textBase = 0x100000000ULL;
    constexpr uint64_t msgOffset = 0x100ULL;

    std::vector<uint8_t> image(sizeof(macho::MachHeader64) + sizeof(macho::SegmentCommand64) + 512, 0);

    macho::MachHeader64 hdr{};
    hdr.magic = macho::MH_MAGIC_64;
    hdr.cputype = macho::CPU_TYPE_ARM64;
    hdr.filetype = 2; // MH_EXECUTE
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
    std::memcpy(image.data() + seg.fileoff + msgOffset, msg, sizeof(msg) - 1);

    auto parsed = macho::parseMachO64(image.data(), image.size());
    EmuExecutionResult res{};
    if (!mapMachO(image.data(), image.size(), parsed)) {
        return res;
    }

    dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | SYS_getpid, 0, 0, 0);
    dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | SYS_write, 1, textBase + msgOffset, sizeof(msg) - 1);
    dispatchSyscall(DARWIN_SYSCALL_CLASS_UNIX | SYS_exit, 0, 0, 0);

    res.ok = true;
    res.exitCode = exitCode_;
    res.pid = pid_;
    res.entryPoint = textBase;
    res.mappedBytes = 0x1000;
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

    // If Universal FAT, slice down to the first 64-bit Mach-O header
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
    res.mappedBytes = totalMapped;
    res.traceLog = trace_;
    return res;
}

} // namespace bosx::kernel::emu
