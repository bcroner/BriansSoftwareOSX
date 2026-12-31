// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace bosx {

// The far end of the virtual Ethernet cable: a tiny user-mode router. It answers ARP and
// DHCP itself, resolves DNS queries with the host's resolver, and carries TCP connections
// over ordinary host sockets. Not thread-safe; OsxNetBridge holds the lock.
class HostGateway {
public:
    static constexpr uint32_t kGuestIp   = 0x0A00020Fu;  // 10.0.2.15
    static constexpr uint32_t kGatewayIp = 0x0A000202u;  // 10.0.2.2
    static constexpr uint32_t kDnsIp     = 0x0A000203u;  // 10.0.2.3

    ~HostGateway();
    void fromGuest(const uint8_t* frame, size_t len);
    int  toGuest(uint8_t* out, size_t maxLen);  // next frame, or 0
    void setPortForward(uint16_t guestPort, uint16_t hostPort) { fwdGuest_ = guestPort; fwdHost_ = hostPort; }

    std::chrono::milliseconds connectTimeout{5000};
    std::chrono::milliseconds idleTimeout{10000};

private:
    struct Tcp {
        int fd = -1;
        uint32_t remoteIp = 0;
        uint16_t guestPort = 0, remotePort = 0;
        uint32_t seq = 0, ack = 0;
        bool finSent = false;
        std::chrono::steady_clock::time_point lastActivity{};
    };

    uint8_t guestMac_[6] = {};
    std::deque<std::vector<uint8_t>> frames_;
    Tcp tcp_;
    uint16_t fwdGuest_ = 0, fwdHost_ = 0;

    void handleArp(const uint8_t* p, size_t len);
    void handleUdp(uint32_t src, uint32_t dst, const uint8_t* p, size_t len);
    void handleDhcp(const uint8_t* p, size_t len);
    void handleDns(uint16_t guestPort, const uint8_t* q, size_t len);
    void handleTcp(uint32_t dst, const uint8_t* p, size_t len);
    void pumpTcp();
    void closeTcp();
    void sendUdp(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, const std::vector<uint8_t>& data);
    void sendTcp(uint8_t flags, const uint8_t* data, size_t len);
    void sendIp(uint32_t src, uint32_t dst, uint8_t proto, const std::vector<uint8_t>& l4);
};

} // namespace bosx
