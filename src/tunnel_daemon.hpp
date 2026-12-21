#pragma once

#include "relay_session.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace gearup {

struct TunnelConfig {
    std::string relay_ip;
    uint16_t relay_tcp_port = 0;
    uint16_t relay_udp_port = 0;
    std::string listen_ip = "127.0.0.1";
    uint16_t listen_tcp_port = 19800;
    uint16_t listen_udp_port = 19801;
    uint32_t udp_timeout_sec = 120;
    std::size_t max_tcp_conns = 512;
    std::size_t max_udp_sessions = 2048;
    uint32_t stats_interval_sec = 15;
    bool exit_on_stdin_eof = false;
    bool report_activity = false;
    bool verbose = false;
};

// Native Linux epoll + IP_TRANSPARENT TPROXY daemon forwarding intercepted TCP/UDP directly
// to an authenticated GearUP relay node (TCP ProxyPacket cmd=8 + UDP new_udp_proto).
class TunnelDaemon {
public:
    TunnelDaemon(TunnelConfig cfg, Tun2ProxySession& relay_session);
    int run();

private:
    TunnelConfig cfg_;
    Tun2ProxySession& relay_session_;
};

// Reusable helper for opening a single TCP relay channel (used by TunnelDaemon & unit tests).
std::vector<uint8_t> build_tcp_connect_handshake(uint32_t session_id,
                                                 std::string_view dst_ip,
                                                 uint16_t dst_port,
                                                 uint16_t channel_id,
                                                 bool need_response = true);

// Parses a length-prefixed ProxyPacket TCP connect reply from rx_buf.
// Returns: 1 = connected OK (consumed bytes removed), 0 = need more bytes, -1 = error/rejected.
int try_consume_tcp_connect_reply(std::vector<uint8_t>& rx_buf, std::string* err = nullptr);

}  // namespace gearup
