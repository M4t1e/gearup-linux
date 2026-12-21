#include "control_client.hpp"
#include "crypto.hpp"
#include "http_oauth.hpp"
#include "json.hpp"
#include "proto.hpp"
#include "relay_session.hpp"
#include "tunnel_daemon.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace gearup;

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool parse_u16(std::string_view s, uint16_t& out) {
    if (s.empty()) return false;
    uint32_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10u + static_cast<uint32_t>(c - '0');
        if (v > 65535u) return false;
    }
    if (v == 0) return false;
    out = static_cast<uint16_t>(v);
    return true;
}

void print_usage(const char* argv0) {
    std::cout
        << "gearup-linux - Native Linux interoperability client for GearUP Booster PC (protocol v"
        << ControlClient::default_client_version() << ", RE build "
        << proto::build_9240::kBinaryProvenanceVersion << ")\n\n"
        << "Usage: " << argv0 << " <command> [options]\n\n"
        << "Commands:\n"
        << "  test-handshake            Live RSA-512 -> RC4 -> 95537 -> 95539 test against glg.booster.gearupportal.com:8764\n"
        << "  oauth-urls                Fetch live OAuth login URLs from win.booster.gearupportal.com\n"
        << "  login [--provider P]      Browser OAuth login (google|steam|discord|vk|all) and save session\n"
        << "  login-email <email>       Email verification code login and save session\n"
        << "  status                    Show saved session metadata (without secrets)\n"
        << "  games [--search Q]        List/search games via cmd=95539 (works logged in or guest)\n"
        << "  zones --gid <id>          List zones/servers for a game via cmd=95540 (works logged in or guest)\n"
        << "  nodes --gid <g> --sid <s> List relay nodes via cmd=95541 [--limit N] [--all-types] [--raw]\n"
        << "  routes --gid <g> --sid <s> [--out FILE] Export game route_table CIDRs for multi-window TPROXY\n"
        << "  boost --gid <g> --sid <s> Connect relay and start Linux TPROXY daemon (needs CAP_NET_ADMIN / sudo)\n"
        << "        [--session-file PATH] [--node-index N] [--node-ip IP --node-port P --node-udp-port U --acc-id ID]\n"
        << "        [--zone-id Z --game-name GN --zone-name ZN --server-name SN --node-pass PW]\n"
        << "        [--listen-tcp 19800] [--listen-udp 19801] [--stats-interval SEC] [--exit-on-stdin-eof] [--verbose]\n"
        << "  relay --server-ip IP --server-port P --user U --pass PW [--udp-port U]\n"
        << "        [--gid G] [--sid S] [--listen-tcp 19800] [--listen-udp 19801] [--exit-on-stdin-eof] [--verbose]\n"
        << "  raw-rpc --cmd N --body JSON [--auth]  Send raw Control Plane JSON RPC (diagnostic)\n";
}

bool ensure_authenticated_control(ControlClient& ctrl,
                                  SavedSession& session,
                                  const std::string& session_path,
                                  std::string* err,
                                  bool require_account = false) {
    const bool has_account = !session.phone_uid.empty() && !session.token.empty();
    if (require_account && !has_account) {
        if (err) *err = "No saved account session. Run 'gearup-linux login' first.";
        return false;
    }
    if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, err)) {
        return false;
    }
    auto auth_resp = ctrl.auth_init(session, err);
    if (!auth_resp) return false;

    int res = auth_resp->find("result") ? static_cast<int>(auth_resp->find("result")->as_int(-1)) : -1;
    if (res != 0 && res != 200) {
        if (err) {
            *err = "Control Plane auth_init(95537) failed (result=" + std::to_string(res) +
                   ", ver=" + std::to_string(ctrl.client_version()) +
                   "). Run 'gearup-linux login' first. Raw: " + auth_resp->dump();
        }
        return false;
    }

    if (has_account) {
        if (auto* v = auth_resp->find("token"); v && !v->as_string().empty()) session.token = v->as_string();
        if (auto* v = auth_resp->find("password"); v && !v->as_string().empty()) session.password = v->as_string();
        if (auto* v = auth_resp->find("channel"); v && !v->as_string().empty()) session.channel = v->as_string();
        if (auto* v = auth_resp->find("vip")) session.vip = v->as_int(session.vip);
        if (auto* v = auth_resp->find("expire_time")) session.expire_time = v->as_int(session.expire_time);
        if (auto* v = auth_resp->find("nickname"); v && !v->as_string().empty()) session.nickname = v->as_string();
        if (session_path == SavedSession::default_path()) {
            session.save(session_path);
        }
    }
    return true;
}

void update_session_from_login_json(SavedSession& session, const JsonValue& resp, std::string_view phone_uid) {
    if (!phone_uid.empty()) session.phone_uid = std::string(phone_uid);
    if (auto* v = resp.find("token"); v && !v->as_string().empty()) session.token = v->as_string();
    if (auto* v = resp.find("password"); v && !v->as_string().empty()) session.password = v->as_string();
    if (auto* v = resp.find("channel"); v && !v->as_string().empty()) session.channel = v->as_string();
    if (auto* v = resp.find("nickname"); v && !v->as_string().empty()) session.nickname = v->as_string();
    if (auto* v = resp.find("email"); v && !v->as_string().empty()) session.email = v->as_string();
    if (auto* v = resp.find("vip")) session.vip = v->as_int(session.vip);
    if (auto* v = resp.find("expire_time")) session.expire_time = v->as_int(session.expire_time);
}

int cmd_test_handshake() {
    ControlClient ctrl;
    std::string err;
    std::cout << "[handshake] Connecting to " << proto::build_9240::kControlHost << ":"
              << proto::build_9240::kControlPort << " (client_version="
              << ctrl.client_version() << ")...\n";
    if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
        std::cerr << "[handshake] FAIL: " << err << "\n";
        return 1;
    }
    std::cout << "[handshake] OK! Decrypted 16-byte RC4 session key ("
              << ctrl.session_key().size() << " bytes).\n";

    SavedSession guest = SavedSession::load_or_init();
    auto r1 = ctrl.auth_init(guest, &err, /*force_guest=*/true);
    if (!r1) {
        std::cerr << "[handshake] Stateful RC4 RPC(95537) failed: " << err << "\n";
        return 1;
    }
    int res1 = r1->find("result") ? static_cast<int>(r1->find("result")->as_int(-1)) : -1;
    std::string region = r1->find("ip_region") ? r1->find("ip_region")->as_string() : "";
    std::cout << "[handshake] RPC #1 cmd=95537 (guest AuthInit): result=" << res1
              << (region.empty() ? "" : (" ip_region=" + region)) << "\n";
    if (res1 != 0 && res1 != 200) {
        std::cerr << "[handshake] Raw 95537 reply: " << r1->dump() << "\n";
        return 1;
    }

    auto games = ctrl.get_game_list(&err);
    if (!games) {
        std::cerr << "[handshake] RPC #2 cmd=95539 (GetGameList) failed: " << err << "\n";
        return 1;
    }
    std::cout << "[handshake] RPC #2 cmd=95539 (GetGameList): OK! total_games=" << games->size() << "\n";
    return 0;
}

int cmd_oauth_urls() {
    std::string err;
    auto urls = oauth::fetch_oauth_urls(&err);
    if (!urls) {
        std::cerr << "[oauth] FAIL: " << err << "\n";
        return 1;
    }
    std::cout << "[oauth] OK! area=" << urls->area << " token_len=" << urls->token.size() << "\n";
    for (const auto& [name, u] : urls->provider_urls) {
        std::cout << "  " << name << ": " << u << "\n";
    }
    return 0;
}

int cmd_login(int argc, char** argv) {
    std::string provider = "all";
    for (int i = 2; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--provider" && i + 1 < argc) {
            provider = to_lower(argv[++i]);
        }
    }

    std::string err;
    auto urls = oauth::fetch_oauth_urls(&err);
    if (!urls) {
        std::cerr << "[login] Failed to fetch OAuth URLs: " << err << "\n";
        return 1;
    }

    std::cout << "Open one of the login URLs below in your browser and sign in with your GearUP account:\n\n";
    bool printed = false;
    for (const auto& [name, u] : urls->provider_urls) {
        if (provider == "all" || provider == name) {
            std::cout << "  [" << name << "] " << u << "\n";
            printed = true;
        }
    }
    if (!printed) {
        std::cerr << "[login] Provider '" << provider << "' not found; available providers:\n";
        for (const auto& [name, u] : urls->provider_urls) {
            std::cerr << "  " << name << "\n";
        }
        return 1;
    }

    std::cout << "\nWaiting for browser login completion (polling up to 5 minutes)...\n";
    oauth::OAuthStatus done;
    for (int attempt = 0; attempt < 150; ++attempt) {
        auto st = oauth::poll_oauth_status(urls->token, &err);
        if (st && st->completed) {
            done = *st;
            break;
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }

    if (!done.completed) {
        std::cerr << "[login] Timed out waiting for OAuth callback.\n";
        return 1;
    }

    std::cout << "[login] Browser auth received! Completing Control Plane login (cmd=95554)...\n";
    SavedSession session = SavedSession::load_or_init();
    ControlClient ctrl;
    if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
        std::cerr << "[login] Control Plane handshake failed: " << err << "\n";
        return 1;
    }

    auto login_resp = ctrl.login_authcode(done.mobile, done.mcode, session, &err);
    if (!login_resp) {
        std::cerr << "[login] cmd=95554 failed: " << err << "\n";
        return 1;
    }

    int res = login_resp->find("result") ? static_cast<int>(login_resp->find("result")->as_int(-1)) : -1;
    if (res != 0 && res != 200) {
        std::cerr << "[login] Server rejected login (result=" << res << "): " << login_resp->dump() << "\n";
        return 1;
    }

    update_session_from_login_json(session, *login_resp, done.mobile);
    // Run auth_init(95537) immediately so token/vip/password fields are populated
    if (auto auth_resp = ctrl.auth_init(session)) {
        update_session_from_login_json(session, *auth_resp, session.phone_uid);
    }

    if (!session.save(SavedSession::default_path(), &err)) {
        std::cerr << "[login] Failed to save session: " << err << "\n";
        return 1;
    }

    std::cout << "[login] Success! Saved session to " << SavedSession::default_path()
              << " (uid=" << session.phone_uid << ", vip=" << session.vip << ")\n";
    return 0;
}

int cmd_login_email(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: gearup-linux login-email <email>\n";
        return 2;
    }
    std::string email = argv[2];
    std::string err;
    if (!oauth::send_email_code(email, &err)) {
        std::cerr << "[login-email] Failed to send code: " << err << "\n";
        return 1;
    }
    std::cout << "Verification code sent to " << email << ". Enter code: ";
    std::string code;
    if (!std::getline(std::cin, code) || code.empty()) {
        std::cerr << "Aborted.\n";
        return 1;
    }

    auto vr = oauth::verify_email_code(email, code, &err);
    if (!vr.ok) {
        std::cerr << "[login-email] Verification failed (api_code=" << vr.api_code << "): "
                  << (err.empty() ? vr.message : err) << "\n";
        return 1;
    }

    SavedSession session = SavedSession::load_or_init();
    ControlClient ctrl;
    if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
        std::cerr << "[login-email] Handshake failed: " << err << "\n";
        return 1;
    }
    auto login_resp = ctrl.login_authcode(vr.mobile, vr.mcode, session, &err);
    if (!login_resp) {
        std::cerr << "[login-email] cmd=95554 failed: " << err << "\n";
        return 1;
    }
    int res = login_resp->find("result") ? static_cast<int>(login_resp->find("result")->as_int(-1)) : -1;
    if (res != 0 && res != 200) {
        std::cerr << "[login-email] Server rejected login (result=" << res << "): " << login_resp->dump() << "\n";
        return 1;
    }
    update_session_from_login_json(session, *login_resp, vr.mobile);
    if (auto auth_resp = ctrl.auth_init(session)) {
        update_session_from_login_json(session, *auth_resp, session.phone_uid);
    }
    if (!session.save(SavedSession::default_path(), &err)) {
        std::cerr << "[login-email] Failed to save session: " << err << "\n";
        return 1;
    }
    std::cout << "[login-email] Success! Saved session to " << SavedSession::default_path() << "\n";
    return 0;
}

int cmd_status() {
    std::string path = SavedSession::default_path();
    SavedSession s = SavedSession::load_or_init(path);
    std::cout << "Session file: " << path << "\n"
              << "  logged_in:  " << (!s.phone_uid.empty() && !s.token.empty() ? "yes" : "no") << "\n"
              << "  uid:        " << (s.phone_uid.empty() ? "(unset)" : s.phone_uid) << "\n"
              << "  nickname:   " << (s.nickname.empty() ? "(unset)" : s.nickname) << "\n"
              << "  vip:        " << s.vip << "\n"
              << "  expire_ts:  " << s.expire_time << "\n"
              << "  machine_id: " << s.machine_id << "\n";
    return 0;
}

int cmd_games(int argc, char** argv) {
    std::string search;
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--search" && i + 1 < argc) {
            search = to_lower(argv[++i]);
        }
    }

    std::string spath = SavedSession::default_path();
    SavedSession session = SavedSession::load_or_init(spath);
    ControlClient ctrl;
    std::string err;
    if (!ensure_authenticated_control(ctrl, session, spath, &err)) {
        std::cerr << "[games] " << err << "\n";
        return 1;
    }

    auto games = ctrl.get_game_list(&err);
    if (!games) {
        std::cerr << "[games] " << err << "\n";
        return 1;
    }

    std::size_t shown = 0;
    for (const auto& g : *games) {
        if (!search.empty()) {
            std::string hay = to_lower(g.name + " " + g.subname + " " + g.search_key + " " +
                                       g.search_string + " " + g.gid);
            if (hay.find(search) == std::string::npos) continue;
        }
        std::cout << "gid=" << g.gid << "  name=\"" << g.name << "\"";
        if (!g.subname.empty()) std::cout << " (" << g.subname << ")";
        if (!g.type.empty()) std::cout << " [" << g.type << "]";
        if (!g.default_sid.empty()) std::cout << "  default_sid=" << g.default_sid;
        std::cout << "\n";
        ++shown;
    }
    std::cout << "Total matched: " << shown << " / " << games->size() << "\n";
    return 0;
}

int cmd_zones(int argc, char** argv) {
    std::string gid;
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--gid" && i + 1 < argc) gid = argv[++i];
    }
    if (gid.empty()) {
        std::cerr << "Usage: gearup-linux zones --gid <gid>\n";
        return 2;
    }

    std::string spath = SavedSession::default_path();
    SavedSession session = SavedSession::load_or_init(spath);
    ControlClient ctrl;
    std::string err;
    if (!ensure_authenticated_control(ctrl, session, spath, &err)) {
        std::cerr << "[zones] " << err << "\n";
        return 1;
    }

    auto zones = ctrl.get_game_zones(gid, &err);
    if (!zones) {
        std::cerr << "[zones] " << err << "\n";
        return 1;
    }
    for (const auto& z : *zones) {
        std::cout << "sid=" << z.sid << "  zone=\"" << z.zone_name
                  << "\"  server=\"" << z.server_name << "\""
                  << (z.is_auto ? " [auto]" : "") << "\n";
    }
    return 0;
}

int cmd_nodes(int argc, char** argv) {
    std::string gid;
    std::string sid;
    bool raw = false;
    bool all_types = false;
    std::size_t limit = 30;
    for (int i = 2; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--gid" && i + 1 < argc) gid = argv[++i];
        else if (a == "--sid" && i + 1 < argc) sid = argv[++i];
        else if (a == "--raw") raw = true;
        else if (a == "--all-types") all_types = true;
        else if (a == "--limit" && i + 1 < argc) limit = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    }
    if (gid.empty() || sid.empty()) {
        std::cerr << "Usage: gearup-linux nodes --gid <gid> --sid <sid> [--limit N] [--all-types] [--raw]\n";
        return 2;
    }

    std::string spath = SavedSession::default_path();
    SavedSession session = SavedSession::load_or_init(spath);
    ControlClient ctrl;
    std::string err;
    if (!ensure_authenticated_control(ctrl, session, spath, &err)) {
        std::cerr << "[nodes] " << err << "\n";
        return 1;
    }

    const std::string& uid = session.phone_uid.empty() ? session.mac_uid : session.phone_uid;
    auto res = ctrl.get_acc_nodes(uid, gid, sid, "", &err, !all_types);
    if (!res) {
        std::cerr << "[nodes] " << err << "\n";
        return 1;
    }
    if (raw) {
        std::cout << res->raw_json.dump(2) << "\n";
        return 0;
    }
    std::cout << "result=" << res->result_code << " default_udp=" << res->default_udp_port
              << " nodes=" << res->nodes.size()
              << (all_types ? " (all types)" : " (tun2proxy sorted by rtt)") << "\n";
    std::size_t show_count = (limit == 0 || limit > res->nodes.size()) ? res->nodes.size() : limit;
    for (std::size_t i = 0; i < show_count; ++i) {
        const auto& n = res->nodes[i];
        std::cout << "[" << i << "] id=" << n.id << " name=\"" << n.name
                  << "\" type=" << n.type << " ip=" << n.ip
                  << " port=" << n.port << " udp=" << n.udp_port
                  << " loc=\"" << n.location << "\" rtt=" << n.rtt << "\n";
    }
    if (show_count < res->nodes.size()) {
        std::cout << "... showing " << show_count << " / " << res->nodes.size()
                  << " (use --limit 0 to print all)\n";
    }
    return 0;
}

int cmd_routes(int argc, char** argv) {
    std::string gid;
    std::string sid;
    std::string out_path;
    std::string session_file = SavedSession::default_path();
    for (int i = 2; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--gid" && i + 1 < argc) gid = argv[++i];
        else if (a == "--sid" && i + 1 < argc) sid = argv[++i];
        else if (a == "--out" && i + 1 < argc) out_path = argv[++i];
        else if (a == "--session-file" && i + 1 < argc) session_file = argv[++i];
    }
    if (gid.empty() || sid.empty()) {
        std::cerr << "Usage: gearup-linux routes --gid <gid> --sid <sid> [--out FILE] [--session-file PATH]\n";
        return 2;
    }

    SavedSession session = SavedSession::load_or_init(session_file);
    ControlClient ctrl;
    std::string err;
    if (!ensure_authenticated_control(ctrl, session, session_file, &err)) {
        std::cerr << "[routes] " << err << "\n";
        return 1;
    }

    const std::string& uid = session.phone_uid.empty() ? session.mac_uid : session.phone_uid;
    auto res = ctrl.get_acc_nodes(uid, gid, sid, "", &err, true);
    if (!res) {
        std::cerr << "[routes] " << err << "\n";
        return 1;
    }

    if (!out_path.empty()) {
        if (!write_routes_file(out_path, res->vpn_cidrs, res->bypass_cidrs, &err)) {
            std::cerr << "[routes] " << err << "\n";
            return 1;
        }
        std::cout << "[routes] Wrote " << res->vpn_cidrs.size() << " vpn CIDRs and "
                  << res->bypass_cidrs.size() << " bypass CIDRs to " << out_path << "\n";
        return 0;
    }

    for (const auto& c : res->vpn_cidrs) std::cout << "vpn " << c << "\n";
    for (const auto& c : res->bypass_cidrs) std::cout << "bypass " << c << "\n";
    return 0;
}

int cmd_relay(int argc, char** argv) {
    RelayLoginParams lp;
    TunnelConfig tc;
    for (int i = 2; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--server-ip" && i + 1 < argc) lp.server_ip = argv[++i];
        else if (a == "--server-port" && i + 1 < argc) { if (!parse_u16(argv[++i], lp.server_port)) return 2; }
        else if (a == "--udp-port" && i + 1 < argc) { if (!parse_u16(argv[++i], lp.udp_port)) return 2; }
        else if (a == "--user" && i + 1 < argc) lp.username = argv[++i];
        else if (a == "--pass" && i + 1 < argc) lp.password = argv[++i];
        else if (a == "--gid" && i + 1 < argc) lp.game_id = argv[++i];
        else if (a == "--sid" && i + 1 < argc) lp.server_id = argv[++i];
        else if (a == "--listen-tcp" && i + 1 < argc) { if (!parse_u16(argv[++i], tc.listen_tcp_port)) return 2; }
        else if (a == "--listen-udp" && i + 1 < argc) { if (!parse_u16(argv[++i], tc.listen_udp_port)) return 2; }
        else if (a == "--stats-interval" && i + 1 < argc) {
            tc.stats_interval_sec = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        }
        else if (a == "--exit-on-stdin-eof") { tc.exit_on_stdin_eof = true; tc.stats_interval_sec = 1; }
        else if (a == "--verbose") tc.verbose = true;
    }
    if (lp.server_ip.empty() || lp.server_port == 0) {
        std::cerr << "Usage: gearup-linux relay --server-ip <ip> --server-port <port> --user <u> --pass <p> [opts]\n";
        return 2;
    }
    if (lp.udp_port == 0) lp.udp_port = lp.server_port;

    Tun2ProxySession relay;
    std::string err;
    std::cout << "[relay] Logging into " << lp.server_ip << ":" << lp.server_port << " (RC2-128-ECB)...\n";
    if (!relay.connect_and_login(lp, &err)) {
        std::cerr << "[relay] Login failed: " << err << "\n";
        return 1;
    }
    tc.relay_ip = lp.server_ip;
    tc.relay_tcp_port = lp.server_port;
    tc.relay_udp_port = lp.udp_port;
    TunnelDaemon daemon(tc, relay);
    return daemon.run();
}

int cmd_boost(int argc, char** argv) {
    std::string gid;
    std::string sid;
    std::string session_file = SavedSession::default_path();
    std::size_t node_idx = 0;
    std::string manual_ip;
    uint16_t manual_port = 0;
    uint16_t manual_udp = 0;
    std::string manual_pass;
    std::string manual_acc_id;
    std::string zone_id;
    std::string game_name;
    std::string zone_name;
    std::string server_name;
    TunnelConfig tc;

    for (int i = 2; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--gid" && i + 1 < argc) gid = argv[++i];
        else if (a == "--sid" && i + 1 < argc) sid = argv[++i];
        else if (a == "--session-file" && i + 1 < argc) session_file = argv[++i];
        else if (a == "--node-index" && i + 1 < argc) node_idx = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        else if (a == "--node-ip" && i + 1 < argc) manual_ip = argv[++i];
        else if (a == "--node-port" && i + 1 < argc) { if (!parse_u16(argv[++i], manual_port)) return 2; }
        else if (a == "--node-udp-port" && i + 1 < argc) { if (!parse_u16(argv[++i], manual_udp)) return 2; }
        else if (a == "--node-pass" && i + 1 < argc) manual_pass = argv[++i];
        else if (a == "--acc-id" && i + 1 < argc) manual_acc_id = argv[++i];
        else if (a == "--zone-id" && i + 1 < argc) zone_id = argv[++i];
        else if (a == "--game-name" && i + 1 < argc) game_name = argv[++i];
        else if (a == "--zone-name" && i + 1 < argc) zone_name = argv[++i];
        else if (a == "--server-name" && i + 1 < argc) server_name = argv[++i];
        else if (a == "--report-activity") tc.report_activity = true;
        else if (a == "--listen-tcp" && i + 1 < argc) { if (!parse_u16(argv[++i], tc.listen_tcp_port)) return 2; }
        else if (a == "--listen-udp" && i + 1 < argc) { if (!parse_u16(argv[++i], tc.listen_udp_port)) return 2; }
        else if (a == "--stats-interval" && i + 1 < argc) {
            tc.stats_interval_sec = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        }
        else if (a == "--exit-on-stdin-eof") { tc.exit_on_stdin_eof = true; tc.stats_interval_sec = 1; }
        else if (a == "--verbose") tc.verbose = true;
    }

    if (gid.empty() || sid.empty()) {
        std::cerr << "Usage: gearup-linux boost --gid <gid> --sid <sid> [options]\n";
        return 2;
    }

    SavedSession session = SavedSession::load_or_init(session_file);
    ControlClient ctrl;
    std::string err;
    if (!ensure_authenticated_control(ctrl, session, session_file, &err, /*require_account=*/true)) {
        std::cerr << "[boost] " << err << "\n";
        return 1;
    }

    RelayLoginParams lp;
    // Matches AccService::StartVPN @ gearup_booster.exe 0x5db88d -> 0x5dcc66 -> 0x5aeeb3:
    // relay username MUST be formatted as "<channel>@<uid>", where channel comes from cmd=95537.
    const std::string& ch = !ctrl.channel().empty() ? ctrl.channel() : session.channel;
    lp.username = !ch.empty() ? (ch + "@" + session.phone_uid) : session.phone_uid;
    lp.game_id = gid;
    lp.zone_id = zone_id;
    lp.server_id = sid;
    lp.game_name = game_name;
    lp.zone_name = zone_name;
    lp.server_name = server_name;
    std::string acc_id = manual_acc_id;

    if (!manual_ip.empty() && manual_port != 0) {
        lp.server_ip = manual_ip;
        lp.server_port = manual_port;
        lp.udp_port = manual_udp ? manual_udp : manual_port;
        lp.password = !manual_pass.empty() ? manual_pass : session.password;
        std::cout << "[boost] Using pinned node id=" << (acc_id.empty() ? "(none)" : acc_id)
                  << " " << lp.server_ip << ":" << lp.server_port
                  << " (udp:" << lp.udp_port << ")\n";
    } else {
        auto nodes = ctrl.get_acc_nodes(session.phone_uid, gid, sid, "", &err, /*tun2proxy_only=*/true);
        if (!nodes || nodes->nodes.empty()) {
            std::cerr << "[boost] Failed to fetch relay nodes: "
                      << (err.empty() ? nodes->raw_json.dump() : err) << "\n";
            return 1;
        }
        if (node_idx >= nodes->nodes.size()) {
            std::cerr << "[boost] --node-index " << node_idx << " out of range (count="
                      << nodes->nodes.size() << ")\n";
            return 1;
        }
        const RelayNode& chosen = nodes->nodes[node_idx];
        lp.server_ip = chosen.ip;
        lp.server_port = chosen.port;
        lp.udp_port = chosen.udp_port ? chosen.udp_port : chosen.port;
        lp.password = !chosen.password.empty() ? chosen.password : session.password;
        if (lp.server_name.empty()) lp.server_name = chosen.name;
        acc_id = chosen.id;
        std::cout << "[boost] Selected node[" << node_idx << "] id=" << chosen.id
                  << " name=\"" << chosen.name << "\" (" << chosen.location << ") "
                  << lp.server_ip << ":" << lp.server_port
                  << " (udp:" << lp.udp_port << ", rtt=" << chosen.rtt << "ms)\n";
    }

    if (!acc_id.empty()) {
        auto start_res = ctrl.acc_control(gid, sid, acc_id);
        if (start_res && tc.verbose) {
            std::cout << "[boost] StartAcc(95556) response: " << start_res->dump() << "\n";
        }
    }

    Tun2ProxySession relay;
    if (!relay.connect_and_login(lp, &err)) {
        std::cerr << "[boost] Relay login failed: " << err << "\n";
        return 1;
    }

    tc.relay_ip = lp.server_ip;
    tc.relay_tcp_port = lp.server_port;
    tc.relay_udp_port = lp.udp_port;
    TunnelDaemon daemon(tc, relay);
    int exit_code = daemon.run();

    if (!acc_id.empty()) {
        ctrl.acc_control(gid, sid, acc_id);
    }
    return exit_code;
}

int cmd_raw_rpc(int argc, char** argv) {
    int32_t cmd = 0;
    std::string body_str = "{}";
    bool do_auth = false;
    for (int i = 2; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "--cmd" && i + 1 < argc) cmd = static_cast<int32_t>(std::strtol(argv[++i], nullptr, 10));
        else if (a == "--body" && i + 1 < argc) body_str = argv[++i];
        else if (a == "--auth") do_auth = true;
    }
    if (cmd == 0) {
        std::cerr << "Usage: gearup-linux raw-rpc --cmd <int> --body '<json>' [--auth]\n";
        return 2;
    }

    std::string jerr;
    auto body = JsonValue::parse(body_str, &jerr);
    if (!body) {
        std::cerr << "Invalid JSON --body: " << jerr << "\n";
        return 2;
    }

    std::string spath = SavedSession::default_path();
    SavedSession session = SavedSession::load_or_init(spath);
    ControlClient ctrl;
    std::string err;
    if (do_auth) {
        if (!ensure_authenticated_control(ctrl, session, spath, &err)) {
            std::cerr << "[raw-rpc] " << err << "\n";
            return 1;
        }
    } else {
        if (!ctrl.connect_and_handshake(proto::build_9240::kControlHost, proto::build_9240::kControlPort, 10, &err)) {
            std::cerr << "[raw-rpc] " << err << "\n";
            return 1;
        }
    }

    int32_t reply_cmd = 0;
    auto resp = ctrl.call_rpc(cmd, *body, &err, &reply_cmd);
    if (!resp) {
        std::cerr << "[raw-rpc] FAIL: " << err << "\n";
        return 1;
    }
    std::cout << "reply_cmd=" << reply_cmd << "\n" << resp->dump(2) << "\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    if (argc < 2) {
        print_usage(argv[0]);
        return 2;
    }

    std::string_view sub = argv[1];
    if (sub == "-h" || sub == "--help" || sub == "help") {
        print_usage(argv[0]);
        return 0;
    }
    if (sub == "test-handshake") return cmd_test_handshake();
    if (sub == "oauth-urls") return cmd_oauth_urls();
    if (sub == "login") return cmd_login(argc, argv);
    if (sub == "login-email") return cmd_login_email(argc, argv);
    if (sub == "status") return cmd_status();
    if (sub == "games") return cmd_games(argc, argv);
    if (sub == "zones") return cmd_zones(argc, argv);
    if (sub == "nodes") return cmd_nodes(argc, argv);
    if (sub == "routes") return cmd_routes(argc, argv);
    if (sub == "boost") return cmd_boost(argc, argv);
    if (sub == "relay") return cmd_relay(argc, argv);
    if (sub == "raw-rpc") return cmd_raw_rpc(argc, argv);

    std::cerr << "Unknown command: " << sub << "\n";
    print_usage(argv[0]);
    return 2;
}
