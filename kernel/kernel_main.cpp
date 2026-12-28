// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include <stdint.h>
#include <stddef.h>

namespace {
volatile uint16_t* const VGA_BUFFER = reinterpret_cast<uint16_t*>(0xB8000);
constexpr uint8_t VGA_COLOR = 0x1F;
constexpr uint16_t COM1_PORT = 0x3F8;

inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    asm volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

void serialInit() {
    outb(COM1_PORT + 1, 0x00);
    outb(COM1_PORT + 3, 0x80);
    outb(COM1_PORT + 0, 0x03);
    outb(COM1_PORT + 1, 0x00);
    outb(COM1_PORT + 3, 0x03);
    outb(COM1_PORT + 2, 0xC7);
    outb(COM1_PORT + 4, 0x0B);
}

void serialWriteChar(char c) {
    while ((inb(COM1_PORT + 5) & 0x20) == 0) {}
    outb(COM1_PORT, static_cast<uint8_t>(c));
}

void serialWrite(const char* str) {
    for (size_t i = 0; str[i] != '\0'; ++i) {
        if (str[i] == '\n') serialWriteChar('\r');
        serialWriteChar(str[i]);
    }
}

void vgaWrite(const char* str) {
    for (size_t i = 0; str[i] != '\0'; ++i) {
        VGA_BUFFER[i] = (static_cast<uint16_t>(VGA_COLOR) << 8) | static_cast<uint8_t>(str[i]);
    }
}
} // namespace

extern "C" void kernel_main(uint32_t magic, uint32_t /*mb_addr*/) {
    serialInit();
    if (magic == 0x36D76289u) {
        const char* msg = "BriansSoftwareOSX Kernel v1.0.0 (AGPL-3.0-or-later) - Mach/BSD IPC & COM1 Ready\n";
        vgaWrite("BriansSoftwareOSX Kernel v1.0.0 (AGPL-3.0-or-later) - Mach/BSD IPC Ready");
        serialWrite(msg);
    } else {
        vgaWrite("BriansSoftwareOSX Kernel: Invalid Multiboot2 Magic");
        serialWrite("BriansSoftwareOSX Kernel: Invalid Multiboot2 Magic\n");
    }
}
