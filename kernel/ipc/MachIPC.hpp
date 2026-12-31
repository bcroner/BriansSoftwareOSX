// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>

namespace bosx::kernel::ipc {

using MachPortName = uint32_t;
using KernReturn   = int32_t;

constexpr KernReturn KERN_SUCCESS            = 0;
constexpr KernReturn KERN_INVALID_NAME       = 15;
constexpr KernReturn KERN_INVALID_TASK       = 16;
constexpr KernReturn KERN_INVALID_RIGHT      = 17;
constexpr KernReturn KERN_SEND_TIMED_OUT     = 0x10000004;  // MACH_SEND_TIMED_OUT: queue full
constexpr KernReturn KERN_SEND_TOO_LARGE     = 0x10000005;
constexpr KernReturn KERN_RCV_TIMED_OUT      = 0x10004003;

constexpr uint32_t MACH_PORT_RIGHT_SEND      = 0;
constexpr uint32_t MACH_PORT_RIGHT_RECEIVE   = 1;

constexpr size_t   MACH_PORT_QLIMIT_DEFAULT  = 5;       // messages waiting per port
constexpr size_t   MACH_MSG_SIZE_MAX         = 65536;
constexpr size_t   AUDIT_LOG_LIMIT           = 512;     // oldest entries are dropped first
constexpr int      PRIORITY_MIN              = 0;
constexpr int      PRIORITY_MAX              = 127;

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
    int dynamicPriority = 31;  // base priority plus the boost earned by waiting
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
    KernReturn deallocatePort(uint32_t pid, MachPortName portName);
    KernReturn terminateTask(uint32_t pid);  // also destroys every port the task owns

    // Runs one time slice: the highest dynamic priority wins, ties go round-robin, and every
    // task that waits gains one point, so low-priority tasks cannot starve.
    // Returns the PID that ran, or 0 when there are no tasks.
    uint32_t runSchedulerTick();

    const std::vector<DarwinTask>& tasks() const noexcept { return tasks_; }
    const std::unordered_map<MachPortName, MachPort>& ports() const noexcept { return ports_; }
    const std::deque<std::string>& auditLog() const noexcept { return auditLog_; }

private:
    MachKernelIPC();
    uint32_t nextPid_ = 100;
    MachPortName nextPort_ = 0x103;
    std::vector<DarwinTask> tasks_;
    std::unordered_map<MachPortName, MachPort> ports_;
    std::deque<std::string> auditLog_;
    uint32_t lastRunPid_ = 0;

    void log(std::string line);
    DarwinTask* findTask(uint32_t pid);
};

} // namespace bosx::kernel::ipc
