#include "control_client.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace gearup {

namespace {

std::string generate_hex_id(std::size_t nbytes) {
    std::vector<uint8_t> buf(nbytes);
    crypto::random_bytes(buf);
    return crypto::to_hex(buf);
}

std::string generate_mac_string() {
    std::array<uint8_t, 6> mac{};
    crypto::random_bytes(mac);
    mac[0] = static_cast<uint8_t>((mac[0] & 0xFEu) | 0x02u);  // locally administered unicast
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02X-%02X-%02X-%02X-%02X-%02X",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return buf;
}

uint16_t parse_port_value(const JsonValue* v) {
    if (!v) return 0;
    int64_t p = v->as_int(0);
    if (p <= 0 || p > 65535) return 0;
    return static_cast<uint16_t>(p);
}

void set_bypass_mark_best_effort(int sock) noexcept {
    uint32_t mark = proto::build_9240::kSocketBypassMark;
    (void)::setsockopt(sock, SOL_SOCKET, SO_MARK, &mark, sizeof(mark));
}

bool is_private_or_reserved_ipv4(uint32_t ip_host) noexcept {
    uint8_t a = static_cast<uint8_t>((ip_host >> 24) & 0xFFu);
    uint8_t b = static_cast<uint8_t>((ip_host >> 16) & 0xFFu);
    if (a == 0 || a == 10 || a == 127) return true;
    if (a == 100 && b >= 64 && b <= 127) return true;
    if (a == 169 && b == 254) return true;
    if (a == 172 && b >= 16 && b <= 31) return true;
    if (a == 192 && b == 168) return true;
    if (a >= 224) return true;
    return false;
}

std::vector<std::string> coalesce_cidrs(const std::set<std::string>& cidrs) {
    struct Range { uint64_t start; uint64_t end; };
    std::vector<Range> ranges;
    ranges.reserve(cidrs.size());
    for (const auto& c : cidrs) {
        auto slash = c.find('/');
        if (slash == std::string::npos) continue;
        in_addr a{};
        if (::inet_pton(AF_INET, c.substr(0, slash).c_str(), &a) != 1) continue;
        int prefix = std::atoi(c.substr(slash + 1).c_str());
        if (prefix < 8 || prefix > 32) continue;
        uint64_t size = 1ULL << (32 - prefix);
        uint64_t start = static_cast<uint64_t>(ntohl(a.s_addr)) & ~(size - 1ULL);
        ranges.push_back({start, start + size - 1ULL});
    }
    if (ranges.empty()) return {};
    std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) {
        return a.start != b.start ? a.start < b.start : a.end < b.end;
    });
    std::vector<Range> merged;
    merged.push_back(ranges[0]);
    for (std::size_t i = 1; i < ranges.size(); ++i) {
        if (ranges[i].start <= merged.back().end + 1ULL) {
            merged.back().end = std::max(merged.back().end, ranges[i].end);
        } else {
            merged.push_back(ranges[i]);
        }
    }
    std::vector<std::string> out;
    out.reserve(merged.size());
    for (const auto& r : merged) {
        uint64_t s = r.start;
        while (s <= r.end) {
            uint64_t max_align = (s == 0) ? (1ULL << 32) : (s & (~s + 1ULL));
            uint64_t rem = r.end - s + 1ULL;
            uint64_t step = 1ULL;
            while ((step << 1) <= max_align && (step << 1) <= rem) step <<= 1;
            int prefix = 32;
            uint64_t t = step;
            while (t > 1ULL) { t >>= 1; --prefix; }
            in_addr net_a{};
            net_a.s_addr = htonl(static_cast<uint32_t>(s));
            char buf[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, &net_a, buf, sizeof(buf))) {
                out.push_back(std::string(buf) + "/" + std::to_string(prefix));
            }
            s += step;
        }
    }
    return out;
}

}  // namespace

std::optional<std::string> ipv4_mask_to_cidr(std::string_view ip_str, std::string_view mask_str) {
    in_addr ip_a{};
    in_addr mask_a{};
    std::string ip_s(ip_str);
    std::string mask_s(mask_str);
    if (::inet_pton(AF_INET, ip_s.c_str(), &ip_a) != 1 ||
        ::inet_pton(AF_INET, mask_s.c_str(), &mask_a) != 1) {
        return std::nullopt;
    }

    uint32_t mask = ntohl(mask_a.s_addr);
    if (mask == 0) return std::nullopt;  // Never allow 0.0.0.0/0 from untrusted route_table

    // Verify contiguous leading 1-bits
    uint32_t inv = ~mask;
    if ((inv & (inv + 1u)) != 0) return std::nullopt;

    int prefix = 0;
    uint32_t m = mask;
    while (m & 0x80000000u) {
        ++prefix;
        m <<= 1;
    }
    if (prefix < 8 || prefix > 32) return std::nullopt;

    uint32_t net_host = ntohl(ip_a.s_addr) & mask;
    if (is_private_or_reserved_ipv4(net_host)) return std::nullopt;

    in_addr net_a{};
    net_a.s_addr = htonl(net_host);
    char buf[INET_ADDRSTRLEN]{};
    if (!::inet_ntop(AF_INET, &net_a, buf, sizeof(buf))) return std::nullopt;
    return std::string(buf) + "/" + std::to_string(prefix);
}

bool write_routes_file(const std::string& path,
                       const std::vector<std::string>& vpn_cidrs,
                       const std::vector<std::string>& bypass_cidrs,
                       std::string* err) {
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs) {
        if (err) *err = "Failed to open routes file for write: " + path;
        return false;
    }
    for (const auto& c : vpn_cidrs) {
        ofs << "vpn " << c << "\n";
    }
    for (const auto& c : bypass_cidrs) {
        ofs << "bypass " << c << "\n";
    }
    ofs.flush();
    if (!ofs) {
        if (err) *err = "Failed to flush routes file: " + path;
        return false;
    }
    return true;
}

std::string SavedSession::default_path() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    std::filesystem::path base;
    if (xdg && xdg[0] != '\0') {
        base = std::filesystem::path(xdg);
    } else {
        const char* home = std::getenv("HOME");
        base = home ? (std::filesystem::path(home) / ".config") : std::filesystem::path(".");
    }
    return (base / "gearup-linux" / "session.json").string();
}

SavedSession SavedSession::load_or_init(const std::string& path) {
    SavedSession s;
    std::ifstream ifs(path);
    if (ifs) {
        std::ostringstream ss;
        ss << ifs.rdbuf();
        if (auto j = JsonValue::parse(ss.str()); j && j->is_object()) {
            if (auto* v = j->find("phone_uid")) s.phone_uid = v->as_string();
            if (auto* v = j->find("token")) s.token = v->as_string();
            if (auto* v = j->find("password")) s.password = v->as_string();
            if (auto* v = j->find("channel")) s.channel = v->as_string();
            if (auto* v = j->find("nickname")) s.nickname = v->as_string();
            if (auto* v = j->find("email")) s.email = v->as_string();
            if (auto* v = j->find("machine_id")) s.machine_id = v->as_string();
            if (auto* v = j->find("mac_uid")) s.mac_uid = v->as_string();
            if (auto* v = j->find("vip")) s.vip = v->as_int();
            if (auto* v = j->find("expire_time")) s.expire_time = v->as_int();
        }
    }
    if (s.machine_id.empty()) {
        s.machine_id = generate_hex_id(16);
    }
    if (s.mac_uid.empty()) {
        s.mac_uid = generate_mac_string();
    }
    return s;
}

bool SavedSession::save(const std::string& path, std::string* err) const {
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
        if (ec) {
            if (err) *err = "Failed to create config dir: " + ec.message();
            return false;
        }
        ::chmod(p.parent_path().c_str(), 0700);
    }

    JsonValue j = JsonValue::object();
    j["phone_uid"] = phone_uid;
    j["token"] = token;
    j["password"] = password;
    j["channel"] = channel;
    j["nickname"] = nickname;
    j["email"] = email;
    j["machine_id"] = machine_id;
    j["mac_uid"] = mac_uid;
    j["vip"] = vip;
    j["expire_time"] = expire_time;

    std::string tmp = path + ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::trunc);
        if (!ofs) {
            if (err) *err = "Failed to write " + tmp;
            return false;
        }
        ofs << j.dump(2) << "\n";
        ofs.flush();
        if (!ofs) {
            if (err) *err = "Failed to flush " + tmp;
            return false;
        }
    }
    ::chmod(tmp.c_str(), 0600);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        if (err) *err = "Failed to rename session file: " + ec.message();
        return false;
    }
    ::chmod(path.c_str(), 0600);
    return true;
}

ControlClient::ControlClient() : client_version_(default_client_version()) {}

ControlClient::~ControlClient() {
    close();
}

int32_t ControlClient::default_client_version() noexcept {
    if (const char* env = std::getenv("GEARUP_CLIENT_VERSION"); env && env[0] != '\0') {
        char* end = nullptr;
        long v = std::strtol(env, &end, 10);
        if (end && *end == '\0' && v >= 1000 && v <= 999999) {
            return static_cast<int32_t>(v);
        }
    }
    return proto::build_9240::kClientVersion;
}

std::string ControlClient::local_timezone_hours_string() {
    std::time_t now = std::time(nullptr);
    std::tm lt{};
    if (::localtime_r(&now, &lt) != nullptr) {
        long hours = lt.tm_gmtoff / 3600;
        return std::to_string(hours);
    }
    return "0";
}

void ControlClient::close() noexcept {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    rc4_key_.clear();
    rc4_tx_ = crypto::StatefulRc4{};
    rc4_rx_ = crypto::StatefulRc4{};
    next_context_ = 1;
    auth_initialized_ = false;
    ip_region_.clear();
    channel_.clear();
}

bool ControlClient::send_all(std::span<const uint8_t> data, std::string* err) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd_, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = std::string("send failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) {
            if (err) *err = "send returned 0 (connection closed)";
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool ControlClient::recv_exact(std::span<uint8_t> data, std::string* err) {
    std::size_t got = 0;
    while (got < data.size()) {
        ssize_t n = ::recv(fd_, data.data() + got, data.size() - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = std::string("recv failed: ") + std::strerror(errno);
            return false;
        }
        if (n == 0) {
            if (err) *err = "peer closed connection";
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

std::optional<proto::ControlPacket> ControlClient::recv_packet(std::string* err) {
    uint32_t len_be = 0;
    if (!recv_exact(std::span<uint8_t>(reinterpret_cast<uint8_t*>(&len_be), 4), err)) {
        return std::nullopt;
    }
    uint32_t len = ntohl(len_be);
    if (len == 0 || len > proto::build_9240::kMaxFrameBytes) {
        if (err) *err = "invalid ControlPacket frame length: " + std::to_string(len);
        return std::nullopt;
    }
    std::vector<uint8_t> wire(len);
    if (!recv_exact(wire, err)) {
        return std::nullopt;
    }
    auto pkt = proto::decode_control_packet(wire);
    if (!pkt) {
        if (err) *err = "failed to decode ControlPacket protobuf";
        return std::nullopt;
    }
    return pkt;
}

bool ControlClient::connect_and_handshake(std::string_view host,
                                          uint16_t port,
                                          int timeout_sec,
                                          std::string* err) {
    close();

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    std::string host_s(host);
    std::string port_s = std::to_string(port);
    int gai = ::getaddrinfo(host_s.c_str(), port_s.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        if (err) *err = std::string("getaddrinfo(") + host_s + "): " + ::gai_strerror(gai);
        return false;
    }

    int sock = -1;
    std::string last_err;
    for (addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
        sock = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (sock < 0) {
            last_err = std::strerror(errno);
            continue;
        }
        timeval tv{};
        tv.tv_sec = timeout_sec;
        tv.tv_usec = 0;
        ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int one = 1;
        ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        set_bypass_mark_best_effort(sock);

        if (::connect(sock, ai->ai_addr, ai->ai_addrlen) == 0) {
            break;
        }
        last_err = std::strerror(errno);
        ::close(sock);
        sock = -1;
    }
    ::freeaddrinfo(res);

    if (sock < 0) {
        if (err) *err = "connect to " + host_s + ":" + port_s + " failed: " + last_err;
        return false;
    }
    fd_ = sock;

    // Step 1: Generate 512-bit RSA keypair and send cmd=1 public key body.
    auto rsa = crypto::Rsa512Keypair::generate();
    if (!rsa) {
        if (err) *err = "RSA-512 key generation failed";
        close();
        return false;
    }

    proto::ControlPacket req;
    req.command = proto::build_9240::kCmdHandshake;
    req.version = client_version_;
    req.compress = 0;
    req.body = rsa->build_gearup_pubkey_body();

    auto framed = proto::frame_u32be(proto::encode_control_packet(req));
    if (!send_all(framed, err)) {
        close();
        return false;
    }

    // Step 2: Receive server cmd=1 reply containing 64-byte RSA PKCS#1 v1.5 encrypted RC4 key.
    auto reply = recv_packet(err);
    if (!reply) {
        close();
        return false;
    }
    if (reply->command != proto::build_9240::kCmdHandshake) {
        if (err) *err = "unexpected handshake reply cmd=" + std::to_string(reply->command);
        close();
        return false;
    }

    auto key = rsa->decrypt_pkcs1_v15(reply->body);
    if (!key || key->size() != 16) {
        if (err) {
            *err = "failed to decrypt 16-byte RC4 session key (cipher len=" +
                   std::to_string(reply->body.size()) + ")";
        }
        close();
        return false;
    }

    rc4_key_ = std::move(*key);
    rc4_tx_.init(rc4_key_);
    rc4_rx_.init(rc4_key_);
    next_context_ = 1;
    return true;
}

std::optional<JsonValue> ControlClient::call_rpc(int32_t command,
                                                 const JsonValue& body,
                                                 std::string* err,
                                                 int32_t* out_reply_cmd) {
    if (!connected()) {
        if (err) *err = "ControlClient not connected";
        return std::nullopt;
    }

    std::string json_str = body.dump();
    std::vector<uint8_t> enc_body = rc4_tx_.process(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(json_str.data()), json_str.size()));

    proto::ControlPacket req;
    req.command = command;
    req.context = next_context_++;
    req.version = client_version_;
    req.compress = 0;
    req.body = std::move(enc_body);

    auto framed = proto::frame_u32be(proto::encode_control_packet(req));
    if (!send_all(framed, err)) {
        return std::nullopt;
    }

    auto reply = recv_packet(err);
    if (!reply) {
        return std::nullopt;
    }
    if (out_reply_cmd) *out_reply_cmd = reply->command;

    std::vector<uint8_t> plain = rc4_rx_.process(reply->body);
    if (reply->compress && *reply->compress == 1) {
        auto inflated = crypto::zlib_decompress(plain);
        if (!inflated) {
            if (err) *err = "zlib decompression failed for cmd=" + std::to_string(reply->command);
            return std::nullopt;
        }
        plain = std::move(*inflated);
    }

    std::string_view text(reinterpret_cast<const char*>(plain.data()), plain.size());
    std::string jerr;
    auto parsed = JsonValue::parse(text, &jerr);
    if (!parsed) {
        if (err) {
            *err = "RPC reply JSON parse error (" + jerr + "), raw: " +
                   std::string(text.substr(0, std::min<std::size_t>(256, text.size())));
        }
        return std::nullopt;
    }
    return parsed;
}

std::optional<JsonValue> ControlClient::auth_init(const SavedSession& session,
                                                  std::string* err,
                                                  bool force_guest) {
    // Matches MakeAuthJson @ gearup_booster.exe 0x5cf630..0x5d00d0:
    // - "skip" and "token" are mutually exclusive (0x5cfb72..0x5cfc3d).
    // - "code" is omitted when empty (0x5cfade).
    // - os_ver = major*100 + minor (1000 for Win10), os_lang = Windows LANGID int (1033),
    //   time_zone = integer hours string ("3"), ie = "11", channel = "".
    const bool is_guest = force_guest || session.phone_uid.empty() || session.token.empty();
    const std::string mac = session.mac_uid.empty() ? "00-00-00-00-00-00" : session.mac_uid;

    JsonValue body = JsonValue::object();
    body["id"] = is_guest ? mac : session.phone_uid;
    body["machine"] = session.machine_id;
    body["lang"] = "en";
    body["gclid"] = "";
    body["mac"] = mac;
    if (is_guest) {
        body["skip"] = true;
    } else {
        body["token"] = session.token;
    }
    body["check_version"] = is_guest;
    body["os_ver"] = 1000;
    body["os_bit"] = 64;
    body["os_lang"] = 1033;
    body["time_zone"] = local_timezone_hours_string();
    body["ie"] = "11";
    body["channel"] = "";
    body["appsflyer_id"] = "";

    auto resp = call_rpc(proto::build_9240::kCmdAuthInit, body, err);
    if (resp) {
        int res = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
        if (res == 0 || res == 200) {
            auth_initialized_ = true;
            if (auto* v = resp->find("ip_region"); v && !v->as_string().empty()) {
                ip_region_ = v->as_string();
            }
            if (auto* v = resp->find("channel"); v && !v->as_string().empty()) {
                channel_ = v->as_string();
            }
        }
    }
    return resp;
}

std::optional<JsonValue> ControlClient::login_authcode(std::string_view phone_uid,
                                                       std::string_view auth_code,
                                                       const SavedSession& session,
                                                       std::string* err) {
    // Control Plane rejects cmd=95554 with result=405 unless cmd=95537 (guest AuthInit) succeeded
    // on this TCP session first (verified live & matches auth_form_v40.cpp startup sequence).
    if (!auth_initialized_) {
        auto init_resp = auth_init(session, err, /*force_guest=*/true);
        if (!init_resp) return std::nullopt;
        int init_res = init_resp->find("result") ? static_cast<int>(init_resp->find("result")->as_int(-1)) : -1;
        if (init_res != 0 && init_res != 200) {
            if (err) {
                *err = "guest auth_init(95537) before login failed (result=" +
                       std::to_string(init_res) + ", client_version=" +
                       std::to_string(client_version_) + "): " + init_resp->dump();
            }
            return std::nullopt;
        }
    }

    // Matches MakeLoginJson @ gearup_booster.exe 0x5d0600..0x5d08eb & login_form_v40.cpp @ 0x47d944.
    // First attempt omits "force"; on result=409 (active on another device, 0x47a63c), retry with force="true".
    auto send_login = [&](bool force) -> std::optional<JsonValue> {
        JsonValue body = JsonValue::object();
        body["phone_uid"] = std::string(phone_uid);
        body["auth_code"] = std::string(auth_code);
        body["mac_uid"] = session.mac_uid.empty() ? "00-00-00-00-00-00" : session.mac_uid;
        body["machine"] = session.machine_id;
        if (force) {
            body["force"] = "true";
        }
        return call_rpc(proto::build_9240::kCmdLogin, body, err);
    };

    auto resp = send_login(false);
    if (!resp) return std::nullopt;
    int res = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (res == 409) {
        resp = send_login(true);
    }
    return resp;
}

std::optional<std::vector<GameEntry>> ControlClient::get_game_list(std::string* err,
                                                                   JsonValue* raw_out) {
    // Matches cmd=95539 GetGameList @ gearup_booster.exe 0x5d00e0:
    // list_timestamp MUST be a string (0x76bd20) and launch_flag MUST be a bool (0x76bd90).
    JsonValue req = JsonValue::object();
    req["dummy"] = "dummy";
    req["list_timestamp"] = "";
    req["launch_flag"] = true;

    auto resp = call_rpc(proto::build_9240::kCmdGetGameList, req, err);
    if (!resp) return std::nullopt;
    if (raw_out) *raw_out = *resp;

    int res_code = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (res_code != 0 && res_code != 200) {
        if (err) *err = "GetGameList returned result=" + std::to_string(res_code) + ": " + resp->dump();
        return std::nullopt;
    }

    std::vector<GameEntry> games;
    if (const auto* arr = resp->find("array"); arr && arr->is_array()) {
        games.reserve(arr->as_array().size());
        for (const auto& item : arr->as_array()) {
            if (!item.is_object()) continue;
            GameEntry g;
            if (auto* v = item.find("gid")) g.gid = v->as_string();
            if (auto* v = item.find("name")) g.name = v->as_string();
            if (auto* v = item.find("subname")) g.subname = v->as_string();
            if (auto* v = item.find("search_key")) g.search_key = v->as_string();
            if (auto* v = item.find("search_string")) g.search_string = v->as_string();
            if (auto* v = item.find("default_game_server_id")) g.default_sid = v->as_string();
            if (auto* v = item.find("type")) g.type = v->as_string();
            if (auto* v = item.find("logo_url")) g.logo_url = v->as_string();
            if (auto* v = item.find("card_url")) g.card_url = v->as_string();
            if (auto* v = item.find("bg_url")) g.bg_url = v->as_string();
            if (auto* v = item.find("hot_weight")) g.hot_weight = v->as_int(0);
            if (!g.gid.empty()) games.push_back(std::move(g));
        }
    }

    // Prioritize PC ("client") games sorted by hot_weight descending so popular PC games appear first.
    std::stable_sort(games.begin(), games.end(), [](const GameEntry& a, const GameEntry& b) {
        bool a_pc = (a.type == "client");
        bool b_pc = (b.type == "client");
        if (a_pc != b_pc) return a_pc > b_pc;
        if (a.hot_weight != b.hot_weight) return a.hot_weight > b.hot_weight;
        return a.name < b.name;
    });
    return games;
}

std::optional<std::vector<GameZone>> ControlClient::get_game_zones(std::string_view gid,
                                                                   std::string* err,
                                                                   JsonValue* raw_out) {
    // Matches cmd=95540 GetGameZones @ gearup_booster.exe 0x5d0260 & parser 0x5db20d
    JsonValue req = JsonValue::object();
    req["gid"] = std::string(gid);

    auto resp = call_rpc(proto::build_9240::kCmdGetGameZones, req, err);
    if (!resp) return std::nullopt;
    if (raw_out) *raw_out = *resp;

    int res_code = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (res_code != 0 && res_code != 200) {
        if (err) *err = "GetGameZones returned result=" + std::to_string(res_code) + ": " + resp->dump();
        return std::nullopt;
    }

    std::vector<GameZone> out;
    if (const auto* arr = resp->find("array"); arr && arr->is_array()) {
        for (const auto& zone : arr->as_array()) {
            if (!zone.is_object()) continue;
            std::string zid = zone.find("zid") ? zone.find("zid")->as_string() : "";
            std::string zname = zone.find("name") ? zone.find("name")->as_string() : "";
            if (const auto* sub = zone.find("array"); sub && sub->is_array() && !sub->as_array().empty()) {
                for (const auto& srv : sub->as_array()) {
                    if (!srv.is_object()) continue;
                    GameZone gz;
                    gz.zid = zid;
                    gz.zone_name = zname;
                    if (auto* v = srv.find("sid")) gz.sid = v->as_string();
                    if (auto* v = srv.find("name")) gz.server_name = v->as_string();
                    if (auto* v = srv.find("isAuto")) gz.is_auto = v->as_bool();
                    out.push_back(std::move(gz));
                }
            } else {
                GameZone gz;
                gz.zid = zid;
                gz.zone_name = zname;
                if (auto* v = zone.find("sid")) gz.sid = v->as_string();
                if (auto* v = zone.find("isAuto")) gz.is_auto = v->as_bool();
                out.push_back(std::move(gz));
            }
        }
    }
    return out;
}

std::optional<NodesResult> ControlClient::get_acc_nodes(std::string_view uid,
                                                        std::string_view gid,
                                                        std::string_view sid,
                                                        std::string_view time_zone,
                                                        std::string* err,
                                                        bool tun2proxy_only) {
    // Matches cmd=95541 GetAccNodes @ gearup_booster.exe 0x5d08f0..0x5d0c9e:
    // platform_config is an optional object map populated only when per-platform ints exist
    // (sending a string causes {"result":500}; omitting it matches 0x5d0b80..0x5d0c21).
    JsonValue req = JsonValue::object();
    req["uid"] = std::string(uid);
    req["gid"] = std::string(gid);
    req["sid"] = std::string(sid);
    req["time_zone"] = time_zone.empty() ? local_timezone_hours_string() : std::string(time_zone);

    auto resp = call_rpc(proto::build_9240::kCmdGetAccNodes, req, err);
    if (!resp) return std::nullopt;

    NodesResult out;
    out.raw_json = *resp;
    out.result_code = resp->find("result") ? static_cast<int>(resp->find("result")->as_int(-1)) : -1;
    if (auto* v = resp->find("password")) out.shared_password = v->as_string();
    if (auto* v = resp->find("acc_token")) out.acc_token = v->as_string();
    out.default_udp_port = parse_port_value(resp->find("udp"));

    std::vector<RelayNode> all_nodes;
    std::vector<RelayNode> t2p_nodes;
    if (const auto* arr = resp->find("array"); arr && arr->is_array()) {
        all_nodes.reserve(arr->as_array().size());
        for (const auto& item : arr->as_array()) {
            if (!item.is_object()) continue;
            RelayNode n;
            if (auto* v = item.find("id")) n.id = v->as_string();
            if (auto* v = item.find("name")) n.name = v->as_string();
            if (auto* v = item.find("type")) n.type = v->as_string();
            if (auto* v = item.find("ip")) n.ip = v->as_string();
            n.port = parse_port_value(item.find("port"));
            n.tls_port = parse_port_value(item.find("tls_port"));
            n.quic_port = parse_port_value(item.find("quic_port"));
            n.udp_port = parse_port_value(item.find("udp"));
            if (n.udp_port == 0) n.udp_port = out.default_udp_port ? out.default_udp_port : n.port;
            if (auto* v = item.find("password"); v && !v->as_string().empty()) {
                n.password = v->as_string();
            } else {
                n.password = out.shared_password;
            }
            if (auto* v = item.find("ingress_name")) n.ingress_name = v->as_string();
            if (auto* v = item.find("egress_name")) n.egress_name = v->as_string();
            if (auto* v = item.find("location")) n.location = v->as_string();
            if (n.location.empty()) {
                if (!n.ingress_name.empty() && n.ingress_name != "Auto" && !n.egress_name.empty()) {
                    n.location = n.ingress_name + " -> " + n.egress_name;
                } else if (!n.egress_name.empty()) {
                    n.location = n.egress_name;
                } else {
                    n.location = n.ingress_name;
                }
            }
            if (auto* v = item.find("rtt")) n.rtt = v->as_int(-1);
            if (auto* v = item.find("weight")) n.weight = v->as_int(0);
            if (auto* v = item.find("online")) n.online = v->as_int(0);
            if (auto* v = item.find("total")) n.total = v->as_int(0);
            if (auto* v = item.find("vip")) n.vip = v->as_int(0);
            if (!n.ip.empty() && n.port != 0) {
                if (n.type == "tun2proxy") {
                    t2p_nodes.push_back(n);
                }
                all_nodes.push_back(std::move(n));
            }
        }
    }

    auto sort_nodes = [](std::vector<RelayNode>& vec) {
        std::sort(vec.begin(), vec.end(), [](const RelayNode& a, const RelayNode& b) {
            bool a_t2p = (a.type == "tun2proxy");
            bool b_t2p = (b.type == "tun2proxy");
            if (a_t2p != b_t2p) return a_t2p > b_t2p;
            int64_t ra = (a.rtt >= 0) ? a.rtt : 999999;
            int64_t rb = (b.rtt >= 0) ? b.rtt : 999999;
            if (ra != rb) return ra < rb;
            if (a.weight != b.weight) return a.weight > b.weight;
            return a.id < b.id;
        });
    };

    if (tun2proxy_only && !t2p_nodes.empty()) {
        sort_nodes(t2p_nodes);
        out.nodes = std::move(t2p_nodes);
    } else {
        sort_nodes(all_nodes);
        out.nodes = std::move(all_nodes);
    }

    // Parse route_table (is_vpn=true -> vpn_cidrs, is_vpn=false -> bypass_cidrs)
    std::set<std::string> vpn_set;
    std::set<std::string> bypass_set;
    if (const auto* rt = resp->find("route_table"); rt && rt->is_array()) {
        for (const auto& entry : rt->as_array()) {
            if (!entry.is_object()) continue;
            auto* ip_v = entry.find("ip");
            auto* mask_v = entry.find("mask");
            if (!ip_v || !mask_v) continue;
            auto cidr = ipv4_mask_to_cidr(ip_v->as_string(), mask_v->as_string());
            if (!cidr) continue;
            bool is_vpn = entry.find("is_vpn") ? entry.find("is_vpn")->as_bool(true) : true;
            if (is_vpn) {
                vpn_set.insert(*cidr);
            } else {
                bypass_set.insert(*cidr);
            }
        }
    }

    // Parse game_svr_list (format "ip:port:proto", e.g. "18.185.151.243:9999:2")
    if (const auto* gsl = resp->find("game_svr_list"); gsl && gsl->is_array()) {
        for (const auto& entry : gsl->as_array()) {
            std::string s = entry.as_string();
            auto c1 = s.find(':');
            std::string ip_part = (c1 == std::string::npos) ? s : s.substr(0, c1);
            if (auto cidr = ipv4_mask_to_cidr(ip_part, "255.255.255.255")) {
                vpn_set.insert(*cidr);
                if (out.game_ping_ip.empty()) {
                    out.game_ping_ip = ip_part;
                    if (c1 != std::string::npos) {
                        auto c2 = s.find(':', c1 + 1);
                        std::string pstr = s.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
                        long pv = std::strtol(pstr.c_str(), nullptr, 10);
                        if (pv > 0 && pv <= 65535) out.game_ping_port = static_cast<uint16_t>(pv);
                    }
                }
            }
        }
    }

    out.vpn_cidrs = coalesce_cidrs(vpn_set);
    out.bypass_cidrs = coalesce_cidrs(bypass_set);
    return out;
}

std::optional<JsonValue> ControlClient::acc_control(std::string_view gid,
                                                    std::string_view sid,
                                                    std::string_view acc_id,
                                                    std::string* err) {
    // Matches cmd=95556 StartAcc/StopAcc @ gearup_booster.exe 0x5d0f30 / 0x5d1180
    JsonValue req = JsonValue::object();
    req["gid"] = std::string(gid);
    req["sid"] = std::string(sid);
    req["acc_id"] = std::string(acc_id);
    return call_rpc(proto::build_9240::kCmdAccControl, req, err);
}

}  // namespace gearup
