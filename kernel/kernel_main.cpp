// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include <stddef.h>
#include <stdint.h>

#include "../frameworks/Foundation/include/BSVersion.hpp"
#include "ipc/KernelIPC.hpp"

// GCC may call these even in freestanding code.
extern "C" void* memset(void* d, int v, size_t n) {
    auto* p = static_cast<volatile uint8_t*>(d);
    while (n--) *p++ = static_cast<uint8_t>(v);
    return d;
}
extern "C" void* memcpy(void* d, const void* s, size_t n) {
    auto* p = static_cast<volatile uint8_t*>(d);
    auto* q = static_cast<const uint8_t*>(s);
    while (n--) *p++ = *q++;
    return d;
}

extern "C" uint8_t interrupt_stubs[];
extern "C" uint8_t kernel_start[], kernel_end[];

namespace {
using namespace bosx::kernel::freestanding;

inline void outb(uint16_t port, uint8_t val) { asm volatile("outb %0, %1" : : "a"(val), "Nd"(port)); }
inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    asm volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

// ---- Console: VGA text plus COM1 ---------------------------------------------------
volatile uint16_t* const VGA = reinterpret_cast<uint16_t*>(0xB8000);
constexpr uint16_t VGA_ATTR = 0x1F00;
constexpr size_t COLS = 80, ROWS = 25;
constexpr uint16_t COM1 = 0x3F8;
size_t cursor = 0;

void serialInit() {
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x03);  // 38400 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

void serialPut(char c) {
    // Give up on a missing UART instead of hanging the boot.
    for (uint32_t spin = 0; spin < 1000000 && !(inb(COM1 + 5) & 0x20); ++spin) {}
    outb(COM1, static_cast<uint8_t>(c));
}

void vgaClear() {
    for (size_t i = 0; i < COLS * ROWS; ++i) VGA[i] = VGA_ATTR | ' ';
    cursor = 0;
}

void put(char c) {
    if (c == '\n') serialPut('\r');
    serialPut(c);
    if (c == '\b') serialPut(' '), serialPut('\b');

    if (c == '\n') cursor += COLS - cursor % COLS;
    else if (c == '\b') { if (cursor) VGA[--cursor] = VGA_ATTR | ' '; }
    else VGA[cursor++] = static_cast<uint16_t>(VGA_ATTR | static_cast<uint8_t>(c));
    if (cursor >= COLS * ROWS) {
        for (size_t i = 0; i < COLS * (ROWS - 1); ++i) VGA[i] = VGA[i + COLS];
        for (size_t i = COLS * (ROWS - 1); i < COLS * ROWS; ++i) VGA[i] = VGA_ATTR | ' ';
        cursor -= COLS;
    }
    outb(0x3D4, 0x0F); outb(0x3D5, static_cast<uint8_t>(cursor));
    outb(0x3D4, 0x0E); outb(0x3D5, static_cast<uint8_t>(cursor >> 8));
}

void print(const char* s) { while (*s) put(*s++); }

void printDec(uint32_t v) {
    char b[11];
    size_t i = sizeof(b);
    b[--i] = '\0';
    do { b[--i] = static_cast<char>('0' + v % 10); v /= 10; } while (v);
    print(b + i);
}

void printHex(uint32_t v) {
    print("0x");
    for (int s = 28; s >= 0; s -= 4) put("0123456789abcdef"[(v >> s) & 0xF]);
}

[[noreturn]] void halt() {
    for (;;) asm volatile("cli; hlt");
}

// ---- Interrupts --------------------------------------------------------------------
struct Frame {
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t vector, error;
    uint32_t eip, cs, eflags;
};

struct __attribute__((packed)) Gate {
    uint16_t lo, selector;
    uint8_t zero, type;
    uint16_t hi;
};
Gate idt[48];

constexpr uint32_t TIMER_HZ = 100;
volatile uint32_t ticks = 0;
volatile uint32_t breakpoints = 0;

// Single producer (IRQs) and single consumer (the console loop).
volatile char input[128];
volatile uint32_t inputHead = 0, inputTail = 0;

void pushInput(char c) {
    const uint32_t next = (inputHead + 1) % sizeof(input);
    if (next == inputTail) return;
    input[inputHead] = c;
    inputHead = next;
}

void keyboardIrq() {
    static const char normal[] = "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static const char shifted[] = "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
    static bool shift = false;
    const uint8_t code = inb(0x60);
    if (code == 0x2A || code == 0x36) { shift = true; return; }
    if (code == 0xAA || code == 0xB6) { shift = false; return; }
    if (code >= sizeof(normal) - 1) return;  // releases and keys without a character
    const char c = shift ? shifted[code] : normal[code];
    if (c && c != '\033') pushInput(c);
}

void interruptsInit() {
    for (uint32_t i = 0; i < 48; ++i) {
        const uint32_t addr = reinterpret_cast<uint32_t>(interrupt_stubs) + i * 16;
        idt[i] = {static_cast<uint16_t>(addr), 0x08, 0, 0x8E, static_cast<uint16_t>(addr >> 16)};
    }
    struct __attribute__((packed)) { uint16_t limit; uint32_t base; } ptr{sizeof(idt) - 1, reinterpret_cast<uint32_t>(idt)};
    asm volatile("lidt %0" : : "m"(ptr));

    // Move the PICs to vectors 32-47, away from the CPU exceptions; unmask timer and keyboard.
    outb(0x20, 0x11); outb(0xA0, 0x11);
    outb(0x21, 32);   outb(0xA1, 40);
    outb(0x21, 4);    outb(0xA1, 2);
    outb(0x21, 1);    outb(0xA1, 1);
    outb(0x21, 0xFC); outb(0xA1, 0xFF);

    constexpr uint32_t divisor = 1193182 / TIMER_HZ;
    outb(0x43, 0x36);
    outb(0x40, divisor & 0xFF);
    outb(0x40, divisor >> 8);
}

// ---- Multiboot2 --------------------------------------------------------------------
uint32_t usableKiB = 0;

void parseMultiboot(uint32_t info) {
    const uint32_t total = *reinterpret_cast<const uint32_t*>(info);
    for (uint32_t off = 8; off + 8 <= total;) {
        const auto* tag = reinterpret_cast<const uint32_t*>(info + off);
        const uint32_t type = tag[0], size = tag[1];
        if (type == 0 || size < 8 || size > total - off) break;
        if (type == 2) {
            print("Boot loader: ");
            print(reinterpret_cast<const char*>(tag + 2));
            print("\n");
        } else if (type == 6 && size >= 16 && tag[2] >= 24) {
            for (uint32_t e = 16; e + tag[2] <= size; e += tag[2]) {
                const auto* entry = reinterpret_cast<const uint32_t*>(info + off + e);
                const uint64_t length = (static_cast<uint64_t>(entry[3]) << 32) | entry[2];
                if (entry[4] == 1) usableKiB += static_cast<uint32_t>(length >> 10);
            }
        }
        off += (size + 7) & ~7u;
    }
}

// ---- Console commands --------------------------------------------------------------
PortTable ports;

bool runIpcTest() {
    const char* failed = selfTest(ports);
    print("Mach IPC self-test: ");
    print(failed ? "FAIL (" : "PASS");
    if (failed) { print(failed); print(")"); }
    print("\n");
    return !failed;
}

void printMemory() {
    print("Memory: ");
    printDec(usableKiB / 1024);
    print(" MiB usable, kernel ");
    printDec(static_cast<uint32_t>(kernel_end - kernel_start) / 1024);
    print(" KiB at ");
    printHex(reinterpret_cast<uint32_t>(kernel_start));
    print("\n");
}

bool equals(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

void runCommand(const char* cmd) {
    if (equals(cmd, "")) return;
    if (equals(cmd, "help")) print("Commands: help version mem uptime ipc clear reboot halt\n");
    else if (equals(cmd, "version")) print("BriansSoftwareOSX Kernel v" BOSX_VERSION "\n");
    else if (equals(cmd, "mem")) printMemory();
    else if (equals(cmd, "uptime")) { print("Up "); printDec(ticks / TIMER_HZ); print(" s\n"); }
    else if (equals(cmd, "ipc")) runIpcTest();
    else if (equals(cmd, "clear")) vgaClear();
    else if (equals(cmd, "halt")) { print("Halted.\n"); halt(); }
    else if (equals(cmd, "reboot")) {
        print("Rebooting.\n");
        for (uint32_t i = 0; i < 100000 && (inb(0x64) & 2); ++i) {}
        outb(0x64, 0xFE);
        halt();
    } else { print("Unknown command: "); print(cmd); print(" (try help)\n"); }
}

[[noreturn]] void consoleLoop() {
    char line[64];
    size_t len = 0;
    print("bosx-kernel> ");
    for (;;) {
        // sti takes effect after hlt starts, so an IRQ between the check and hlt is not lost.
        asm volatile("cli");
        if (inputHead == inputTail) { asm volatile("sti; hlt"); continue; }
        asm volatile("sti");
        const char c = input[inputTail];
        inputTail = (inputTail + 1) % sizeof(input);
        if (c == '\n' || c == '\r') {
            put('\n');
            line[len] = '\0';
            len = 0;
            runCommand(line);
            print("bosx-kernel> ");
        } else if (c == '\b' || c == 127) {
            if (len) { --len; put('\b'); }
        } else if (c >= ' ' && c < 127 && len + 1 < sizeof(line)) {
            line[len++] = c;
            put(c);
        }
    }
}
} // namespace

extern "C" void interrupt_dispatch(Frame* f) {
    if (f->vector == 32) {
        ticks = ticks + 1;
        // COM1 input is polled here; at 38400 baud a tick brings at most 39 characters.
        for (int i = 0; i < 64 && (inb(COM1 + 5) & 0x01) && inb(COM1 + 5) != 0xFF; ++i) pushInput(static_cast<char>(inb(COM1)));
        outb(0x20, 0x20);
        return;
    }
    if (f->vector == 33) {
        keyboardIrq();
        outb(0x20, 0x20);
        return;
    }
    if (f->vector > 33) {  // everything else is masked, so this is a spurious IRQ
        if (f->vector >= 40 && f->vector != 47) outb(0xA0, 0x20);
        if (f->vector != 39) outb(0x20, 0x20);
        return;
    }
    if (f->vector == 3) {
        breakpoints = breakpoints + 1;
        return;
    }
    uint32_t cr2;
    asm volatile("mov %%cr2, %0" : "=r"(cr2));
    print("\nKERNEL PANIC: CPU exception ");
    printDec(f->vector);
    print(" error "); printHex(f->error);
    print(" eip "); printHex(f->eip);
    print(" cr2 "); printHex(cr2);
    print("\n");
    halt();
}

extern "C" void kernel_main(uint32_t magic, uint32_t info) {
    serialInit();
    vgaClear();
    if (magic != 0x36D76289u) {
        print("BriansSoftwareOSX Kernel: Invalid Multiboot2 Magic\n");
        return;
    }
    print("BriansSoftwareOSX Kernel v" BOSX_VERSION " (AGPL-3.0-or-later)\n");
    parseMultiboot(info);
    printMemory();

    interruptsInit();
    asm volatile("int3");
    print(breakpoints == 1 ? "Interrupts: OK\n" : "Interrupts: FAIL\n");

    asm volatile("sti");
    const uint32_t start = ticks;
    while (ticks - start < 5) asm volatile("hlt");
    print("Timer: OK (100 Hz)\n");

    const bool ipcOk = runIpcTest();
    print(ipcOk && breakpoints == 1 ? "Kernel ready. Type help.\n" : "Kernel started with failures.\n");
    consoleLoop();
}
