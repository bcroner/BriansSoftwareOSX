# BriansSoftwareOSX

A clean-room, macOS-inspired desktop operating system, framework suite, and windowing environment built from scratch and licensed under **GNU AGPL-3.0-or-later**.

## Clean-Room Policy
All components in this repository are written strictly from public API specifications and clean-room behavioral documentation. No proprietary Apple source code, leaked materials, or incompatibly licensed codebases are permitted.

## Architecture
- **Kernel & Runtime (`kernel/`):** POSIX/BSD-compatible syscall interface and message-passing IPC.
- **Core Frameworks (`frameworks/`):** Clean-room implementations of Foundation, AppKit, and GPU rendering bridges.
- **Desktop Environment (`desktop/`):** Global menu bar, Dock, Finder file manager, and hardware-accelerated compositor.

## Building
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j\$(sysctl -n hw.ncpu)
```

## License
Copyright (C) 2026 Brian Croner. Licensed under the GNU Affero General Public License v3.0 or later (`AGPL-3.0-or-later`).
