# BriansSoftwareOSX v1.0.0 Architecture

BriansSoftwareOSX is a clean-room, macOS-inspired operating system, framework suite, ARM64 Mach-O execution sandbox, and Aqua-inspired desktop environment licensed under **GNU AGPL-3.0-or-later**.

## System Layers

```mermaid
graph TD
    subgraph Desktop["Desktop Environment (desktop/Shell)"]
        MenuBar["Global MenuBar + Spotlight (Cmd+Space)"]
        Dock["Aqua Dock + Traffic-Light Window Controls"]
        Apps["Finder | Terminal | TextEdit | Activity Monitor | CPU Inspector | Settings"]
    end

    subgraph Frameworks["Clean-Room Frameworks (frameworks/)"]
        BSAppKit["BSAppKit (BSApplication, BSWindow, BSRect)"]
        BSFoundation["BSFoundation (BSString, BSRunLoop, Timers)"]
    end

    subgraph Kernel["Kernel & Execution Subsystem (kernel/)"]
        MachO["MachOLoader (MH_MAGIC_64, Universal FAT, LC_SEGMENT_64, LC_LOAD_DYLIB)"]
        Emu["MachOUserSandbox + Arm64Assembler (AArch64 Decoder + Darwin Syscalls)"]
        IPC["MachKernelIPC (Darwin Tasks, Port Rights, FIFO mach_msg)"]
        BareMetal["x86_64 Multiboot2 Bootloader + VGA & COM1 Serial Kernel"]
    end

    Desktop --> Frameworks
    Desktop --> Kernel
    BSAppKit --> BSFoundation
    Emu --> MachO
    Emu --> IPC
```

## Clean-Room Compliance
- Every header and source file carries `SPDX-License-Identifier: AGPL-3.0-or-later` verified automatically by `scripts/verify_headers.py` in CI.
- All APIs, binary loaders, instruction decoders, and IPC primitives are implemented strictly from public behavioral specifications.
