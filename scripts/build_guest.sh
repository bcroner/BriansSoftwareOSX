#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds samples/guest/guest.c into an arm64 Mach-O the sandbox can run.
# Uses Apple clang on macOS, or clang plus LLVM's Mach-O linker elsewhere.
set -euo pipefail
cd "$(dirname "$0")/.."
OUT="${1:-build/guest.macho}"
mkdir -p "$(dirname "$OUT")"
# The sandbox has no SIMD/FP registers, so keep the compiler on the integer ones.
CFLAGS=(-O2 -ffreestanding -fno-builtin -fno-stack-protector -mgeneral-regs-only -Wall -Wextra)

if [ "$(uname -s)" = "Darwin" ]; then
  clang -arch arm64 "${CFLAGS[@]}" -static -nostdlib -Wl,-e,_start samples/guest/guest.c -o "$OUT"
else
  LD=""
  for candidate in ld64.lld $(ls /usr/bin/ld64.lld-* 2>/dev/null || true); do
    if command -v "$candidate" >/dev/null 2>&1; then LD="$candidate"; break; fi
  done
  [ -n "$LD" ] || { echo "Missing ld64.lld. On Ubuntu run: sudo apt-get install clang lld" >&2; exit 1; }
  clang -target arm64-apple-macos12 "${CFLAGS[@]}" -c samples/guest/guest.c -o "$OUT.o"
  "$LD" -arch arm64 -platform_version macos 12 12 -e _start "$OUT.o" -o "$OUT"
  rm -f "$OUT.o"
fi
echo "Built $OUT"
