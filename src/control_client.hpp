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
    std::string default_sid;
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
    uint16_t udp_port = 0;
    std::string password;
    std::string location;
    int64_t rtt = -1;
    int64_t weight = 0;
};

struct NodesResult {
    int result_code = -1;
    std::string shared_password;
    uint16_t default_udp_port = 0;
    std::vector<RelayNode> nodes;
    JsonValue raw_json;
};

class ControlClient {
public:
    ControlClient() = default;
    ~ControlClient();

    ControlClient(const ControlClient&) = delete;
    ControlClient& operator=(const ControlClient&) = delete;

    // Connects TCP to glg.booster.gearupportal.com:8764 and performs RSA-512 -> Stateful RC4 handshake.
    bool connect_and_handshake(std::string_view host = proto::build_9240::kControlHost,
                               uint16_t port = proto::build_9240::kControlPort,
                               int timeout_sec = 10,
                               std::string* err = nullptr);

    void close() noexcept;
    bool connected() const noexcept { return fd_ >= 0 && rc4_tx_.initialized(); }
    const std::vector<uint8_t>& session_key() const noexcept { return rc4_key_; }

    // Sends an RC4-encrypted ControlPacket JSON RPC and decodes the matching reply JSON.
    std::optional<JsonValue> call_rpc(int32_t command,
                                      const JsonValue& body,
                                      std::string* err = nullptr,
                                      int32_t* out_reply_cmd = nullptr);

    // High-level Control Plane RPCs (build 9240).
    std::optional<JsonValue> auth_init(const SavedSession& session, std::string* err = nullptr);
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
                                             std::string_view time_zone = "UTC+0",
                                             std::string* err = nullptr);
    std::optional<JsonValue> acc_control(std::string_view gid,
                                         std::string_view sid,
                                         std::string_view acc_id,
                                         std::string* err = nullptr);

private:
    int fd_ = -1;
    int32_t next_context_ = 1;
    std::vector<uint8_t> rc4_key_;
    crypto::StatefulRc4 rc4_tx_;
    crypto::StatefulRc4 rc4_rx_;

    bool send_all(std::span<const uint8_t> data, std::string* err);
    bool recv_exact(std::span<uint8_t> data, std::string* err);
    std::optional<proto::ControlPacket> recv_packet(std::string* err);
};

}  // namespace gearup
