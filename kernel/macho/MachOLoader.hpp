// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace bosx::kernel::macho {

constexpr uint32_t MH_MAGIC_64     = 0xFEEDFACFu;
constexpr uint32_t FAT_MAGIC       = 0xCAFEBABEu;
constexpr uint32_t FAT_CIGAM       = 0xBEBAFECAu;
constexpr uint32_t CPU_TYPE_X86_64 = 0x01000007u;
constexpr uint32_t CPU_TYPE_ARM64  = 0x0100000Cu;
constexpr uint32_t LC_SEGMENT_64   = 0x19u;
constexpr uint32_t LC_LOAD_DYLIB   = 0x0Cu;
constexpr uint32_t LC_MAIN         = 0x80000028u;
constexpr uint32_t LC_UNIXTHREAD   = 0x05u;
constexpr uint32_t MH_EXECUTE      = 0x02u;
constexpr uint32_t ARM_THREAD_STATE64 = 6u;
constexpr size_t   MAX_IMAGE_BYTES = 64u * 1024u * 1024u;

struct MachHeader64 {
    uint32_t magic;
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint32_t flags;
    uint32_t reserved;
};

struct LoadCommand {
    uint32_t cmd;
    uint32_t cmdsize;
};

struct SegmentCommand64 {
    uint32_t cmd;
    uint32_t cmdsize;
    char segname[16];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    uint32_t maxprot;
    uint32_t initprot;
    uint32_t nsects;
    uint32_t flags;
};

struct EntryPointCommand {
    uint32_t cmd;
    uint32_t cmdsize;
    uint64_t entryoff;
    uint64_t stacksize;
};

struct DylibCommand {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t nameOffset;
    uint32_t timestamp;
    uint32_t currentVersion;
    uint32_t compatibilityVersion;
};

struct MachOSegmentInfo {
    std::string name;
    uint64_t vmaddr = 0;
    uint64_t vmsize = 0;
    uint32_t nsects = 0;
};

struct ParsedMachO {
    bool valid = false;
    bool isUniversalFat = false;
    uint32_t cputype = 0;
    uint32_t filetype = 0;
    uint32_t segmentCount = 0;
    uint64_t entryOffset = 0;   // LC_MAIN: file offset of main() inside the slice
    uint64_t entryVaddr = 0;    // Guest address of the first instruction
    bool hasEntry = false;
    bool entryIsUnixThread = false;
    size_t sliceOffset = 0;     // Where this slice starts in the file (0 unless universal)
    size_t sliceSize = 0;
    std::string archName;
    std::vector<MachOSegmentInfo> segments;
    std::vector<std::string> dylibs;
};

ParsedMachO parseMachO64(const uint8_t* buffer, size_t size);
ParsedMachO parseMachO64File(const std::string& path);

// Reads a whole file, refusing empty files and anything above MAX_IMAGE_BYTES.
bool readImageFile(const std::string& path, std::vector<uint8_t>& out);

} // namespace bosx::kernel::macho
