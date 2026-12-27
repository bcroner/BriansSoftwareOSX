#!/usr/bin/env bash
set -euo pipefail

mkdir -p build/isodir/boot/grub

AS_BIN="${AS_BIN:-x86_64-elf-as}"
CXX_BIN="${CXX_BIN:-x86_64-elf-g++}"
LD_BIN="${LD_BIN:-x86_64-elf-ld}"

if ! command -v "$CXX_BIN" >/dev/null 2>&1; then
  echo "Cross-compiler ($CXX_BIN) not found. Install via: brew install x86_64-elf-gcc grub xorriso qemu"
  exit 1
fi

"$AS_BIN" --32 kernel/arch/x86_64/boot.S -o build/boot.o
"$CXX_BIN" -m32 -ffreestanding -O2 -Wall -Wextra -fno-exceptions -fno-rtti -c kernel/kernel_main.cpp -o build/kernel_main.o
"$LD_BIN" -m elf_i386 -T kernel/arch/x86_64/linker.ld -o build/bosx-kernel.elf build/boot.o build/kernel_main.o

cp build/bosx-kernel.elf build/isodir/boot/bosx-kernel.elf
cat << 'GRUBEOF' > build/isodir/boot/grub/grub.cfg
set timeout=0
set default=0

menuentry "BriansSoftwareOSX Kernel v0.3.0 (AGPL-3.0-or-later)" {
    multiboot2 /boot/bosx-kernel.elf
    boot
}
GRUBEOF

grub-mkrescue -o build/bosx-kernel.iso build/isodir
echo "Built bootable ISO: build/bosx-kernel.iso"
echo "Run in QEMU: qemu-system-x86_64 -cdrom build/bosx-kernel.iso"
