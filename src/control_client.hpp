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

struct SavedSession {
    std::string phone_uid;
    std::string token;
    std::string password;
    std::string channel;
    std::string nickname;
    std::string email;
    std::string machine_id;
    std::string mac_uid;
    int64_t vip = 0;
    int64_t expire_time = 0;

    static std::string default_path();
    static SavedSession load_or_init(const std::string& path = default_path());
    bool save(const std::string& path = default_path(), std::string* err = nullptr) const;
};

struct GameEntry {
    std::string gid;
    std::string name;
    std::string subname;
    std::string search_key;
    std::string search_string;
    std::string default_sid;
    std::string type;
    std::string logo_url;
    std::string card_url;
    std::string bg_url;
    int64_t hot_weight = 0;
};

struct GameZone {
    std::string zid;
    std::string zone_name;
    std::string sid;
    std::string server_name;
    bool is_auto = false;
};

struct RelayNode {
    std::string id;
    std::string name;
    std::string type;
    std::string ip;
    uint16_t port = 0;
    uint16_t tls_port = 0;
    uint16_t quic_port = 0;
    uint16_t udp_port = 0;
    std::string password;
    std::string ingress_name;
    std::string egress_name;
    std::string location;
    int64_t rtt = -1;
    int64_t weight = 0;
    int64_t online = 0;
    int64_t total = 0;
    int64_t vip = 0;
};

struct NodesResult {
    int result_code = -1;
    std::string shared_password;
    std::string acc_token;
    uint16_t default_udp_port = 0;
    std::vector<RelayNode> nodes;
    std::vector<std::string> vpn_cidrs;     // route_table entries with is_vpn=true (normalized IPv4 CIDRs)
    std::vector<std::string> bypass_cidrs;  // route_table entries with is_vpn=false
    std::string game_ping_ip;               // first IP from game_svr_list (e.g. 18.185.151.243)
    uint16_t game_ping_port = 0;
    JsonValue raw_json;
};

// Pure helper: converts IPv4 address + dotted subnet mask (e.g. "18.185.151.0", "255.255.255.0")
// into a normalized public IPv4 CIDR ("18.185.151.0/24"), rejecting invalid/non-contiguous masks and 0.0.0.0/0.
std::optional<std::string> ipv4_mask_to_cidr(std::string_view ip_str, std::string_view mask_str);

// Writes vpn/bypass CIDRs in simple line format ("vpn <cidr>" / "bypass <cidr>") for gearup-tproxy.sh.
bool write_routes_file(const std::string& path,
                       const std::vector<std::string>& vpn_cidrs,
                       const std::vector<std::string>& bypass_cidrs,
                       std::string* err = nullptr);

class ControlClient {
public:
    ControlClient();
    ~ControlClient();

    ControlClient(const ControlClient&) = delete;
    ControlClient& operator=(const ControlClient&) = delete;

    static int32_t default_client_version() noexcept;
    static std::string local_timezone_hours_string();

    void set_client_version(int32_t ver) noexcept { client_version_ = ver; }
    int32_t client_version() const noexcept { return client_version_; }

    // Connects TCP to glg.booster.gearupportal.com:8764 and performs RSA-512 -> Stateful RC4 handshake.
    bool connect_and_handshake(std::string_view host = proto::build_9240::kControlHost,
                               uint16_t port = proto::build_9240::kControlPort,
                               int timeout_sec = 10,
                               std::string* err = nullptr);

    void close() noexcept;
    bool connected() const noexcept { return fd_ >= 0 && rc4_tx_.initialized(); }
    bool auth_initialized() const noexcept { return auth_initialized_; }
    const std::string& ip_region() const noexcept { return ip_region_; }
    const std::string& channel() const noexcept { return channel_; }
    const std::vector<uint8_t>& session_key() const noexcept { return rc4_key_; }

    // Sends an RC4-encrypted ControlPacket JSON RPC and decodes the matching reply JSON.
    std::optional<JsonValue> call_rpc(int32_t command,
                                      const JsonValue& body,
                                      std::string* err = nullptr,
                                      int32_t* out_reply_cmd = nullptr);

    // High-level Control Plane RPCs (build 9240 RE, v9300 live-verified).
    // When force_guest=true or session has no phone_uid/token, performs guest init (skip=true, id=mac_uid).
    std::optional<JsonValue> auth_init(const SavedSession& session,
                                       std::string* err = nullptr,
                                       bool force_guest = false);
    // Automatically performs guest auth_init(95537) first if needed, then sends cmd=95554
    // (retrying once with force="true" on result=409).
    std::optional<JsonValue> login_authcode(std::string_view phone_uid,
                                            std::string_view auth_code,
                                            const SavedSession& session,
                                            std::string* err = nullptr);
    std::optional<std::vector<GameEntry>> get_game_list(std::string* err = nullptr,
                                                        JsonValue* raw_out = nullptr);
    std::optional<std::vector<GameZone>> get_game_zones(std::string_view gid,
                                                        std::string* err = nullptr,
                                                        JsonValue* raw_out = nullptr);
    std::optional<NodesResult> get_acc_nodes(std::string_view uid,
                                             std::string_view gid,
                                             std::string_view sid,
                                             std::string_view time_zone = "",
                                             std::string* err = nullptr,
                                             bool tun2proxy_only = true);
    std::optional<JsonValue> acc_control(std::string_view gid,
                                         std::string_view sid,
                                         std::string_view acc_id,
                                         std::string* err = nullptr);

private:
    int fd_ = -1;
    int32_t client_version_ = proto::build_9240::kClientVersion;
    int32_t next_context_ = 1;
    bool auth_initialized_ = false;
    std::string ip_region_;
    std::string channel_;
    std::vector<uint8_t> rc4_key_;
    crypto::StatefulRc4 rc4_tx_;
    crypto::StatefulRc4 rc4_rx_;

    bool send_all(std::span<const uint8_t> data, std::string* err);
    bool recv_exact(std::span<uint8_t> data, std::string* err);
    std::optional<proto::ControlPacket> recv_packet(std::string* err);
};

}  // namespace gearup
