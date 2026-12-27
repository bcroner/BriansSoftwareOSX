// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachIPC.hpp"
#include <cstdio>

namespace bosx::kernel::ipc {

MachKernelIPC& MachKernelIPC::shared() {
    static MachKernelIPC instance;
    return instance;
}

MachKernelIPC::MachKernelIPC() {
    reset();
}

void MachKernelIPC::reset() {
    nextPid_ = 100;
    nextPort_ = 0x103;
    tasks_.clear();
    ports_.clear();
    auditLog_.clear();

    uint32_t launchdPid = spawnTask("launchd", 40);
    MachPortName bootstrapPort = 0;
    allocatePort(launchdPid, MACH_PORT_RIGHT_RECEIVE, bootstrapPort);
    auditLog_.push_back("kernel_ipc: bootstrap server initialized (launchd PID 100, port 0x103)");
}

uint32_t MachKernelIPC::spawnTask(const std::string& name, int priority) {
    DarwinTask t{};
    t.pid = nextPid_++;
    t.name = name;
    t.priority = priority;
    tasks_.push_back(t);

    char buf[128];
    std::snprintf(buf, sizeof(buf), "task_create: spawned '%s' (PID %u, prio=%d)",
        name.c_str(), t.pid, priority);
    auditLog_.push_back(buf);
    return t.pid;
}

KernReturn MachKernelIPC::allocatePort(uint32_t pid, uint32_t right, MachPortName& outPort) {
    DarwinTask* owner = nullptr;
    for (auto& t : tasks_) {
        if (t.pid == pid) {
            owner = &t;
            break;
        }
    }
    if (!owner) return KERN_INVALID_TASK;
    if (right != MACH_PORT_RIGHT_RECEIVE && right != MACH_PORT_RIGHT_SEND) {
        return KERN_INVALID_RIGHT;
    }

    MachPortName name = nextPort_++;
    MachPort port{};
    port.name = name;
    port.ownerPid = pid;
    port.sendRights = 1;
    ports_[name] = std::move(port);
    owner->ownedPorts.push_back(name);
    outPort = name;

    char buf[128];
    std::snprintf(buf, sizeof(buf), "mach_port_allocate(PID %u) -> port 0x%x", pid, name);
    auditLog_.push_back(buf);
    return KERN_SUCCESS;
}

KernReturn MachKernelIPC::sendMessage(const MachMessage& msg) {
    auto it = ports_.find(msg.remotePort);
    if (it == ports_.end()) return KERN_INVALID_NAME;

    it->second.queue.push_back(msg);
    char buf[192];
    std::snprintf(buf, sizeof(buf), "mach_msg(SEND): PID %u -> port 0x%x [id=%u, len=%zu] \"%s\"",
        msg.senderPid, msg.remotePort, msg.msgId, msg.payload.size(), msg.payload.c_str());
    auditLog_.push_back(buf);
    return KERN_SUCCESS;
}

KernReturn MachKernelIPC::receiveMessage(uint32_t pid, MachPortName portName, MachMessage& outMsg) {
    auto it = ports_.find(portName);
    if (it == ports_.end()) return KERN_INVALID_NAME;
    if (it->second.ownerPid != pid) return KERN_INVALID_RIGHT;
    if (it->second.queue.empty()) return KERN_RCV_TIMED_OUT;

    outMsg = std::move(it->second.queue.front());
    it->second.queue.pop_front();

    char buf[192];
    std::snprintf(buf, sizeof(buf), "mach_msg(RCV): PID %u <- port 0x%x [from PID %u, id=%u] \"%s\"",
        pid, portName, outMsg.senderPid, outMsg.msgId, outMsg.payload.c_str());
    auditLog_.push_back(buf);
    return KERN_SUCCESS;
}

void MachKernelIPC::runSchedulerTick() {
    for (auto& t : tasks_) {
        t.scheduledSlices++;
    }
}

} // namespace bosx::kernel::ipc
