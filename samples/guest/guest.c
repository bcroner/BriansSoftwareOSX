// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX
//
// A freestanding arm64 Mach-O program for the sandbox. It talks to the kernel with raw
// Darwin system calls, so it needs no dylibs. Build it with scripts/build_guest.sh, then
// type `run-macho build/guest.macho` in the desktop Terminal.

typedef unsigned long u64;
typedef long i64;

static i64 syscall3(u64 num, u64 a, u64 b, u64 c) {
    register u64 x16 __asm__("x16") = num;
    register u64 x0 __asm__("x0") = a;
    register u64 x1 __asm__("x1") = b;
    register u64 x2 __asm__("x2") = c;
    __asm__ volatile("svc #0x80\n\tcneg x0, x0, cs" : "+r"(x0) : "r"(x16), "r"(x1), "r"(x2) : "memory", "cc");
    return (i64)x0;  // negative errno on failure (Darwin reports failure in the carry flag)
}

static u64 length(const char* s) { u64 n = 0; while (s[n]) ++n; return n; }
static void print(const char* s) { syscall3(4, 1, (u64)s, length(s)); }

static void printNumber(u64 v) {
    char buf[24];
    int i = 23;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    print(buf + i);
}

static unsigned char composite[10001];
static unsigned table[64];

static u64 fib(u64 n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

static u64 fnv1a(const unsigned char* p, u64 n) {
    u64 h = 0xcbf29ce484222325UL;
    for (u64 i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3UL;
    return h;
}

__attribute__((used)) int guest_main(void) {
    print("Hello from an arm64 Mach-O guest!\n");

    u64 primes = 0;
    for (u64 i = 2; i <= 10000; ++i) {
        if (composite[i]) continue;
        ++primes;
        for (u64 j = i * i; j <= 10000; j += i) composite[j] = 1;
    }
    print("primes below 10000: "); printNumber(primes); print("\n");

    unsigned seed = 12345;
    for (int i = 0; i < 64; ++i) table[i] = seed = seed * 1103515245u + 12345u;
    for (int i = 1; i < 64; ++i)
        for (int j = i; j > 0 && table[j - 1] > table[j]; --j) {
            unsigned t = table[j]; table[j] = table[j - 1]; table[j - 1] = t;
        }
    int sorted = 1;
    for (int i = 1; i < 64; ++i) sorted &= table[i - 1] <= table[i];
    print("sorted: "); print(sorted ? "yes" : "no"); print("\n");
    print("table hash: "); printNumber(fnv1a((const unsigned char*)table, sizeof table)); print("\n");
    print("fib(20): "); printNumber(fib(20)); print("\n");

    print("bad descriptor gives errno "); printNumber((u64)-syscall3(4, 99, (u64)"x", 1)); print("\n");
    return primes == 1229 && sorted ? 0 : 1;
}

__attribute__((naked, used)) void start(void) {
    __asm__("bl _guest_main\n\tmov x16, #1\n\tsvc #0x80");
}
