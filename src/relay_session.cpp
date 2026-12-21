#include "relay_session.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>

namespace gearup {

namespace {

uint64_t monotonic_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

}  // namespace

Tun2ProxySession::~Tun2ProxySession() {
    close();
}

void Tun2ProxySession::close() noexcept {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    rx_buf_.clear();
    info_ = RelaySessionInfo{};
}

crypto::Rc2Ecb128 Tun2ProxySession::make_cipher_for_endpoint(std::string_view ip, uint16_t port) noexcept {
    std::string key_str = std::string(ip) + ":" + std::to_string(port);
    auto key16 = crypto::adjust_key_size_16(key_str);
    return crypto::Rc2Ecb128(key16);
}

bool Tun2ProxySession::send_all(std::span<const uint8_t> data, std::string* err) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd_, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = std::string("relay control send failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) {
            if (err) *err = "relay control peer closed on send";
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool Tun2ProxySession::recv_exact(std::span<uint8_t> data, std::string* err) {
    std::size_t got = 0;
    while (got < data.size()) {
        ssize_t n = ::recv(fd_, data.data() + got, data.size() - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = std::string("relay control recv failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) {
            if (err) *err = "relay control peer closed";
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

bool Tun2ProxySession::send_proxy_json(int32_t command, const JsonValue& body, std::string* err) {
    std::string json_str = body.dump();
    auto enc = cipher_.encrypt_pkcs7(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(json_str.data()), json_str.size()));
    if (enc.empty()) {
        if (err) *err = "RC2-128-ECB encryption failed";
        return false;
    }

    proto::ProxyPacket pkt;
    pkt.command = command;
    pkt.body = std::move(enc);
    auto framed = proto::frame_u32be(proto::encode_proxy_packet(pkt));
    return send_all(framed, err);
}

bool Tun2ProxySession::connect_and_login(const RelayLoginParams& params, std::string* err) {
    close();

    in_addr addr{};
    if (::inet_pton(AF_INET, params.server_ip.c_str(), &addr) != 1) {
        if (err) *err = "invalid relay IPv4: " + params.server_ip;
        return false;
    }
    if (params.server_port == 0) {
        if (err) *err = "invalid relay port 0";
        return false;
    }

    int sock = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0) {
        if (err) *err = std::string("socket failed: ") + std::strerror(errno);
        return false;
    }

    timeval tv{};
    tv.tv_sec = params.timeout_sec;
    tv.tv_usec = 0;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    uint32_t bypass_mark = proto::build_9240::kSocketBypassMark;
    (void)::setsockopt(sock, SOL_SOCKET, SO_MARK, &bypass_mark, sizeof(bypass_mark));

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr = addr;
    dst.sin_port = htons(params.server_port);
    if (::connect(sock, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
        if (err) {
            *err = "connect to relay " + params.server_ip + ":" + std::to_string(params.server_port) +
                   " failed: " + std::strerror(errno);
        }
        ::close(sock);
        return false;
    }

    fd_ = sock;
    cipher_ = make_cipher_for_endpoint(params.server_ip, params.server_port);

    // Matches Tun2ProxySocket::SendLogin @ gearup_booster.exe 0x59b754..0x59c010.
    // session_id is omitted on initial login (only sent on reconnect @ 0x59b7c9).
    // Request new_udp_proto=1 and disable proprietary KCP/GRP/AccLink extensions for native Linux relay.
    JsonValue req = JsonValue::object();
    req["username"] = params.username;
    req["password"] = params.password;
    req["game_id"] = params.game_id;
    req["zone_id"] = params.zone_id;
    req["server_id"] = params.server_id;
    req["game_name"] = params.game_name;
    req["zone_name"] = params.zone_name;
    req["server_name"] = params.server_name;
    req["is_p2p_game"] = 0;
    req["max_udp_connections"] = 256;
    req["need_udp_reconnect"] = 1;
    req["support_acclink"] = 0;
    req["udp_header_extend_size"] = 0;
    req["tcp_proxy_encrypt_on"] = params.request_tcp_encrypt ? 1 : 0;
    req["udp_encrypt_on"] = params.request_udp_encrypt ? 1 : 0;
    req["use_new_udp_proto"] = 1;
    req["support_kcp"] = 0;
    req["support_pure_grp"] = 0;

    if (!send_proxy_json(proto::build_9240::kProxyCmdLogin, req, err)) {
        close();
        return false;
    }

    uint32_t len_be = 0;
    if (!recv_exact(std::span<uint8_t>(reinterpret_cast<uint8_t*>(&len_be), 4), err)) {
        close();
        return false;
    }
    uint32_t len = ntohl(len_be);
    if (len == 0 || len > 1024u * 1024u) {
        if (err) *err = "invalid relay login reply length: " + std::to_string(len);
        close();
        return false;
    }

    std::vector<uint8_t> wire(len);
    if (!recv_exact(wire, err)) {
        close();
        return false;
    }

    auto pkt = proto::decode_proxy_packet(wire);
    if (!pkt) {
        if (err) *err = "failed to decode relay ProxyPacket";
        close();
        return false;
    }

    auto plain = cipher_.decrypt_pkcs7(pkt->body);
    if (!plain) {
        if (err) *err = "failed to RC2-128-ECB decrypt relay login response";
        close();
        return false;
    }

    std::string_view json_text(reinterpret_cast<const char*>(plain->data()), plain->size());
    std::string jerr;
    auto resp = JsonValue::parse(json_text, &jerr);
    if (!resp || !resp->is_object()) {
        if (err) *err = "failed to parse relay login JSON (" + jerr + "): " + std::string(json_text);
        close();
        return false;
    }

    int res_code = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (res_code != 0) {
        if (err) *err = "relay login rejected (result=" + std::to_string(res_code) + "): " + resp->dump();
        close();
        return false;
    }

    RelaySessionInfo parsed;
    parsed.raw_response = *resp;
    if (auto* v = resp->find("session_id")) {
        int64_t sid = v->as_int(0);
        if (sid > 0 && sid <= 0xFFFFFFFFLL) parsed.session_id = static_cast<uint32_t>(sid);
    }
    if (parsed.session_id == 0) {
        if (err) *err = "relay login succeeded but returned session_id=0: " + resp->dump();
        close();
        return false;
    }

    if (auto* v = resp->find("encrypt_method")) parsed.encrypt_method = v->as_string();
    if (auto* v = resp->find("encrypt_key")) parsed.encrypt_key = v->as_string();
    if (parsed.encrypt_method == "XOR" && !parsed.encrypt_key.empty()) {
        // Matches tun2proxy.dll @ 0x10087305: dl = key_str[0] (first byte of encrypt_key string).
        parsed.xor_key_byte = static_cast<uint8_t>(parsed.encrypt_key[0]);
    }
    if (auto* v = resp->find("udp_encrypt_on")) {
        parsed.udp_encrypt_on = (v->as_int(0) == 1) && (parsed.xor_key_byte != 0);
    } else {
        parsed.udp_encrypt_on = (parsed.encrypt_method == "XOR") && (parsed.xor_key_byte != 0);
    }
    if (auto* v = resp->find("tcp_proxy_encrypt_on")) {
        parsed.tcp_encrypt_on = (v->as_int(0) == 1) && (parsed.xor_key_byte != 0);
    }
    if (auto* v = resp->find("use_new_udp_proto")) {
        parsed.use_new_udp_proto = (v->as_int(1) != 0);
    }

    info_ = std::move(parsed);
    return true;
}

bool Tun2ProxySession::set_nonblocking(std::string* err) {
    if (fd_ < 0) return false;
    int flags = ::fcntl(fd_, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd_, F_SETFL, flags | O_NONBLOCK) < 0) {
        if (err) *err = std::string("fcntl(O_NONBLOCK) failed: ") + std::strerror(errno);
        return false;
    }
    return true;
}

bool Tun2ProxySession::send_heartbeat(std::string* err) {
    if (fd_ < 0) {
        if (err) *err = "relay control socket closed";
        return false;
    }
    // Matches gearup_booster.exe @ 0x59c980..0x59c9e0: cmd=4, {"timestamp": <tick_ms>}
    JsonValue hb = JsonValue::object();
    hb["timestamp"] = static_cast<int64_t>(monotonic_ms());
    return send_proxy_json(proto::build_9240::kProxyCmdHeartbeat, hb, err);
}

bool Tun2ProxySession::poll_incoming(bool verbose, std::string* err) {
    if (fd_ < 0) return false;
    uint8_t tmp[4096];
    while (true) {
        ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            if (err) *err = std::string("relay control recv error: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) {
            if (err) *err = "relay control socket closed by server";
            return false;
        }
        rx_buf_.insert(rx_buf_.end(), tmp, tmp + n);
        if (rx_buf_.size() > 1024u * 1024u) {
            if (err) *err = "relay control rx buffer overflow";
            return false;
        }
    }

    while (rx_buf_.size() >= 4) {
        uint32_t len_be = 0;
        std::memcpy(&len_be, rx_buf_.data(), 4);
        uint32_t len = ntohl(len_be);
        if (len == 0 || len > 256u * 1024u) {
            if (err) *err = "invalid relay control frame len=" + std::to_string(len);
            return false;
        }
        if (rx_buf_.size() < 4u + len) break;

        auto pkt = proto::decode_proxy_packet(std::span<const uint8_t>(rx_buf_.data() + 4, len));
        rx_buf_.erase(rx_buf_.begin(), rx_buf_.begin() + static_cast<std::ptrdiff_t>(4u + len));

        if (pkt && verbose) {
            auto plain = cipher_.decrypt_pkcs7(pkt->body);
            if (plain) {
                std::cout << "[relay-ctrl] rx cmd=" << pkt->command << " body="
                          << std::string_view(reinterpret_cast<const char*>(plain->data()), plain->size())
                          << "\n";
            } else {
                std::cout << "[relay-ctrl] rx cmd=" << pkt->command
                          << " raw_len=" << pkt->body.size() << "\n";
            }
        }
    }
    return true;
}

}  // namespace gearup
