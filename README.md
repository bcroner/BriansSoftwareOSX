# BriansSoftwareOSX

A clean-room, macOS-inspired desktop shell with its own framework layer, an arm64 Mach-O
sandbox, and a small bare-metal kernel. Licensed under **GNU AGPL-3.0-or-later**.

It runs as an ordinary window on macOS or Linux. The kernel is separate: it boots on its own
in QEMU and does not host the desktop.

## Build and run

```bash
git clone --recurse-submodules https://github.com/bcroner/BriansSoftwareOSX.git
cd BriansSoftwareOSX

brew install cmake sdl2                      # macOS
# sudo apt-get install cmake g++ libsdl2-dev # Ubuntu

cmake -B build
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/bosx-shell
```

If you already cloned without `--recurse-submodules`, run `git submodule update --init`.
CMake downloads a pinned Dear ImGui release unless there is a checkout in `ThirdParty/imgui`.

## The desktop

Finder, Terminal, TextEdit, Activity Monitor, CPU Inspector and System Settings.

| Shortcut | Action |
| --- | --- |
| Ctrl+Space | Spotlight (Return opens the first match) |
| Cmd+N | Finder |
| Cmd+S | Save in TextEdit |
| Cmd+W | Close the active window |
| Ctrl+M | Minimize the active window |
| Cmd+Q | Shut down |

Ctrl works in place of Cmd. In the Terminal, `help` lists the commands.

## Run an arm64 Mach-O program

```bash
./scripts/build_guest.sh        # builds samples/guest/guest.c into build/guest.macho
./build/bosx-shell              # then, in its Terminal: run-macho build/guest.macho
```

On Linux this needs `clang` and `lld`. See
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#what-the-sandbox-can-run) for what can run.

## Boot the kernel

```bash
brew install x86_64-elf-gcc x86_64-elf-grub xorriso mtools qemu
# sudo apt-get install g++-multilib binutils grub-pc-bin xorriso mtools qemu-system-x86

./scripts/build_kernel_iso.sh
./scripts/test_kernel_boot.sh   # boots it, types commands, checks the replies
qemu-system-x86_64 -cdrom build/bosx-kernel.iso -serial stdio
```
