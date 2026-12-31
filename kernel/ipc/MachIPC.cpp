// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "MachIPC.hpp"
#include <algorithm>
#include <cstdio>

namespace bosx::kernel::ipc {

MachKernelIPC& MachKernelIPC::shared() {
    static MachKernelIPC instance;
    return instance;
}

MachKernelIPC::MachKernelIPC() {
    reset();
}

void MachKernelIPC::log(std::string line) {
    auditLog_.push_back(std::move(line));
    if (auditLog_.size() > AUDIT_LOG_LIMIT) auditLog_.pop_front();
}

DarwinTask* MachKernelIPC::findTask(uint32_t pid) {
    auto it = std::find_if(tasks_.begin(), tasks_.end(), [&](const DarwinTask& t) { return t.pid == pid; });
    return it == tasks_.end() ? nullptr : &*it;
}

void MachKernelIPC::reset() {
    nextPid_ = 100;
    nextPort_ = 0x103;
    lastRunPid_ = 0;
    tasks_.clear();
    ports_.clear();
    auditLog_.clear();

    uint32_t launchdPid = spawnTask("launchd", 40);
    MachPortName bootstrapPort = 0;
    allocatePort(launchdPid, MACH_PORT_RIGHT_RECEIVE, bootstrapPort);
    log("kernel_ipc: bootstrap server initialized (launchd PID 100, port 0x103)");
}

uint32_t MachKernelIPC::spawnTask(const std::string& name, int priority) {
    DarwinTask t{};
    t.pid = nextPid_++;
    t.name = name;
    t.priority = std::clamp(priority, PRIORITY_MIN, PRIORITY_MAX);
    t.dynamicPriority = t.priority;
    tasks_.push_back(t);

    char buf[128];
    std::snprintf(buf, sizeof(buf), "task_create: spawned '%s' (PID %u, prio=%d)",
        name.c_str(), t.pid, t.priority);
    log(buf);
    return t.pid;
}

KernReturn MachKernelIPC::allocatePort(uint32_t pid, uint32_t right, MachPortName& outPort) {
    DarwinTask* owner = findTask(pid);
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
    log(buf);
    return KERN_SUCCESS;
}

KernReturn MachKernelIPC::sendMessage(const MachMessage& msg) {
    auto it = ports_.find(msg.remotePort);
    if (it == ports_.end()) return KERN_INVALID_NAME;
    if (msg.payload.size() > MACH_MSG_SIZE_MAX) return KERN_SEND_TOO_LARGE;
    if (it->second.queue.size() >= MACH_PORT_QLIMIT_DEFAULT) return KERN_SEND_TIMED_OUT;

    it->second.queue.push_back(msg);
    char buf[192];
    std::snprintf(buf, sizeof(buf), "mach_msg(SEND): PID %u -> port 0x%x [id=%u, len=%zu] \"%s\"",
        msg.senderPid, msg.remotePort, msg.msgId, msg.payload.size(), msg.payload.c_str());
    log(buf);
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
    log(buf);
    return KERN_SUCCESS;
}

KernReturn MachKernelIPC::deallocatePort(uint32_t pid, MachPortName portName) {
    DarwinTask* owner = findTask(pid);
    if (!owner) return KERN_INVALID_TASK;
    auto it = ports_.find(portName);
    if (it == ports_.end()) return KERN_INVALID_NAME;
    if (it->second.ownerPid != pid) return KERN_INVALID_RIGHT;
    ports_.erase(it);
    std::erase(owner->ownedPorts, portName);

    char buf[128];
    std::snprintf(buf, sizeof(buf), "mach_port_deallocate(PID %u) -> port 0x%x destroyed", pid, portName);
    log(buf);
    return KERN_SUCCESS;
}

KernReturn MachKernelIPC::terminateTask(uint32_t pid) {
    DarwinTask* task = findTask(pid);
    if (!task) return KERN_INVALID_TASK;
    for (MachPortName p : task->ownedPorts) ports_.erase(p);
    log("task_terminate: '" + task->name + "' (PID " + std::to_string(pid) + ")");
    std::erase_if(tasks_, [&](const DarwinTask& t) { return t.pid == pid; });
    return KERN_SUCCESS;
}

uint32_t MachKernelIPC::runSchedulerTick() {
    if (tasks_.empty()) return 0;
    // tasks_ is ordered by PID, so scanning from just past the last task gives round-robin ties.
    size_t start = 0;
    while (start < tasks_.size() && tasks_[start].pid <= lastRunPid_) ++start;
    DarwinTask* best = nullptr;
    for (size_t i = 0; i < tasks_.size(); ++i) {
        DarwinTask& t = tasks_[(start + i) % tasks_.size()];
        if (!best || t.dynamicPriority > best->dynamicPriority) best = &t;
    }
    for (auto& t : tasks_) {
        if (&t != best) t.dynamicPriority = std::min(t.dynamicPriority + 1, PRIORITY_MAX);
    }
    best->dynamicPriority = best->priority;
    best->scheduledSlices++;
    lastRunPid_ = best->pid;
    return best->pid;
}

} // namespace bosx::kernel::ipc
