// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOLoader.hpp"
#include <cstring>
#include <fstream>
#include <algorithm>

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
} // namespace

ParsedMachO parseMachO64(const uint8_t* buffer, size_t size) {
    ParsedMachO result{};
    if (!buffer || size < sizeof(MachHeader64)) {
        return result;
    }

    uint32_t magic = 0;
    std::memcpy(&magic, buffer, sizeof(uint32_t));

    // Handle Universal Fat binaries by selecting the first valid 64-bit slice (preferring arm64/x86_64)
    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        if (size < 8) return result;
        uint32_t nfat = readBE32(buffer + 4);
        if (nfat > 16 || 8 + static_cast<size_t>(nfat) * 20 > size) return result;

        size_t chosenOffset = 0;
        size_t chosenSize = 0;
        for (uint32_t i = 0; i < nfat; ++i) {
            const uint8_t* archPtr = buffer + 8 + i * 20;
            uint32_t cpu = readBE32(archPtr);
            uint32_t off = readBE32(archPtr + 8);
            uint32_t sz  = readBE32(archPtr + 12);
            if (static_cast<size_t>(off) + static_cast<size_t>(sz) <= size) {
                if (chosenOffset == 0 || cpu == CPU_TYPE_ARM64 || cpu == CPU_TYPE_X86_64) {
                    chosenOffset = off;
                    chosenSize = sz;
                    if (cpu == CPU_TYPE_ARM64) break;
                }
            }
        }
        if (chosenOffset > 0 && chosenSize >= sizeof(MachHeader64)) {
            auto sub = parseMachO64(buffer + chosenOffset, chosenSize);
            sub.isUniversalFat = true;
            return sub;
        }
        return result;
    }

    MachHeader64 header{};
    std::memcpy(&header, buffer, sizeof(MachHeader64));
    if (header.magic != MH_MAGIC_64) {
        return result;
    }

    if (sizeof(MachHeader64) + header.sizeofcmds > size) {
        return result;
    }

    result.valid = true;
    result.cputype = header.cputype;
    result.filetype = header.filetype;
    result.archName = cpuTypeToString(header.cputype);

    size_t offset = sizeof(MachHeader64);
    for (uint32_t i = 0; i < header.ncmds; ++i) {
        if (offset + sizeof(LoadCommand) > size) break;
        LoadCommand lc{};
        std::memcpy(&lc, buffer + offset, sizeof(LoadCommand));
        if (lc.cmdsize < sizeof(LoadCommand) || offset + lc.cmdsize > size) break;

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
        } else if (lc.cmd == LC_MAIN && lc.cmdsize >= sizeof(EntryPointCommand)) {
            EntryPointCommand ep{};
            std::memcpy(&ep, buffer + offset, sizeof(EntryPointCommand));
            result.entryOffset = ep.entryoff;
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

    return result;
}

ParsedMachO parseMachO64File(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    std::streamsize sz = file.tellg();
    if (sz <= 0 || sz > 64 * 1024 * 1024) return {};
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!file.read(reinterpret_cast<char*>(buf.data()), sz)) return {};
    return parseMachO64(buf.data(), buf.size());
}

} // namespace bosx::kernel::macho
