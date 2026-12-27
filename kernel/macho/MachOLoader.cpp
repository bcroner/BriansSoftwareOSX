// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOLoader.hpp"
#include <cstring>

namespace bosx::kernel::macho {

ParsedMachO parseMachO64(const uint8_t* buffer, size_t size) {
    ParsedMachO result{};
    if (!buffer || size < sizeof(MachHeader64)) {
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

    size_t offset = sizeof(MachHeader64);
    for (uint32_t i = 0; i < header.ncmds; ++i) {
        if (offset + sizeof(LoadCommand) > size) break;
        LoadCommand lc{};
        std::memcpy(&lc, buffer + offset, sizeof(LoadCommand));
        if (lc.cmdsize < sizeof(LoadCommand) || offset + lc.cmdsize > size) break;

        if (lc.cmd == LC_SEGMENT_64 && lc.cmdsize >= sizeof(SegmentCommand64)) {
            result.segmentCount++;
        } else if (lc.cmd == LC_MAIN && lc.cmdsize >= sizeof(EntryPointCommand)) {
            EntryPointCommand ep{};
            std::memcpy(&ep, buffer + offset, sizeof(EntryPointCommand));
            result.entryOffset = ep.entryoff;
        }
        offset += lc.cmdsize;
    }

    return result;
}

} // namespace bosx::kernel::macho
