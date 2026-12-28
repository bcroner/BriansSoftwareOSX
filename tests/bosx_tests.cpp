// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachOLoader.hpp"
#include "MachOEmulator.hpp"
#include "Arm64Assembler.hpp"
#include "MachIPC.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

#define BOSX_ASSERT(cond, msg) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
            return 1; \
        } \
    } while (0)

int testMachOParser() {
    bosx::kernel::macho::MachHeader64 hdr{};
    hdr.magic = bosx::kernel::macho::MH_MAGIC_64;
    hdr.cputype = bosx::kernel::macho::CPU_TYPE_ARM64;
    hdr.ncmds = 1;
    hdr.sizeofcmds = sizeof(bosx::kernel::macho::SegmentCommand64);

    bosx::kernel::macho::SegmentCommand64 seg{};
    seg.cmd = bosx::kernel::macho::LC_SEGMENT_64;
    seg.cmdsize = sizeof(bosx::kernel::macho::SegmentCommand64);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = 0x100000000ULL;
    seg.vmsize = 0x4000ULL;
    seg.nsects = 2;

    std::vector<uint8_t> image(sizeof(hdr) + sizeof(seg), 0);
    std::memcpy(image.data(), &hdr, sizeof(hdr));
    std::memcpy(image.data() + sizeof(hdr), &seg, sizeof(seg));

    auto parsed = bosx::kernel::macho::parseMachO64(image.data(), image.size());
    BOSX_ASSERT(parsed.valid, "Expected valid Mach-O 64 header");
    BOSX_ASSERT(parsed.archName == "arm64", "Expected arm64 architecture");
    BOSX_ASSERT(parsed.segmentCount == 1, "Expected 1 LC_SEGMENT_64");
    BOSX_ASSERT(parsed.segments[0].name == "__TEXT", "Expected __TEXT segment");
    return 0;
}

int testArm64AssemblerAndSandbox() {
    const char* asmSrc = R"(
        MOVZ X7, #0
        loop:
        LDRB W8, [X1, #0]
        CBZ X8, done
        ADD X7, X7, #1
        ADD X1, X1, #1
        CMP X7, #64
        B.LT loop
        done:
        MOVZ X0, #0
        MOVZ X16, #1
        SVC #0x80
    )";

    auto assembled = bosx::kernel::emu::assembleArm64Text(asmSrc);
    BOSX_ASSERT(assembled.ok, "Expected ARM64 assembly to succeed");

    bosx::kernel::emu::MachOUserSandbox sandbox;
    auto res = sandbox.runCustomCode(assembled.machineCode, "BriansSoftwareOSX");
    BOSX_ASSERT(res.ok, "Expected sandbox execution to succeed");
    BOSX_ASSERT(res.exitCode == 0, "Expected exit code 0");
    BOSX_ASSERT(res.finalCpu.x[7] == 17, "Expected strlen('BriansSoftwareOSX') == 17 in X7");
    return 0;
}

int testMachIPC() {
    auto& ipc = bosx::kernel::ipc::MachKernelIPC::shared();
    ipc.reset();

    uint32_t clientPid = ipc.spawnTask("com.bosx.TestClient", 31);
    bosx::kernel::ipc::MachPortName port = 0;
    auto rcAlloc = ipc.allocatePort(100, bosx::kernel::ipc::MACH_PORT_RIGHT_RECEIVE, port);
    BOSX_ASSERT(rcAlloc == bosx::kernel::ipc::KERN_SUCCESS, "Expected mach_port_allocate KERN_SUCCESS");

    bosx::kernel::ipc::MachMessage tx{port, 0, 777, clientPid, "ping_v1"};
    auto rcSend = ipc.sendMessage(tx);
    BOSX_ASSERT(rcSend == bosx::kernel::ipc::KERN_SUCCESS, "Expected mach_msg SEND KERN_SUCCESS");

    bosx::kernel::ipc::MachMessage rx{};
    auto rcRcv = ipc.receiveMessage(100, port, rx);
    BOSX_ASSERT(rcRcv == bosx::kernel::ipc::KERN_SUCCESS, "Expected mach_msg RCV KERN_SUCCESS");
    BOSX_ASSERT(rx.msgId == 777 && rx.payload == "ping_v1", "Expected matching Mach IPC payload");
    return 0;
}

int main() {
    if (testMachOParser() != 0) return 1;
    if (testArm64AssemblerAndSandbox() != 0) return 1;
    if (testMachIPC() != 0) return 1;
    std::printf("All BriansSoftwareOSX v1.0.0 CTest verification suites PASSED.\n");
    return 0;
}
