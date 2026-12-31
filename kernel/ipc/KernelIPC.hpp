// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX
//
// Mach-style ports for the bare-metal kernel: fixed storage, no heap, no standard library.
// MachIPC.hpp is the hosted version the desktop uses; return codes match it.

#pragma once
#include <stddef.h>
#include <stdint.h>

namespace bosx::kernel::freestanding {

constexpr int32_t KR_SUCCESS        = 0;
constexpr int32_t KR_RESOURCE_SHORT = 6;
constexpr int32_t KR_INVALID_NAME   = 15;
constexpr int32_t KR_INVALID_RIGHT  = 17;
constexpr int32_t KR_SEND_TIMED_OUT = 0x10000004;
constexpr int32_t KR_SEND_TOO_LARGE = 0x10000005;
constexpr int32_t KR_RCV_TIMED_OUT  = 0x10004003;

constexpr size_t MAX_PORTS    = 32;
constexpr size_t QUEUE_LIMIT  = 5;
constexpr size_t MAX_PAYLOAD  = 64;

struct Message {
    uint32_t id = 0;
    uint32_t sender = 0;
    uint32_t length = 0;
    uint8_t data[MAX_PAYLOAD] = {};
};

class PortTable {
public:
    // A name is generation << 8 | slot + 1, so a stale name never reaches a reused slot.
    int32_t allocate(uint32_t owner, uint32_t& name) {
        for (size_t i = 0; i < MAX_PORTS; ++i) {
            Port& p = ports_[i];
            if (p.used) continue;
            p.used = true;
            p.owner = owner;
            p.head = p.count = 0;
            p.generation = (p.generation + 1) & 0xFFFFFFu;
            name = nameOf(i);
            return KR_SUCCESS;
        }
        return KR_RESOURCE_SHORT;
    }

    int32_t deallocate(uint32_t owner, uint32_t name) {
        Port* p = find(name);
        if (!p) return KR_INVALID_NAME;
        if (p->owner != owner) return KR_INVALID_RIGHT;
        p->used = false;
        return KR_SUCCESS;
    }

    int32_t send(uint32_t name, uint32_t sender, uint32_t id, const void* data, uint32_t length) {
        Port* p = find(name);
        if (!p) return KR_INVALID_NAME;
        if (length > MAX_PAYLOAD) return KR_SEND_TOO_LARGE;
        if (p->count == QUEUE_LIMIT) return KR_SEND_TIMED_OUT;
        Message& m = p->queue[(p->head + p->count) % QUEUE_LIMIT];
        m.id = id;
        m.sender = sender;
        m.length = length;
        for (uint32_t i = 0; i < length; ++i) m.data[i] = static_cast<const uint8_t*>(data)[i];
        ++p->count;
        return KR_SUCCESS;
    }

    int32_t receive(uint32_t owner, uint32_t name, Message& out) {
        Port* p = find(name);
        if (!p) return KR_INVALID_NAME;
        if (p->owner != owner) return KR_INVALID_RIGHT;
        if (p->count == 0) return KR_RCV_TIMED_OUT;
        out = p->queue[p->head];
        p->head = (p->head + 1) % QUEUE_LIMIT;
        --p->count;
        return KR_SUCCESS;
    }

    size_t portsInUse() const {
        size_t n = 0;
        for (const Port& p : ports_) n += p.used;
        return n;
    }

private:
    struct Port {
        bool used = false;
        uint32_t owner = 0;
        uint32_t generation = 0;
        size_t head = 0, count = 0;
        Message queue[QUEUE_LIMIT];
    };
    Port ports_[MAX_PORTS];

    uint32_t nameOf(size_t i) const { return (ports_[i].generation << 8) | static_cast<uint32_t>(i + 1); }
    Port* find(uint32_t name) {
        const size_t slot = (name & 0xFFu) - 1u;
        if (slot >= MAX_PORTS || !ports_[slot].used || nameOf(slot) != name) return nullptr;
        return &ports_[slot];
    }
};

// Exercises ordering, limits, ownership and stale names. Returns nullptr, or what failed.
inline const char* selfTest(PortTable& t) {
    const size_t before = t.portsInUse();
    uint32_t port = 0;
    Message m;
    if (t.allocate(1, port) != KR_SUCCESS) return "allocate";
    if (t.receive(1, port, m) != KR_RCV_TIMED_OUT) return "empty receive";
    for (uint32_t i = 0; i < QUEUE_LIMIT; ++i)
        if (t.send(port, 2, 100 + i, &i, sizeof(i)) != KR_SUCCESS) return "send";
    if (t.send(port, 2, 999, nullptr, 0) != KR_SEND_TIMED_OUT) return "queue limit";
    if (t.send(port, 2, 999, nullptr, MAX_PAYLOAD + 1) != KR_SEND_TOO_LARGE) return "size limit";
    if (t.receive(2, port, m) != KR_INVALID_RIGHT) return "receive right";
    for (uint32_t i = 0; i < QUEUE_LIMIT; ++i)
        if (t.receive(1, port, m) != KR_SUCCESS || m.id != 100 + i || m.sender != 2 || m.length != 4 || m.data[0] != i) return "ordering";
    if (t.deallocate(2, port) != KR_INVALID_RIGHT) return "deallocate right";
    if (t.deallocate(1, port) != KR_SUCCESS) return "deallocate";
    uint32_t next = 0;
    if (t.allocate(1, next) != KR_SUCCESS || next == port) return "name reuse";
    if (t.send(port, 2, 1, nullptr, 0) != KR_INVALID_NAME) return "stale name";
    if (t.deallocate(1, next) != KR_SUCCESS || t.portsInUse() != before) return "leak";
    return nullptr;
}

} // namespace bosx::kernel::freestanding
