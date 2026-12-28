// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "BSFoundation.hpp"
#include "MachOLoader.hpp"
#include "MachOEmulator.hpp"
#include "Arm64Assembler.hpp"
#include "MachIPC.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace bosx::foundation;
using namespace bosx::kernel::macho;
using namespace bosx::kernel::emu;
using namespace bosx::kernel::ipc;

void testFoundation() {
    BSString s("BriansSoftwareOSX");
    assert(s.length() == 17);
    assert(s == BSString("BriansSoftwareOSX"));

    BSRunLoop loop;
    int fired = 0;
    loop.scheduleTimer(std::chrono::milliseconds(0), [&]() { fired++; });
    loop.tick();
    assert(fired == 1);
    std::printf("[PASS] BSFoundation (BSString + BSRunLoop)\n");
}

void testMachOLoader() {
    MachHeader64 hdr{};
    hdr.magic = MH_MAGIC_64;
    hdr.cputype = CPU_TYPE_ARM64;
    hdr.filetype = 2;
    hdr.ncmds = 1;
    hdr.sizeofcmds = sizeof(SegmentCommand64);

    SegmentCommand64 seg{};
    seg.cmd = LC_SEGMENT_64;
    seg.cmdsize = sizeof(SegmentCommand64);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = 0x100000000ULL;
    seg.vmsize = 0x4000;

    std::vector<uint8_t> buf(sizeof(hdr) + sizeof(seg), 0);
    std::memcpy(buf.data(), &hdr, sizeof(hdr));
    std::memcpy(buf.data() + sizeof(hdr), &seg, sizeof(seg));

    auto parsed = parseMachO64(buf.data(), buf.size());
    assert(parsed.valid);
    assert(parsed.archName == "arm64");
    assert(parsed.segmentCount == 1);
    assert(parsed.segments[0].name == "__TEXT");
    std::printf("[PASS] MachOLoader (MH_MAGIC_64 + LC_SEGMENT_64)\n");
}

void testArm64AssemblerAndSandbox() {
    const char* asmSrc = R"(
        MOVZ X3, #0
        MOVZ X4, #1
    sum_loop:
        ADD X3, X3, X4
        ADD X4, X4, #1
        CMP X4, #10
        B.LE sum_loop
        STR X3, [SP, #0]
        LDR X5, [SP, #0]
        MOVZ X0, #0
        MOVZ X16, #1
        SVC #0x80
    )";

    auto assembled = assembleArm64Text(asmSrc);
    assert(assembled.ok);
    assert(!assembled.machineCode.empty());

    MachOUserSandbox sandbox;
    auto res = sandbox.runCustomCode(assembled.machineCode);
    assert(res.ok);
    assert(res.exitCode == 0);
    assert(res.finalCpu.x[3] == 55);
    assert(res.finalCpu.x[5] == 55);
    std::printf("[PASS] Arm64Assembler + MachOUserSandbox (1..10 sum = 55)\n");
}

void testMachIPC() {
    auto& ipc = MachKernelIPC::shared();
    ipc.reset();

    uint32_t clientPid = ipc.spawnTask("com.bosx.TestClient", 31);
    MachPortName port = 0;
    assert(ipc.allocatePort(100, MACH_PORT_RIGHT_RECEIVE, port) == KERN_SUCCESS);
    assert(ipc.sendMessage({port, 0, 77, clientPid, "ping_v1"}) == KERN_SUCCESS);

    MachMessage rx{};
    assert(ipc.receiveMessage(100, port, rx) == KERN_SUCCESS);
    assert(rx.msgId == 77);
    assert(rx.senderPid == clientPid);
    assert(rx.payload == "ping_v1");
    std::printf("[PASS] MachKernelIPC (task_create + mach_port_allocate + mach_msg)\n");
}

int main() {
    testFoundation();
    testMachOLoader();
    testArm64AssemblerAndSandbox();
    testMachIPC();
    std::printf("All BriansSoftwareOSX v1.0.0 unit tests passed!\n");
    return 0;
}
