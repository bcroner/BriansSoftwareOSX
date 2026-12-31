// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#pragma once
#include <cstdint>
#include <string>

namespace bosx {

// Runs the shared BriansSoftwareNet TCP/IP stack behind a user-mode gateway (HostGateway),
// so it reaches the real network without root or a TAP device. The stack keeps global state
// and blocks while it waits, so these calls are serialized; run them off the UI thread.

void net_bridge_init();                 // idempotent; the calls below do it on first use
void net_bridge_poll();
bool net_nslookup(const char* hostname, char* out_ip_str);  // out_ip_str: 16+ bytes, IPv4
// Plain HTTP on port 80. Returns the raw response length (headers included), or negative.
int  net_http_get(const char* host, const char* path, char* out_body, int max_body);

struct NetStatus {
    bool dhcpBound = false;
    std::string localIp, gatewayIp, dnsIp, mac;
};
NetStatus net_status();

// Sends guest connections for `guestPort` to `hostPort` instead (0 clears it). For tests.
void net_set_port_forward(uint16_t guestPort, uint16_t hostPort);

} // namespace bosx
