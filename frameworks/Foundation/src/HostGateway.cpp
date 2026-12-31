// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

#include "HostGateway.hpp"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

namespace bosx {

namespace {
constexpr uint8_t GATEWAY_MAC[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};
constexpr uint8_t FIN = 0x01, SYN = 0x02, RST = 0x04, PSH = 0x08, ACK = 0x10;
constexpr size_t MSS = 1400;

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
uint32_t get32(const uint8_t* p) { return (static_cast<uint32_t>(get16(p)) << 16) | get16(p + 2); }
void put16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }
void put32(uint8_t* p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFFu); }
void push16(std::vector<uint8_t>& v, uint32_t x) { v.push_back(static_cast<uint8_t>(x >> 8)); v.push_back(static_cast<uint8_t>(x)); }
void push32(std::vector<uint8_t>& v, uint32_t x) { push16(v, x >> 16); push16(v, x & 0xFFFFu); }

uint32_t sumWords(const uint8_t* p, size_t n, uint32_t sum) {
    for (size_t i = 0; i + 1 < n; i += 2) sum += get16(p + i);
    if (n & 1) sum += static_cast<uint32_t>(p[n - 1]) << 8;
    return sum;
}
uint16_t foldChecksum(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

// Connects with a deadline and leaves the socket non-blocking. Returns -1 on failure.
int connectTo(uint32_t ip, uint16_t port, std::chrono::milliseconds timeout) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(ip);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        pollfd pfd{fd, POLLOUT, 0};
        int err = errno;
        socklen_t len = sizeof(err);
        if (err != EINPROGRESS || ::poll(&pfd, 1, static_cast<int>(timeout.count())) != 1 ||
            ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) {
            ::close(fd);
            return -1;
        }
    }
    return fd;
}

bool sendAll(int fd, const uint8_t* data, size_t len, std::chrono::milliseconds timeout) {
#ifdef MSG_NOSIGNAL
    constexpr int flags = MSG_NOSIGNAL;
#else
    constexpr int flags = 0;
#endif
    while (len > 0) {
        const ssize_t n = ::send(fd, data, len, flags);
        if (n > 0) { data += n; len -= static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        pollfd pfd{fd, POLLOUT, 0};
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK) || ::poll(&pfd, 1, static_cast<int>(timeout.count())) != 1) return false;
    }
    return true;
}
} // namespace

HostGateway::~HostGateway() { closeTcp(); }

void HostGateway::closeTcp() {
    if (tcp_.fd >= 0) ::close(tcp_.fd);
    tcp_ = Tcp{};
}

int HostGateway::toGuest(uint8_t* out, size_t maxLen) {
    if (frames_.empty()) pumpTcp();
    if (frames_.empty()) return 0;
    std::vector<uint8_t> f = std::move(frames_.front());
    frames_.pop_front();
    if (f.size() > maxLen) return 0;
    std::memcpy(out, f.data(), f.size());
    return static_cast<int>(f.size());
}

void HostGateway::fromGuest(const uint8_t* f, size_t len) {
    if (len < 14) return;
    std::memcpy(guestMac_, f + 6, 6);
    const uint16_t type = get16(f + 12);
    const uint8_t* p = f + 14;
    len -= 14;
    if (type == 0x0806) { handleArp(p, len); return; }
    if (type != 0x0800 || len < 20 || (p[0] >> 4) != 4) return;
    const size_t ihl = static_cast<size_t>(p[0] & 0xFu) * 4;
    const size_t total = get16(p + 2);
    if (ihl < 20 || total < ihl || total > len) return;
    const uint32_t src = get32(p + 12), dst = get32(p + 16);
    if (p[9] == 17) handleUdp(src, dst, p + ihl, total - ihl);
    else if (p[9] == 6) handleTcp(dst, p + ihl, total - ihl);
}

void HostGateway::handleArp(const uint8_t* p, size_t len) {
    if (len < 28 || get16(p + 6) != 1) return;
    const uint32_t wanted = get32(p + 24);
    if (wanted != kGatewayIp && wanted != kDnsIp) return;
    std::vector<uint8_t> f(42);
    std::memcpy(&f[0], guestMac_, 6);
    std::memcpy(&f[6], GATEWAY_MAC, 6);
    put16(&f[12], 0x0806);
    put16(&f[14], 1);
    put16(&f[16], 0x0800);
    f[18] = 6;
    f[19] = 4;
    put16(&f[20], 2);
    std::memcpy(&f[22], GATEWAY_MAC, 6);
    put32(&f[28], wanted);
    std::memcpy(&f[32], p + 8, 10);  // the asker's MAC and IP
    frames_.push_back(std::move(f));
}

void HostGateway::sendIp(uint32_t src, uint32_t dst, uint8_t proto, const std::vector<uint8_t>& l4) {
    std::vector<uint8_t> f(34);
    std::memcpy(&f[0], guestMac_, 6);
    std::memcpy(&f[6], GATEWAY_MAC, 6);
    put16(&f[12], 0x0800);
    f[14] = 0x45;
    put16(&f[16], static_cast<uint32_t>(20 + l4.size()));
    f[22] = 64;
    f[23] = proto;
    put32(&f[26], src);
    put32(&f[30], dst);
    put16(&f[24], foldChecksum(sumWords(&f[14], 20, 0)));
    f.insert(f.end(), l4.begin(), l4.end());
    frames_.push_back(std::move(f));
}

void HostGateway::sendUdp(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> u;
    push16(u, sport);
    push16(u, dport);
    push16(u, static_cast<uint32_t>(8 + data.size()));
    push16(u, 0);  // UDP checksum is optional over IPv4
    u.insert(u.end(), data.begin(), data.end());
    sendIp(src, dst, 17, u);
}

void HostGateway::handleUdp(uint32_t, uint32_t dst, const uint8_t* p, size_t len) {
    if (len < 8) return;
    const uint16_t sport = get16(p), dport = get16(p + 2);
    const size_t ulen = get16(p + 4);
    if (ulen < 8 || ulen > len) return;
    if (dport == 67) handleDhcp(p + 8, ulen - 8);
    else if (dport == 53 && dst == kDnsIp) handleDns(sport, p + 8, ulen - 8);
}

void HostGateway::handleDhcp(const uint8_t* p, size_t len) {
    if (len < 240 || p[0] != 1) return;
    uint8_t kind = 0;
    for (size_t i = 240; i < len && p[i] != 255;) {
        if (p[i] == 0) { ++i; continue; }
        if (i + 1 >= len || i + 2 + p[i + 1] > len) break;
        if (p[i] == 53 && p[i + 1] == 1) kind = p[i + 2];
        i += 2u + p[i + 1];
    }
    if (kind != 1 && kind != 3) return;  // DISCOVER, REQUEST

    std::vector<uint8_t> r(240, 0);
    r[0] = 2; r[1] = 1; r[2] = 6;
    std::memcpy(&r[4], p + 4, 4);    // transaction ID
    put32(&r[16], kGuestIp);
    put32(&r[20], kGatewayIp);
    std::memcpy(&r[28], p + 28, 16);  // client hardware address
    put32(&r[236], 0x63825363u);
    auto option = [&](uint8_t code, uint32_t v) { r.push_back(code); r.push_back(4); push32(r, v); };
    r.push_back(53); r.push_back(1); r.push_back(kind == 1 ? 2 : 5);  // OFFER, ACK
    option(54, kGatewayIp);
    option(51, 86400);
    option(1, 0xFFFFFF00u);
    option(3, kGatewayIp);
    option(6, kDnsIp);
    r.push_back(255);
    r.resize(std::max<size_t>(r.size(), 300), 0);
    sendUdp(kGatewayIp, 0xFFFFFFFFu, 67, 68, r);
}

void HostGateway::handleDns(uint16_t guestPort, const uint8_t* q, size_t len) {
    if (len < 12 || get16(q + 4) != 1) return;
    std::string name;
    size_t i = 12;
    while (i < len && q[i] != 0) {
        const size_t n = q[i];
        if (n > 63 || i + 1 + n > len) return;
        if (!name.empty()) name.push_back('.');
        name.append(reinterpret_cast<const char*>(q + i + 1), n);
        i += 1 + n;
    }
    if (i + 5 > len) return;
    const size_t questionEnd = i + 5;
    const uint16_t qtype = get16(q + i + 1);

    std::vector<uint32_t> answers;
    int rcode = 0;
    if (name.empty() || name.size() > 253 || name.find('\0') != std::string::npos) rcode = 3;
    else if (qtype == 1) {
        addrinfo hints{}, *list = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        const int rc = ::getaddrinfo(name.c_str(), nullptr, &hints, &list);
        if (rc != 0) rcode = rc == EAI_AGAIN ? 2 : 3;
        for (addrinfo* a = list; a && answers.size() < 8; a = a->ai_next)
            answers.push_back(ntohl(reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr.s_addr));
        if (list) ::freeaddrinfo(list);
    }

    std::vector<uint8_t> r(q, q + questionEnd);
    put16(&r[2], 0x8180u | static_cast<uint32_t>(rcode));
    put16(&r[6], static_cast<uint32_t>(answers.size()));
    put32(&r[8], 0);
    for (uint32_t ip : answers) {
        push16(r, 0xC00Cu);  // pointer to the question's name
        push16(r, 1);
        push16(r, 1);
        push32(r, 60);
        push16(r, 4);
        push32(r, ip);
    }
    sendUdp(kDnsIp, kGuestIp, 53, guestPort, r);
}

void HostGateway::sendTcp(uint8_t flags, const uint8_t* data, size_t len) {
    std::vector<uint8_t> t(20, 0);
    put16(&t[0], tcp_.remotePort);
    put16(&t[2], tcp_.guestPort);
    put32(&t[4], tcp_.seq);
    put32(&t[8], tcp_.ack);
    t[12] = 0x50;
    t[13] = flags;
    put16(&t[14], 32768);
    if (len) t.insert(t.end(), data, data + len);
    uint32_t sum = (tcp_.remoteIp >> 16) + (tcp_.remoteIp & 0xFFFFu) + (kGuestIp >> 16) + (kGuestIp & 0xFFFFu) + 6 +
                   static_cast<uint32_t>(t.size());
    put16(&t[16], foldChecksum(sumWords(t.data(), t.size(), sum)));
    sendIp(tcp_.remoteIp, kGuestIp, 6, t);
    tcp_.seq += static_cast<uint32_t>(len) + ((flags & (SYN | FIN)) ? 1 : 0);
}

void HostGateway::handleTcp(uint32_t dst, const uint8_t* p, size_t len) {
    if (len < 20) return;
    const size_t hdr = static_cast<size_t>(p[12] >> 4) * 4;
    if (hdr < 20 || hdr > len) return;
    const uint16_t sport = get16(p), dport = get16(p + 2);
    const uint32_t seq = get32(p + 4);
    const uint8_t flags = p[13];

    if (flags & SYN) {  // one connection at a time: a new one replaces the old
        closeTcp();
        frames_.clear();
        tcp_.remoteIp = dst;
        tcp_.guestPort = sport;
        tcp_.remotePort = dport;
        tcp_.seq = 0x20001000u;
        tcp_.ack = seq + 1;
        const uint16_t hostPort = (fwdHost_ && dport == fwdGuest_) ? fwdHost_ : dport;
        tcp_.fd = connectTo(dst, hostPort, connectTimeout);
        tcp_.lastActivity = std::chrono::steady_clock::now();
        sendTcp(tcp_.fd >= 0 ? (SYN | ACK) : (RST | ACK), nullptr, 0);
        return;
    }
    if (tcp_.fd < 0 || sport != tcp_.guestPort || dport != tcp_.remotePort || dst != tcp_.remoteIp) return;
    if (flags & RST) { closeTcp(); return; }

    const size_t dataLen = len - hdr;
    if (dataLen && seq == tcp_.ack) {
        if (!sendAll(tcp_.fd, p + hdr, dataLen, idleTimeout)) {
            sendTcp(RST | ACK, nullptr, 0);
            closeTcp();
            return;
        }
        tcp_.ack += static_cast<uint32_t>(dataLen);
        tcp_.lastActivity = std::chrono::steady_clock::now();
        sendTcp(ACK, nullptr, 0);
    }
    if (flags & FIN) {
        tcp_.ack++;
        sendTcp(ACK, nullptr, 0);
        closeTcp();
    }
}

void HostGateway::pumpTcp() {
    if (tcp_.fd < 0 || tcp_.finSent) return;
    // Block briefly rather than letting the guest's receive loop spin at full speed.
    pollfd pfd{tcp_.fd, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, 10);
    if (ready > 0) {
        uint8_t buf[MSS];
        const ssize_t n = ::recv(tcp_.fd, buf, sizeof(buf), 0);
        if (n > 0) {
            tcp_.lastActivity = std::chrono::steady_clock::now();
            sendTcp(PSH | ACK, buf, static_cast<size_t>(n));
            return;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    } else if (std::chrono::steady_clock::now() - tcp_.lastActivity < idleTimeout) {
        return;
    }
    // Closed by the server, failed, or silent for too long.
    tcp_.finSent = true;
    sendTcp(FIN | ACK, nullptr, 0);
}

} // namespace bosx
