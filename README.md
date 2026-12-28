# BriansSoftwareOSX

Clean-room macOS-inspired desktop shell, framework layer, and Mach/ARM64 kernel sandbox licensed under **GNU AGPL-3.0-or-later**.

## Build & Test
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j\$(sysctl -n hw.ncpu)
ctest --test-dir build --output-on-failure
./build/bosx-shell
```
