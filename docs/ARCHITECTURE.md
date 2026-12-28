# Architecture

BriansSoftwareOSX is a clean-room, GNU AGPL-3.0-or-later desktop environment and kernel emulation suite written in C++20.

## Layers
- **Kernel & IPC (`kernel/`):** Multiboot2 x86_64 boot stub (`boot.S`, `kernel_main.cpp`), Mach port/message IPC (`MachIPC`), Mach-O 64-bit loader (`MachOLoader`), ARM64 assembler (`Arm64Assembler`), and user-space syscall sandbox (`MachOEmulator`).
- **Frameworks (`frameworks/`):** Clean-room `BSFoundation` and `BSAppKit` windowing abstractions.
- **Desktop Shell (`desktop/Shell/`):** SDL2 + Dear ImGui compositor featuring a global MenuBar, Dock, Finder, Terminal, TextEdit, Activity Monitor, and CPU Inspector.
