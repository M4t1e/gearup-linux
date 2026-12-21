#include "control_client.hpp"
#include "crypto.hpp"
#include "json.hpp"
#include "proto.hpp"
#include "relay_session.hpp"
#include "tunnel_daemon.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace gearup;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " #cond << "\n";   \
            std::exit(1);                                                                   \
        }                                                                                   \
    } while (0)

void test_md5_and_adjust_key() {
    CHECK(crypto::to_hex(crypto::md5("")) == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(crypto::to_hex(crypto::md5("abc")) == "900150983cd24fb0d6963f7d28e17f72");
    CHECK(crypto::to_hex(crypto::md5("message digest")) == "f96b697d7cb7938d525a2f31aaf161d0");

    // < 16 bytes -> raw 16-byte MD5(key)
    auto k_short = crypto::adjust_key_size_16("1.2.3.4:1080");
    CHECK(k_short == crypto::md5("1.2.3.4:1080"));

    // >= 16 bytes -> first 16 bytes verbatim
    auto k_long = crypto::adjust_key_size_16("123.45.67.89:12345");
    CHECK(std::string(reinterpret_cast<const char*>(k_long.data()), 16) == "123.45.67.89:123");
    std::cout << "[PASS] test_md5_and_adjust_key\n";
}

void test_stateful_rc4() {
    // RFC 6229 / standard test vector: key="Key", plaintext="Plaintext" -> BBF316E8D940AF0AD3
    const std::string key = "Key";
    const std::string pt = "Plaintext";
    crypto::StatefulRc4 enc(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(key.data()), key.size()));
    auto ct = enc.process(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(pt.data()), pt.size()));
    CHECK(crypto::to_hex(ct) == "bbf316e8d940af0ad3");

    // Continuous multi-packet statefulness check
    crypto::StatefulRc4 tx(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(key.data()), key.size()));
    crypto::StatefulRc4 rx(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(key.data()), key.size()));
    for (int i = 0; i < 5; ++i) {
        std::string msg = "packet-" + std::to_string(i) + "-payload";
        auto c = tx.process(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(msg.data()), msg.size()));
        auto d = rx.process(c);
        CHECK(std::string(reinterpret_cast<const char*>(d.data()), d.size()) == msg);
    }
    std::cout << "[PASS] test_stateful_rc4\n";
}

void test_rc2_128_ecb() {
    // Verified directly against OpenSSL EVP_rc2_ecb() (128-bit key, 128 effective bits, PKCS#7):
    // 1) key=000102030405060708090a0b0c0d0e0f, pt=00*8 -> 9c4bfe6dfe739c2b
    std::array<uint8_t, 16> key{};
    for (std::size_t i = 0; i < 16; ++i) key[i] = static_cast<uint8_t>(i);
    crypto::Rc2Ecb128 rc2(key);

    std::array<uint8_t, 8> zero_block{};
    auto enc = rc2.encrypt_pkcs7(zero_block);
    CHECK(enc.size() == 16);  // 8 bytes data + 8 bytes PKCS#7 pad
    CHECK(crypto::to_hex(std::span<const uint8_t>(enc.data(), 8)) == "9c4bfe6dfe739c2b");

    // 2) RFC 2268 Appendix (T=16, T1=128): key=88bca90e90875a7f0f79c384627bafb2, pt=00*8 -> 2269552ab0f85ca6
    std::array<uint8_t, 16> rfc_key = {
        0x88, 0xbc, 0xa9, 0x0e, 0x90, 0x87, 0x5a, 0x7f,
        0x0f, 0x79, 0xc3, 0x84, 0x62, 0x7b, 0xaf, 0xb2,
    };
    crypto::Rc2Ecb128 rfc_rc2(rfc_key);
    auto rfc_enc = rfc_rc2.encrypt_pkcs7(zero_block);
    CHECK(crypto::to_hex(std::span<const uint8_t>(rfc_enc.data(), 8)) == "2269552ab0f85ca6");

    auto dec = rc2.decrypt_pkcs7(enc);
    CHECK(dec.has_value() && dec->size() == 8);
    CHECK(std::memcmp(dec->data(), zero_block.data(), 8) == 0);

    // 3) Full JSON PKCS#7 payload cross-checked byte-for-byte with OpenSSL `enc -rc2-ecb`
    auto ep_cipher = Tun2ProxySession::make_cipher_for_endpoint("127.0.0.1", 19999);
    std::string sample = R"({"result":0,"session_id":12345,"encrypt_method":"XOR","encrypt_key":"Z"})";
    auto ct = ep_cipher.encrypt_pkcs7(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(sample.data()), sample.size()));
    CHECK(crypto::to_hex(ct) ==
          "70d9171624e3beb09db0b4fee6cedec4843361107798629c792585463b74db5e"
          "41691a0d7a3ba6a3369d455775c3ebcbe782679a0344626db11b9df939883af8"
          "0c4872694c4724a2222f51cceb1a9749");
    auto pt = ep_cipher.decrypt_pkcs7(ct);
    CHECK(pt.has_value());
    CHECK(std::string(reinterpret_cast<const char*>(pt->data()), pt->size()) == sample);

    // Corrupted ciphertext padding must fail cleanly
    ct.back() ^= 0xFFu;
    CHECK(!ep_cipher.decrypt_pkcs7(ct).has_value());
    std::cout << "[PASS] test_rc2_128_ecb (RFC 2268 + OpenSSL EVP_rc2_ecb bit-exact match)\n";
}

void test_rsa512_handshake_crypto() {
    auto rsa = crypto::Rsa512Keypair::generate();
    CHECK(rsa.has_value());

    auto body = rsa->build_gearup_pubkey_body();
    CHECK(body.size() >= 75 && body.size() <= 124);
    CHECK(body[0] == 0x00u);
    CHECK((body[1] & 0x80u) != 0);  // 512-bit modulus MSB set
    for (std::size_t i = 65; i < body.size(); ++i) {
        CHECK(body[i] < 100u);
    }

    std::array<uint8_t, 16> fake_rc4_key{};
    CHECK(crypto::random_bytes(fake_rc4_key));
    auto ct = rsa->encrypt_pkcs1_v15(fake_rc4_key);
    CHECK(ct.has_value() && ct->size() == 64);

    auto recovered = rsa->decrypt_pkcs1_v15(*ct);
    CHECK(recovered.has_value() && recovered->size() == 16);
    CHECK(std::memcmp(recovered->data(), fake_rc4_key.data(), 16) == 0);
    std::cout << "[PASS] test_rsa512_handshake_crypto\n";
}

void test_protobuf_and_zlib() {
    proto::ControlPacket cp;
    cp.command = proto::build_9240::kCmdGetGameList;
    cp.context = 42;
    cp.version = proto::build_9240::kClientVersion;
    cp.compress = 1;
    std::string raw = R"({"result":0,"array":[{"gid":"1001","name":"Genshin Impact"}]})";
    auto comp = crypto::zlib_compress(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
    CHECK(comp.has_value());
    cp.body = *comp;

    auto wire = proto::encode_control_packet(cp);
    auto dec = proto::decode_control_packet(wire);
    CHECK(dec.has_value());
    CHECK(dec->command == proto::build_9240::kCmdGetGameList);
    CHECK(dec->context.value_or(-1) == 42);
    CHECK(dec->version.value_or(-1) == proto::build_9240::kClientVersion);
    CHECK(dec->compress.value_or(-1) == 1);

    auto inflated = crypto::zlib_decompress(dec->body);
    CHECK(inflated.has_value());
    CHECK(std::string(reinterpret_cast<const char*>(inflated->data()), inflated->size()) == raw);

    proto::ProxyPacket pp;
    pp.command = proto::build_9240::kProxyCmdTcpConnect;
    pp.reserve = 7;
    pp.body = {'o', 'k'};
    auto pwire = proto::encode_proxy_packet(pp);
    auto pdec = proto::decode_proxy_packet(pwire);
    CHECK(pdec.has_value() && pdec->command == 8 && pdec->reserve.value_or(-1) == 7);
    CHECK(pdec->body == pp.body);
    std::cout << "[PASS] test_protobuf_and_zlib\n";
}

void test_new_udp_proto() {
    in_addr dst{};
    CHECK(::inet_pton(AF_INET, "47.90.134.12", &dst) == 1);
    uint16_t port_be = htons(22101);
    std::vector<uint8_t> payload = {0x00, 0x00, 0x01, 0x45, 0xDE, 0xAD, 0xBE, 0xEF};

    // Encrypted XOR roundtrip
    auto dgram = proto::encode_new_udp(0x11223344u, dst.s_addr, port_be, 77, payload, true, 0x5Au);
    CHECK(dgram.size() == 14 + payload.size());
    CHECK((dgram[4] & 0x40u) != 0);
    // Offset 5 (atyp=1) must be XORed with 0x5A on the wire
    CHECK(dgram[5] == static_cast<uint8_t>(0x01u ^ 0x5Au));

    auto dec = proto::decode_new_udp(dgram, true, 0x5Au);
    CHECK(dec.has_value());
    CHECK(dec->session_id == 0x11223344u);
    CHECK(dec->ipv4_be == dst.s_addr);
    CHECK(dec->port_be == port_be);
    CHECK(dec->channel_id == 77);
    CHECK(dec->payload == payload);

    // Plain (unencrypted) roundtrip
    auto plain = proto::encode_new_udp(99u, dst.s_addr, port_be, 5, payload, false, 0);
    CHECK((plain[4] & 0x40u) == 0);
    auto dec_plain = proto::decode_new_udp(plain, false, 0);
    CHECK(dec_plain.has_value() && dec_plain->payload == payload);

    // Short datagram rejected
    std::array<uint8_t, 13> too_short{};
    CHECK(!proto::decode_new_udp(too_short, false, 0).has_value());
    std::cout << "[PASS] test_new_udp_proto\n";
}

void test_json() {
    auto j = JsonValue::parse(R"({"a":123,"b":"hi\n\"u\"","c":[true,false,null,-5.5,1.0],"u":"\u0041"})");
    CHECK(j.has_value() && j->is_object());
    CHECK(j->find("a")->as_int() == 123);
    CHECK(j->find("b")->as_string() == "hi\n\"u\"");
    CHECK(j->find("u")->as_string() == "A");
    CHECK(j->find("c")->as_array().size() == 5);
    CHECK(std::fabs(j->find("c")->as_array()[4].as_double() - 1.0) < 1e-9);
    auto dumped = j->dump();
    auto reparsed = JsonValue::parse(dumped);
    CHECK(reparsed.has_value() && reparsed->find("a")->as_int() == 123);
    CHECK(!JsonValue::parse("{invalid").has_value());

    // Must remain immune to comma-decimal locales (e.g. Qt6 setting ru_RU.UTF-8).
    const char* prev_loc = std::setlocale(LC_NUMERIC, nullptr);
    std::string saved_loc = prev_loc ? prev_loc : "C";
    if (std::setlocale(LC_NUMERIC, "ru_RU.UTF-8") != nullptr ||
        std::setlocale(LC_NUMERIC, "de_DE.UTF-8") != nullptr) {
        auto jl = JsonValue::parse(R"({"first_half":1.0,"neg":-12.75,"sci":1.5e2})");
        CHECK(jl.has_value());
        CHECK(std::fabs(jl->find("first_half")->as_double() - 1.0) < 1e-9);
        CHECK(std::fabs(jl->find("neg")->as_double() - (-12.75)) < 1e-9);
        CHECK(std::fabs(jl->find("sci")->as_double() - 150.0) < 1e-9);
        std::string dl = jl->dump();
        CHECK(dl.find("-12.75") != std::string::npos);
        CHECK(JsonValue::parse(dl).has_value());
    }
    std::setlocale(LC_NUMERIC, saved_loc.c_str());
    std::cout << "[PASS] test_json\n";
}

bool send_all_fd(int fd, std::span<const uint8_t> data) {
    std::size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

bool recv_exact_fd(int fd, std::span<uint8_t> data) {
    std::size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::recv(fd, data.data() + off, data.size() - off, 0);
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

void test_route_cidr_conversion() {
    auto c1 = ipv4_mask_to_cidr("18.185.151.0", "255.255.255.0");
    CHECK(c1.has_value() && *c1 == "18.185.151.0/24");

    auto c2 = ipv4_mask_to_cidr("3.136.0.0", "255.248.0.0");
    CHECK(c2.has_value() && *c2 == "3.136.0.0/13");

    auto c3 = ipv4_mask_to_cidr("47.74.58.171", "255.255.255.255");
    CHECK(c3.has_value() && *c3 == "47.74.58.171/32");

    // Must normalize host bits
    auto c4 = ipv4_mask_to_cidr("18.185.151.243", "255.255.255.0");
    CHECK(c4.has_value() && *c4 == "18.185.151.0/24");

    // Must reject 0.0.0.0/0, non-contiguous masks, and private/loopback subnets
    CHECK(!ipv4_mask_to_cidr("0.0.0.0", "0.0.0.0").has_value());
    CHECK(!ipv4_mask_to_cidr("18.185.151.0", "255.0.255.0").has_value());
    CHECK(!ipv4_mask_to_cidr("192.168.1.0", "255.255.255.0").has_value());
    CHECK(!ipv4_mask_to_cidr("127.0.0.1", "255.255.255.255").has_value());
    CHECK(!ipv4_mask_to_cidr("10.0.0.0", "255.0.0.0").has_value());
    std::cout << "[PASS] test_route_cidr_conversion\n";
}

void test_udp_instances(Tun2ProxySession& session, int control_fd, int relay_fd, uint16_t tcp_port,
                        uint16_t udp_port) {
    TunnelConfig cfg;
    cfg.relay_ip = "127.0.0.1";
    cfg.relay_tcp_port = tcp_port;
    cfg.relay_udp_port = udp_port;
    cfg.max_udp_sessions = 3;
    cfg.udp_timeout_sec = 1;
    cfg.stats_interval_sec = 0;
    cfg.verbose = true;
    TunnelDaemon tunnel(cfg, session);
    std::thread worker([&] { CHECK(tunnel.run() == 0); });

    // The test runs in a private netns; wait for the daemon's UDP listener.
    char listener[32];
    std::snprintf(listener, sizeof(listener), "%08X:%04X ", htonl(INADDR_LOOPBACK), cfg.listen_udp_port);
    bool ready = false;
    for (int i = 0; i < 200 && !ready; ++i) {
        std::ifstream file("/proc/net/udp");
        std::string row;
        while (std::getline(file, row)) {
            if (row.find(listener) != std::string::npos) ready = true;
        }
        if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(ready);
    const auto& info = session.info();
    auto connect_game = [](int fd, bool alternate) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK + (alternate ? 2 : 1));
        dst.sin_port = htons(alternate ? 22102 : 22101);
        CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0);
    };
    auto game_socket = [&](bool alternate) {
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        CHECK(fd >= 0);
        connect_game(fd, alternate);
        return fd;
    };
    auto readable = [](int fd, int timeout) {
        pollfd p{fd, POLLIN, 0};
        return ::poll(&p, 1, timeout) == 1 && (p.revents & POLLIN);
    };
    struct Request {
        sockaddr_in peer;
        proto::NewUdpPacket packet;
    };
    auto request = [&](int fd, uint8_t tag) {
        CHECK(::send(fd, &tag, 1, 0) == 1);
        CHECK(readable(relay_fd, 1000));
        sockaddr_in peer{};
        socklen_t len = sizeof(peer);
        uint8_t buf[128];
        auto size = ::recvfrom(relay_fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&peer), &len);
        CHECK(size > 0);
        auto packet = proto::decode_new_udp({buf, static_cast<std::size_t>(size)}, true, info.xor_key_byte);
        CHECK(packet && packet->session_id == info.session_id && packet->channel_id);
        CHECK(packet->payload.size() == 1 && packet->payload[0] == tag);
        return Request{peer, std::move(*packet)};
    };
    auto reply = [&](const Request& req, uint16_t channel, const sockaddr_in& peer, uint32_t sid) {
        auto bytes = proto::encode_new_udp(sid, req.packet.ipv4_be, req.packet.port_be, channel,
                                           req.packet.payload, true, info.xor_key_byte);
        CHECK(::sendto(relay_fd, bytes.data(), bytes.size(), 0,
                       reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) == ssize_t(bytes.size()));
    };
    auto expect = [&](int fd, uint8_t tag) {
        uint8_t buf[8]{};
        CHECK(readable(fd, 1000));
        CHECK(::recv(fd, buf, sizeof(buf), 0) == 1 && buf[0] == tag);
    };

    for (bool different : {true, false}) {
        for (bool reverse : {false, true}) {
            const int first = game_socket(false);
            const int second = game_socket(different);
            const int a = reverse ? second : first;
            const int b = reverse ? first : second;
            auto x = request(a, 'A');
            auto y = request(b, 'B');
            CHECK(x.packet.channel_id != y.packet.channel_id);
            CHECK((x.packet.ipv4_be != y.packet.ipv4_be) == different);
            std::cout << "[multi] different_servers=" << different << " reverse=" << reverse
                      << " uplinks=" << ntohs(x.peer.sin_port) << "," << ntohs(y.peer.sin_port) << std::endl;

            reply(y, y.packet.channel_id, y.peer, info.session_id);
            reply(x, x.packet.channel_id, x.peer, info.session_id);
            expect(b, 'B');
            expect(a, 'A');
            std::cout << "[multi] normal channel IDs OK" << std::endl;
            // Opposite order, a relay repeating the first ID, then no ID at all.
            reply(y, x.packet.channel_id, y.peer, info.session_id);
            reply(x, x.packet.channel_id, x.peer, info.session_id);
            expect(b, 'B');
            expect(a, 'A');
            CHECK(x.peer.sin_port != y.peer.sin_port);
            auto again = request(a, 'C');
            CHECK(again.peer.sin_port == x.peer.sin_port);
            CHECK(again.packet.channel_id == x.packet.channel_id);
            reply(y, 0, y.peer, info.session_id);
            reply(again, 0, again.peer, info.session_id);
            expect(a, 'C');
            expect(b, 'B');

            reply(x, x.packet.channel_id, x.peer, info.session_id + 1);
            CHECK(!readable(a, 30));
            reply(y, y.packet.channel_id, y.peer, info.session_id);
            expect(b, 'B');
            if (different) {
                // A relay pinning all replies to one port can still use a valid wire channel.
                reply(y, y.packet.channel_id, x.peer, info.session_id);
                expect(b, 'B');
                if (!reverse) {
                    reply(y, 0, x.peer, info.session_id);
                    expect(b, 'B');
                }
            } else {
                const int third = game_socket(true);
                auto z = request(third, 'D');
                reply(x, 0, z.peer, info.session_id);
                CHECK(!readable(a, 30) && !readable(b, 30));
                reply(x, x.packet.channel_id, z.peer, info.session_id);
                expect(a, 'A');
                ::close(third);
            }
            ::close(a);
            ::close(b);
        }
    }

    // A reconnect can reuse a client port for another server. Verify that it
    // gets a fresh mapping and that an expired channel cannot be resurrected.
    const int client = game_socket(false);
    auto original = request(client, 'E');
    connect_game(client, true);
    auto changed = request(client, 'F');
    CHECK(original.peer.sin_port != changed.peer.sin_port);
    reply(changed, 0, changed.peer, info.session_id);
    expect(client, 'F');
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    auto fresh = request(client, 'G');
    CHECK(fresh.packet.channel_id != changed.packet.channel_id);
    reply(original, original.packet.channel_id, fresh.peer, info.session_id);
    CHECK(!readable(client, 30));
    reply(fresh, fresh.packet.channel_id, fresh.peer, info.session_id);
    expect(client, 'G');
    ::close(client);
    ::close(control_fd);
    worker.join();
    std::cout << "[PASS] TPROXY multi-instance UDP forwarding\n";
}

void test_mock_relay_end_to_end(bool multi = false) {
    int control_fd = -1;
    // Bind local mock relay TCP + UDP sockets on ephemeral ports
    int tcp_srv = ::socket(AF_INET, SOCK_STREAM, 0);
    int udp_srv = ::socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(tcp_srv >= 0 && udp_srv >= 0);

    int one = 1;
    ::setsockopt(tcp_srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(::bind(tcp_srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(::listen(tcp_srv, 8) == 0);
    socklen_t alen = sizeof(addr);
    CHECK(::getsockname(tcp_srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    uint16_t tcp_port = ntohs(addr.sin_port);

    sockaddr_in uaddr{};
    uaddr.sin_family = AF_INET;
    uaddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    uaddr.sin_port = 0;
    CHECK(::bind(udp_srv, reinterpret_cast<sockaddr*>(&uaddr), sizeof(uaddr)) == 0);
    socklen_t ulen = sizeof(uaddr);
    CHECK(::getsockname(udp_srv, reinterpret_cast<sockaddr*>(&uaddr), &ulen) == 0);
    uint16_t udp_port = ntohs(uaddr.sin_port);

    constexpr uint32_t kSessionId = 424242u;
    constexpr uint8_t kXorKey = 'K';
    std::atomic<bool> ok{true};

    // Mock relay thread: handles 1 control connection (cmd=1 login + cmd=4 heartbeat)
    // and 1 data TCP connection (cmd=8 connect + raw echo), plus 1 UDP XOR echo packet.
    std::thread server_thread([&]() {
        auto cipher = Tun2ProxySession::make_cipher_for_endpoint("127.0.0.1", tcp_port);

        // 1) Control socket accept
        int ctrl_fd = ::accept(tcp_srv, nullptr, nullptr);
        if (ctrl_fd < 0) { ok = false; return; }

        uint32_t len_be = 0;
        if (!recv_exact_fd(ctrl_fd, {reinterpret_cast<uint8_t*>(&len_be), 4})) { ok = false; return; }
        std::vector<uint8_t> wire(ntohl(len_be));
        if (!recv_exact_fd(ctrl_fd, wire)) { ok = false; return; }
        auto pkt = proto::decode_proxy_packet(wire);
        if (!pkt || pkt->command != 1) { ok = false; return; }
        auto plain = cipher.decrypt_pkcs7(pkt->body);
        if (!plain) { ok = false; return; }
        auto req_j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(plain->data()), plain->size()));
        if (!req_j || req_j->find("username")->as_string() != "testuser") { ok = false; return; }

        JsonValue rep_j = JsonValue::object();
        rep_j["result"] = 0;
        rep_j["session_id"] = kSessionId;
        rep_j["encrypt_method"] = "XOR";
        rep_j["encrypt_key"] = "K";
        rep_j["udp_encrypt_on"] = 1;
        rep_j["tcp_proxy_encrypt_on"] = 0;
        std::string rep_s = rep_j.dump();
        proto::ProxyPacket rep;
        rep.command = 1;
        rep.body = cipher.encrypt_pkcs7(
            std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(rep_s.data()), rep_s.size()));
        auto framed = proto::frame_u32be(proto::encode_proxy_packet(rep));
        if (!send_all_fd(ctrl_fd, framed)) { ok = false; return; }

        // Expect heartbeat cmd=4
        if (!recv_exact_fd(ctrl_fd, {reinterpret_cast<uint8_t*>(&len_be), 4})) { ok = false; return; }
        wire.resize(ntohl(len_be));
        if (!recv_exact_fd(ctrl_fd, wire)) { ok = false; return; }
        auto hb = proto::decode_proxy_packet(wire);
        if (!hb || hb->command != 4) { ok = false; return; }
        auto hb_plain = cipher.decrypt_pkcs7(hb->body);
        if (!hb_plain) { ok = false; return; }

        // 2) TCP data channel accept (cmd=8)
        int data_fd = ::accept(tcp_srv, nullptr, nullptr);
        if (data_fd < 0) { ok = false; ::close(ctrl_fd); return; }
        if (!recv_exact_fd(data_fd, {reinterpret_cast<uint8_t*>(&len_be), 4})) { ok = false; return; }
        wire.resize(ntohl(len_be));
        if (!recv_exact_fd(data_fd, wire)) { ok = false; return; }
        auto cp = proto::decode_proxy_packet(wire);
        if (!cp || cp->command != 8) { ok = false; return; }
        auto cj = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(cp->body.data()), cp->body.size()));
        if (!cj || cj->find("session_id")->as_int() != kSessionId ||
            cj->find("dst_ip")->as_string() != "8.8.8.8" ||
            cj->find("dst_port")->as_int() != 443 ||
            cj->find("need_responce")->as_int() != 1) {
            ok = false;
            return;
        }

        proto::ProxyPacket ok_rep;
        ok_rep.command = 8;
        std::string ok_s = R"({"result":0})";
        ok_rep.body.assign(ok_s.begin(), ok_s.end());
        if (!send_all_fd(data_fd, proto::frame_u32be(proto::encode_proxy_packet(ok_rep)))) { ok = false; return; }

        // Echo 16 bytes of raw TCP payload
        std::array<uint8_t, 16> echo{};
        if (!recv_exact_fd(data_fd, echo)) { ok = false; return; }
        if (!send_all_fd(data_fd, echo)) { ok = false; return; }

        // 3) UDP new_udp_proto XOR echo
        uint8_t ubuf[2048];
        sockaddr_in peer{};
        socklen_t plen = sizeof(peer);
        ssize_t un = ::recvfrom(udp_srv, ubuf, sizeof(ubuf), 0, reinterpret_cast<sockaddr*>(&peer), &plen);
        if (un < 14) { ok = false; return; }
        auto upkt = proto::decode_new_udp(std::span<const uint8_t>(ubuf, static_cast<std::size_t>(un)), true, kXorKey);
        if (!upkt || upkt->session_id != kSessionId || upkt->channel_id != 33) { ok = false; return; }
        auto urep = proto::encode_new_udp(kSessionId, upkt->ipv4_be, upkt->port_be, upkt->channel_id,
                                          upkt->payload, true, kXorKey);
        ::sendto(udp_srv, urep.data(), urep.size(), 0, reinterpret_cast<sockaddr*>(&peer), plen);

        ::close(data_fd);
        control_fd = ctrl_fd;
    });

    // Client side
    Tun2ProxySession sess;
    RelayLoginParams lp;
    lp.server_ip = "127.0.0.1";
    lp.server_port = tcp_port;
    lp.udp_port = udp_port;
    lp.username = "testuser";
    lp.password = "secret";
    lp.game_id = "1001";
    lp.server_id = "eu1";
    std::string err;
    CHECK(sess.connect_and_login(lp, &err));
    CHECK(sess.info().session_id == kSessionId);
    CHECK(sess.info().udp_encrypt_on);
    CHECK(sess.info().xor_key_byte == kXorKey);
    CHECK(sess.send_heartbeat(&err));

    // Open TCP data channel and test cmd=8 handshake + raw relay
    int data_cli = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(data_cli >= 0);
    sockaddr_in dst_srv{};
    dst_srv.sin_family = AF_INET;
    dst_srv.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst_srv.sin_port = htons(tcp_port);
    CHECK(::connect(data_cli, reinterpret_cast<sockaddr*>(&dst_srv), sizeof(dst_srv)) == 0);

    auto hs = build_tcp_connect_handshake(kSessionId, "8.8.8.8", 443, 9, true);
    CHECK(send_all_fd(data_cli, hs));
    std::vector<uint8_t> rx;
    uint8_t tmp[256];
    int consumed = 0;
    while (consumed == 0) {
        ssize_t n = ::recv(data_cli, tmp, sizeof(tmp), 0);
        CHECK(n > 0);
        rx.insert(rx.end(), tmp, tmp + n);
        consumed = try_consume_tcp_connect_reply(rx, &err);
    }
    CHECK(consumed == 1);

    std::string payload_tcp = "0123456789ABCDEF";
    CHECK(send_all_fd(data_cli, {reinterpret_cast<const uint8_t*>(payload_tcp.data()), 16}));
    std::array<uint8_t, 16> tcp_got{};
    CHECK(recv_exact_fd(data_cli, tcp_got));
    CHECK(std::memcmp(tcp_got.data(), payload_tcp.data(), 16) == 0);
    ::close(data_cli);

    // UDP new_udp_proto XOR roundtrip against mock relay
    int ucli = ::socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(ucli >= 0);
    sockaddr_in udst{};
    udst.sin_family = AF_INET;
    udst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    udst.sin_port = htons(udp_port);
    CHECK(::connect(ucli, reinterpret_cast<sockaddr*>(&udst), sizeof(udst)) == 0);

    in_addr game_ip{};
    CHECK(::inet_pton(AF_INET, "47.90.134.12", &game_ip) == 1);
    std::vector<uint8_t> kcp_sample = {0x00, 0x00, 0x01, 0x45, 0x11, 0x22, 0x33, 0x44};
    auto out_u = proto::encode_new_udp(kSessionId, game_ip.s_addr, htons(22101), 33, kcp_sample, true, kXorKey);
    CHECK(::send(ucli, out_u.data(), out_u.size(), 0) == static_cast<ssize_t>(out_u.size()));

    uint8_t in_u[256];
    ssize_t un = ::recv(ucli, in_u, sizeof(in_u), 0);
    CHECK(un > 14);
    auto in_pkt = proto::decode_new_udp(std::span<const uint8_t>(in_u, static_cast<std::size_t>(un)), true, kXorKey);
    CHECK(in_pkt.has_value());
    CHECK(in_pkt->ipv4_be == game_ip.s_addr);
    CHECK(in_pkt->port_be == htons(22101));
    CHECK(in_pkt->channel_id == 33);
    CHECK(in_pkt->payload == kcp_sample);
    ::close(ucli);

    server_thread.join();
    CHECK(ok.load() && control_fd >= 0);
    if (multi) test_udp_instances(sess, control_fd, udp_srv, tcp_port, udp_port);
    else ::close(control_fd);
    ::close(tcp_srv);
    ::close(udp_srv);
    std::cout << "[PASS] test_mock_relay_end_to_end (RC2-128-ECB + cmd=1/4/8 + XOR new_udp_proto)\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--udp-instances") {
        test_mock_relay_end_to_end(true);
        return 0;
    }
    test_md5_and_adjust_key();
    test_stateful_rc4();
    test_rc2_128_ecb();
    test_rsa512_handshake_crypto();
    test_protobuf_and_zlib();
    test_new_udp_proto();
    test_json();
    test_route_cidr_conversion();
    test_mock_relay_end_to_end();
    std::cout << "All gearup-linux tests passed.\n";
    return 0;
}
