// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOLoader.hpp"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace bosx::kernel::macho {

namespace {
uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

std::string cpuTypeToString(uint32_t cputype) {
    if (cputype == CPU_TYPE_ARM64) return "arm64";
    if (cputype == CPU_TYPE_X86_64) return "x86_64";
    return "unknown";
}

ParsedMachO parseThinSlice(const uint8_t* buffer, size_t size) {
    ParsedMachO result{};
    if (size < sizeof(MachHeader64)) return result;

    MachHeader64 header{};
    std::memcpy(&header, buffer, sizeof(MachHeader64));
    if (header.magic != MH_MAGIC_64) {
        return result;
    }

    if (header.sizeofcmds > size - sizeof(MachHeader64)) {
        return result;
    }

    result.valid = true;
    result.sliceSize = size;
    result.cputype = header.cputype;
    result.filetype = header.filetype;
    result.archName = cpuTypeToString(header.cputype);

    uint64_t textVmaddr = 0;
    const size_t cmdsEnd = sizeof(MachHeader64) + header.sizeofcmds;
    size_t offset = sizeof(MachHeader64);
    for (uint32_t i = 0; i < header.ncmds; ++i) {
        if (offset + sizeof(LoadCommand) > cmdsEnd) break;
        LoadCommand lc{};
        std::memcpy(&lc, buffer + offset, sizeof(LoadCommand));
        if (lc.cmdsize < sizeof(LoadCommand) || offset + lc.cmdsize > cmdsEnd) break;

        if (lc.cmd == LC_SEGMENT_64 && lc.cmdsize >= sizeof(SegmentCommand64)) {
            SegmentCommand64 seg{};
            std::memcpy(&seg, buffer + offset, sizeof(SegmentCommand64));
            result.segmentCount++;

            char nameBuf[17] = {0};
            std::memcpy(nameBuf, seg.segname, 16);
            result.segments.push_back({
                std::string(nameBuf),
                seg.vmaddr,
                seg.vmsize,
                seg.nsects
            });
            if (std::string(nameBuf) == "__TEXT") textVmaddr = seg.vmaddr;
        } else if (lc.cmd == LC_MAIN && lc.cmdsize >= sizeof(EntryPointCommand)) {
            EntryPointCommand ep{};
            std::memcpy(&ep, buffer + offset, sizeof(EntryPointCommand));
            result.entryOffset = ep.entryoff;
            result.hasEntry = true;
        } else if (lc.cmd == LC_UNIXTHREAD && header.cputype == CPU_TYPE_ARM64) {
            // struct { cmd, cmdsize, flavor, count, x0..x28, fp, lr, sp, pc, cpsr, pad }
            constexpr size_t pcOffset = 16 + 32 * sizeof(uint64_t);
            uint32_t flavor = 0;
            if (lc.cmdsize >= pcOffset + sizeof(uint64_t)) {
                std::memcpy(&flavor, buffer + offset + 8, sizeof(flavor));
                if (flavor == ARM_THREAD_STATE64) {
                    std::memcpy(&result.entryVaddr, buffer + offset + pcOffset, sizeof(uint64_t));
                    result.hasEntry = true;
                    result.entryIsUnixThread = true;
                }
            }
        } else if (lc.cmd == LC_LOAD_DYLIB && lc.cmdsize >= sizeof(DylibCommand)) {
            DylibCommand dl{};
            std::memcpy(&dl, buffer + offset, sizeof(DylibCommand));
            if (dl.nameOffset < lc.cmdsize) {
                const char* strStart = reinterpret_cast<const char*>(buffer + offset + dl.nameOffset);
                size_t maxLen = lc.cmdsize - dl.nameOffset;
                size_t len = 0;
                while (len < maxLen && strStart[len] != '\0') ++len;
                result.dylibs.emplace_back(strStart, len);
            }
        }
        offset += lc.cmdsize;
    }

    if (result.hasEntry && !result.entryIsUnixThread) {
        result.entryVaddr = textVmaddr + result.entryOffset;
    }
    return result;
}
} // namespace

ParsedMachO parseMachO64(const uint8_t* buffer, size_t size) {
    if (!buffer || size < sizeof(uint32_t) * 2) return {};

    uint32_t magic = 0;
    std::memcpy(&magic, buffer, sizeof(uint32_t));
    if (magic != FAT_MAGIC && magic != FAT_CIGAM) return parseThinSlice(buffer, size);

    // Universal binary: prefer arm64, then x86_64, then whatever parses first.
    // Slices are parsed as thin images, so a universal header nested in a slice is rejected.
    uint32_t nfat = readBE32(buffer + 4);
    if (nfat > 16 || 8 + static_cast<size_t>(nfat) * 20 > size) return {};

    ParsedMachO best{};
    int bestRank = 0;
    for (uint32_t i = 0; i < nfat; ++i) {
        const uint8_t* arch = buffer + 8 + i * 20;
        size_t off = readBE32(arch + 8);
        size_t len = readBE32(arch + 12);
        if (off >= size || len > size - off) continue;
        ParsedMachO slice = parseThinSlice(buffer + off, len);
        if (!slice.valid) continue;
        int rank = slice.cputype == CPU_TYPE_ARM64 ? 3 : slice.cputype == CPU_TYPE_X86_64 ? 2 : 1;
        if (rank > bestRank) {
            slice.isUniversalFat = true;
            slice.sliceOffset = off;
            best = std::move(slice);
            bestRank = rank;
        }
    }
    return best;
}

bool readImageFile(const std::string& path, std::vector<uint8_t>& out) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    std::streamoff sz = file.tellg();
    if (sz <= 0 || static_cast<uint64_t>(sz) > MAX_IMAGE_BYTES) return false;
    file.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return static_cast<bool>(file.read(reinterpret_cast<char*>(out.data()), sz));
}

ParsedMachO parseMachO64File(const std::string& path) {
    std::vector<uint8_t> buf;
    if (!readImageFile(path, buf)) return {};
    return parseMachO64(buf.data(), buf.size());
}

} // namespace bosx::kernel::macho
