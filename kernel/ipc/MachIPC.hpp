// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>

namespace bosx::kernel::ipc {

using MachPortName = uint32_t;
using KernReturn   = int32_t;

constexpr KernReturn KERN_SUCCESS            = 0;
constexpr KernReturn KERN_INVALID_TASK       = 1;
constexpr KernReturn KERN_INVALID_NAME       = 15;
constexpr KernReturn KERN_INVALID_RIGHT      = 17;
constexpr KernReturn KERN_RCV_TIMED_OUT      = 0x10004003;

constexpr uint32_t MACH_PORT_RIGHT_SEND      = 0;
constexpr uint32_t MACH_PORT_RIGHT_RECEIVE   = 1;

constexpr uint32_t MACH_SEND_MSG             = 0x00000001u;
constexpr uint32_t MACH_RCV_MSG              = 0x00000002u;

struct MachMessage {
    MachPortName remotePort = 0;
    MachPortName localPort = 0;
    uint32_t msgId = 0;
    uint32_t senderPid = 0;
    std::string payload;
};

struct MachPort {
    MachPortName name = 0;
    uint32_t ownerPid = 0;
    uint32_t sendRights = 0;
    std::deque<MachMessage> queue;
};

struct DarwinTask {
    uint32_t pid = 0;
    std::string name;
    int priority = 31;
    uint64_t scheduledSlices = 0;
    std::vector<MachPortName> ownedPorts;
};

class MachKernelIPC {
public:
    static MachKernelIPC& shared();

    void reset();
    uint32_t spawnTask(const std::string& name, int priority = 31);
    KernReturn allocatePort(uint32_t pid, uint32_t right, MachPortName& outPort);
    KernReturn sendMessage(const MachMessage& msg);
    KernReturn receiveMessage(uint32_t pid, MachPortName portName, MachMessage& outMsg);
    void runSchedulerTick();

    const std::vector<DarwinTask>& tasks() const noexcept { return tasks_; }
    const std::unordered_map<MachPortName, MachPort>& ports() const noexcept { return ports_; }
    const std::vector<std::string>& auditLog() const noexcept { return auditLog_; }

private:
    MachKernelIPC();
    uint32_t nextPid_ = 100;
    MachPortName nextPort_ = 0x103;
    std::vector<DarwinTask> tasks_;
    std::unordered_map<MachPortName, MachPort> ports_;
    std::vector<std::string> auditLog_;
};

} // namespace bosx::kernel::ipc
