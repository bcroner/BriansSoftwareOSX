// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "OsxNetBridge.hpp"
#include "HostGateway.hpp"
#include "bs_net.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {

std::mutex g_mutex;
bool g_ready = false;

bosx::HostGateway& gateway() {
    static bosx::HostGateway gw;
    return gw;
}

int osx_send_frame(const void* frame, uint32_t len) {
    gateway().fromGuest(static_cast<const uint8_t*>(frame), len);
    return static_cast<int>(len);
}

int osx_recv_frame(void* out_buf, uint32_t max_len) {
    return gateway().toGuest(static_cast<uint8_t*>(out_buf), max_len);
}

void osx_get_mac(uint8_t mac[6]) {
    const uint8_t def[6] = {0x52, 0x54, 0x00, 0x05, 0x58, 0x01};
    for (int i = 0; i < 6; ++i) mac[i] = def[i];
}

// Real time limits, however fast this computer polls.
uint32_t osx_now_ms() {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void initLocked() {
    if (g_ready) return;
    bs_net_nic_ops_t ops{
        .send_frame = osx_send_frame,
        .recv_frame = osx_recv_frame,
        .get_mac    = osx_get_mac,
        .log        = nullptr,
        .now_ms     = osx_now_ms
    };
    bs_net_init(&ops);
    g_ready = true;
}

// Only well-formed host names are let through.
bool validHost(const char* host) {
    if (!host || !*host || std::strlen(host) > 253) return false;
    size_t label = 0;
    for (const char* p = host; *p; ++p) {
        const char c = *p;
        if (c == '.') {
            if (label == 0) return false;
            label = 0;
            continue;
        }
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok || ++label > 63) return false;
    }
    return true;
}

// The request (method, path, headers) has to fit in one 1460-byte segment.
bool validPath(const char* path, size_t hostLen) {
    if (!path || *path != '/') return false;
    size_t n = 0;
    for (; path[n]; ++n) {
        const unsigned char c = static_cast<unsigned char>(path[n]);
        if (c <= ' ' || c >= 127) return false;  // no spaces, control characters or header injection
    }
    return n + hostLen + 100 <= 1460;
}

} // namespace

namespace bosx {

void net_bridge_init() {
    std::lock_guard lock(g_mutex);
    initLocked();
}

void net_bridge_poll() {
    std::lock_guard lock(g_mutex);
    initLocked();
    bs_net_poll();
}

bool net_nslookup(const char* hostname, char* out_ip_str) {
    if (!validHost(hostname) || !out_ip_str) return false;
    std::lock_guard lock(g_mutex);
    initLocked();
    uint32_t ip = 0;
    if (bs_net_dns_lookup(hostname, &ip) != 0) return false;
    bs_net_format_ip(ip, out_ip_str);
    return true;
}

int net_http_get(const char* host, const char* path, char* out_body, int max_body) {
    if (!validHost(host) || !validPath(path, std::strlen(host)) || !out_body || max_body < 2) return -3;
    std::lock_guard lock(g_mutex);
    initLocked();
    return bs_net_http_get(host, path, out_body, max_body);
}

NetStatus net_status() {
    std::lock_guard lock(g_mutex);
    initLocked();
    const bs_net_config_t* cfg = bs_net_get_config();
    auto ip = [](uint32_t v) { char b[16]; bs_net_format_ip(v, b); return std::string(b); };
    char mac[18];
    std::snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
        cfg->mac[0], cfg->mac[1], cfg->mac[2], cfg->mac[3], cfg->mac[4], cfg->mac[5]);
    return {cfg->dhcp_bound != 0, ip(cfg->local_ip), ip(cfg->gateway_ip), ip(cfg->dns_ip), mac};
}

void net_set_port_forward(uint16_t guestPort, uint16_t hostPort) {
    std::lock_guard lock(g_mutex);
    gateway().setPortForward(guestPort, hostPort);
}

} // namespace bosx
