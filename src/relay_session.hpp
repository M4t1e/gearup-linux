#pragma once

#include "crypto.hpp"
#include "json.hpp"
#include "proto.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gearup {

struct RelayLoginParams {
    std::string server_ip;
    uint16_t server_port = 0;
    uint16_t udp_port = 0;  // if 0, defaults to server_port
    std::string username;
    std::string password;
    std::string game_id;
    std::string zone_id;
    std::string server_id;
    std::string game_name;
    std::string zone_name;
    std::string server_name;
    bool request_udp_encrypt = true;
    bool request_tcp_encrypt = false;
    int timeout_sec = 10;
};

struct RelaySessionInfo {
    uint32_t session_id = 0;
    std::string encrypt_method;
    std::string encrypt_key;
    uint8_t xor_key_byte = 0;
    bool udp_encrypt_on = false;
    bool tcp_encrypt_on = false;
    bool use_new_udp_proto = true;
    JsonValue raw_response;
};

// Manages the TCP control session to a GearUP relay node (Tun2ProxySocket in gearup_booster.exe).
// Framing: uint32_be length + ProxyPacket protobuf, with Body encrypted using RC2-128-ECB (PKCS#7)
// and key = adjust_key_size_16("<server_ip>:<server_port>").
class Tun2ProxySession {
public:
    Tun2ProxySession() = default;
    ~Tun2ProxySession();

    Tun2ProxySession(const Tun2ProxySession&) = delete;
    Tun2ProxySession& operator=(const Tun2ProxySession&) = delete;

    bool connect_and_login(const RelayLoginParams& params, std::string* err = nullptr);
    bool set_nonblocking(std::string* err = nullptr);
    bool send_heartbeat(std::string* err = nullptr);

    // Non-blocking drain of incoming ProxyPackets (e.g. heartbeat ACKs).
    // Returns false if peer closed or fatal socket error occurred.
    bool poll_incoming(bool verbose, std::string* err = nullptr);

    void close() noexcept;

    int fd() const noexcept { return fd_; }
    bool active() const noexcept { return fd_ >= 0 && info_.session_id != 0; }
    const RelaySessionInfo& info() const noexcept { return info_; }

    // Pure helper exposed for unit testing.
    static crypto::Rc2Ecb128 make_cipher_for_endpoint(std::string_view ip, uint16_t port) noexcept;

private:
    int fd_ = -1;
    crypto::Rc2Ecb128 cipher_;
    RelaySessionInfo info_{};
    std::vector<uint8_t> rx_buf_;

    bool send_proxy_json(int32_t command, const JsonValue& body, std::string* err);
    bool send_all(std::span<const uint8_t> data, std::string* err);
    bool recv_exact(std::span<uint8_t> data, std::string* err);
};

}  // namespace gearup
