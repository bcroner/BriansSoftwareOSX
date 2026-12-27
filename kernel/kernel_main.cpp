// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include <stdint.h>
#include <stddef.h>

namespace {
volatile uint16_t* const VGA_BUFFER = reinterpret_cast<uint16_t*>(0xB8000);
constexpr uint8_t VGA_COLOR = 0x1F;

void vgaWrite(const char* str) {
    for (size_t i = 0; str[i] != '\0'; ++i) {
        VGA_BUFFER[i] = (static_cast<uint16_t>(VGA_COLOR) << 8) | static_cast<uint8_t>(str[i]);
    }
}
} // namespace

extern "C" void kernel_main(uint32_t magic, uint32_t /*mb_addr*/) {
    if (magic == 0x36D76289u) {
        vgaWrite("BriansSoftwareOSX Kernel v0.5.0 (AGPL-3.0-or-later) - Mach/BSD IPC Ready");
    } else {
        vgaWrite("BriansSoftwareOSX Kernel: Invalid Multiboot2 Magic");
    }
}
