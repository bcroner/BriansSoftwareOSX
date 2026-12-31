# Architecture

BriansSoftwareOSX is a clean-room, GNU AGPL-3.0-or-later project in C++20. The version number
lives only in `frameworks/Foundation/include/BSVersion.hpp`.

## Layers

- **Desktop shell (`desktop/Shell/`)**: an SDL2 and Dear ImGui compositor in `main.cpp`. The
  Terminal's commands are in `CommandInterpreter`, which has no UI code so tests can drive it.
- **Frameworks (`frameworks/`)**: `BSFoundation` (strings, arrays, a run loop with timers),
  `BSAppKit` (windows and the application object) and the network bridge.
- **Mach-O loader (`kernel/macho/`)**: thin and universal 64-bit files; segments, dylibs,
  `LC_MAIN` and `LC_UNIXTHREAD`.
- **ARM64 sandbox (`kernel/emu/`)**: an interpreter and a two-pass assembler.
- **Hosted Mach IPC (`kernel/ipc/MachIPC`)**: tasks, ports, bounded queues and a priority
  scheduler with aging, shown in Activity Monitor.
- **Bare-metal kernel (`kernel/kernel_main.cpp`, `kernel/arch/x86_64/`)**: see below.

## What the sandbox can run

It executes arm64 Mach-O executables that make raw Darwin system calls.

- Instructions: the A64 base integer set, including LSE atomics. No floating point, SIMD,
  pointer-authentication branches or CAS. Build guests with `-mgeneral-regs-only`.
- System calls: `exit`, `read`, `write`, `getpid`, `getppid`, the uid/gid getters, and anonymous
  `mmap`/`munmap`. Anything else returns `ENOSYS`. Errors set the carry flag, as on Darwin.
- Memory: segment protections are enforced and page zero is unmapped. A bad access stops the
  guest with its address.
- Limits: 256 MB of memory and 20 million instructions per run.
- **No dyld.** Programs that need libSystem or any other dylib load and start, then stop at the
  first library call. Ordinary Mac apps therefore do not run.

Guests have no access to the host's files or network.

## Networking

`deps/BriansSoftwareNet` is a freestanding TCP/IP stack that sends and receives Ethernet frames.
`HostGateway` is the other end of its cable: a user-mode router that answers ARP and DHCP,
resolves DNS with the host's resolver, and carries TCP over host sockets. No root or TAP device
is needed. IPv4 and plain HTTP on port 80 only; there is no TLS.

## Bare-metal kernel

GRUB loads it through Multiboot2 and it stays in 32-bit protected mode without paging. It sets up
its own GDT and IDT, a 100 Hz timer, keyboard and COM1 input, reads the memory map, tests its
fixed-storage Mach ports (`kernel/ipc/KernelIPC.hpp`) and opens a small command console. It has no
processes, user mode or drivers beyond those, and the desktop does not run on it.

The hosted IPC does not check send rights: any task that knows a port name can send to it.

## Tests

`bosx_tests` covers every layer above except the UI; `test_bosx` is a short tour of the public API;
`bosx-shell --headless` renders a few frames; `scripts/test_kernel_boot.sh` boots the kernel.
Configure with `-DBOSX_SANITIZE=ON` for AddressSanitizer and UBSan.
