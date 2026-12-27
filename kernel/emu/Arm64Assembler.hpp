// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace bosx::kernel::emu {

struct AssembleResult {
    bool ok = false;
    std::vector<uint32_t> machineCode;
    std::string errorMessage;
};

AssembleResult assembleArm64Text(const std::string& source);

} // namespace bosx::kernel::emu
