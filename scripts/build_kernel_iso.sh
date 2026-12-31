#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Builds the bare-metal kernel and a bootable ISO.
# Linux uses the system toolchain; macOS uses Homebrew's x86_64-elf one.
set -euo pipefail
cd "$(dirname "$0")/.."

if [ "$(uname -s)" = "Linux" ]; then
  AS_BIN="${AS_BIN:-as}"; CXX_BIN="${CXX_BIN:-g++}"; LD_BIN="${LD_BIN:-ld}"
else
  AS_BIN="${AS_BIN:-x86_64-elf-as}"; CXX_BIN="${CXX_BIN:-x86_64-elf-g++}"; LD_BIN="${LD_BIN:-x86_64-elf-ld}"
fi
MKRESCUE_BIN="$(command -v x86_64-elf-grub-mkrescue || command -v i686-elf-grub-mkrescue || command -v grub-mkrescue || true)"

missing=()
for tool in "$AS_BIN" "$CXX_BIN" "$LD_BIN" xorriso mformat; do
  command -v "$tool" >/dev/null 2>&1 || missing+=("$tool")
done
[ -n "$MKRESCUE_BIN" ] || missing+=("grub-mkrescue")
if [ "${#missing[@]}" -gt 0 ]; then
  echo "Missing tools: ${missing[*]}" >&2
  echo "  macOS:  brew install x86_64-elf-gcc x86_64-elf-grub xorriso mtools qemu" >&2
  echo "  Ubuntu: sudo apt-get install g++-multilib binutils grub-pc-bin xorriso mtools qemu-system-x86" >&2
  exit 1
fi

VERSION="$(sed -n 's/^#define BOSX_VERSION "\(.*\)"/\1/p' frameworks/Foundation/include/BSVersion.hpp)"
mkdir -p build/isodir/boot/grub

"$AS_BIN" --32 kernel/arch/x86_64/boot.S -o build/boot.o
"$CXX_BIN" -m32 -std=c++20 -ffreestanding -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
  -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -fno-threadsafe-statics \
  -fno-tree-loop-distribute-patterns -mno-sse -mno-mmx -mno-80387 \
  -c kernel/kernel_main.cpp -o build/kernel_main.o
"$LD_BIN" -m elf_i386 -T kernel/arch/x86_64/linker.ld -o build/bosx-kernel.elf build/boot.o build/kernel_main.o

cp build/bosx-kernel.elf build/isodir/boot/bosx-kernel.elf
cat > build/isodir/boot/grub/grub.cfg <<GRUBEOF
set timeout=0
set default=0

menuentry "BriansSoftwareOSX Kernel v${VERSION} (AGPL-3.0-or-later)" {
    multiboot2 /boot/bosx-kernel.elf
    boot
}
GRUBEOF

"$MKRESCUE_BIN" -o build/bosx-kernel.iso build/isodir
echo "Built bootable ISO: build/bosx-kernel.iso"
echo "Run in QEMU: qemu-system-x86_64 -cdrom build/bosx-kernel.iso -serial stdio"
