#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gearup::proto {

// Build-dependent protocol constants recovered from official GearUP Booster PC 2.59.0.490 (build 9240),
// with Control Plane client version updated to live-verified 9300.
// Provenance:
//   - Binary RE: unpacked gearup_booster.exe and tun2proxy.dll from GearUP-2.59.0-win.exe (build 9240).
//   - Live server probe against glg.booster.gearupportal.com:8764:
//       Version 9240 / 9260 -> cmd=95537 returns {"result":401} (deprecated build)
//       Version >= 9280 (tested 9280..9500) -> cmd=95537/95539/95540/95541 return {"result":200}
namespace build_9240 {
inline constexpr int32_t kBinaryProvenanceVersion = 9240;  // 0x2418, gearup_booster.exe @ 0x6c7c30
inline constexpr int32_t kClientVersion = 9300;            // Live-accepted minimum-compatible version (override via GEARUP_CLIENT_VERSION)
inline constexpr std::string_view kControlHost = "glg.booster.gearupportal.com";
inline constexpr uint16_t kControlPort = 8764;
inline constexpr std::string_view kWebBaseUrl = "https://win.booster.gearupportal.com";
inline constexpr std::string_view kWebHeader = "GearUP-Booster: 1";

// Control Plane RPC commands (gearup_booster.exe app_service.cpp @ 0x5cf630..0x5d1bb0)
inline constexpr int32_t kCmdHandshake = 1;
inline constexpr int32_t kCmdHeartbeat = 2;
inline constexpr int32_t kCmdAuthInit = 95537;      // 0x17531
inline constexpr int32_t kCmdTypeQuery = 95538;     // 0x17532
inline constexpr int32_t kCmdGetGameList = 95539;   // 0x17533
inline constexpr int32_t kCmdGetGameZones = 95540;  // 0x17534
inline constexpr int32_t kCmdGetAccNodes = 95541;   // 0x17535
inline constexpr int32_t kCmdGetAccAll = 95550;     // 0x1753e
inline constexpr int32_t kCmdLogin = 95554;         // 0x17542
inline constexpr int32_t kCmdLogout = 95555;        // 0x17543
inline constexpr int32_t kCmdAccControl = 95556;    // 0x17544 (StartAcc / StopAcc)
inline constexpr int32_t kCmdAccExtra = 95557;      // 0x17545

// Relay Node ProxyPacket commands (gearup_booster.exe tun2proxy_socket.cpp & tun2proxy.dll)
inline constexpr int32_t kProxyCmdLogin = 1;       // Tun2ProxySocket session login (RC2-128-ECB)
inline constexpr int32_t kProxyCmdHeartbeat = 4;   // 60s keepalive {"timestamp": <ms>}
inline constexpr int32_t kProxyCmdTcpConnect = 8;  // tun2proxy.dll @ 0x100454b0
inline constexpr int32_t kProxyCmdTcpBridge = 14;  // tun2proxy.dll @ 0x100476aa

inline constexpr uint32_t kRelayHeartbeatIntervalSec = 60;  // 0xea60 ms @ 0x59c6ae
inline constexpr uint32_t kTproxyInterceptMark = 0x78;      // nftables TPROXY redirect fwmark
inline constexpr uint32_t kSocketBypassMark = 0x79;         // SO_MARK set on gearup-linux sockets to prevent routing loops
inline constexpr std::size_t kMaxFrameBytes = 8u * 1024u * 1024u;
inline constexpr std::size_t kNewUdpHeaderBytes = 14;
inline constexpr uint8_t kUdpFlagEncrypted = 0x40;
inline constexpr uint8_t kUdpFlagBase = 0x01;
inline constexpr uint8_t kAtypIpv4 = 0x01;
}  // namespace build_9240

// Control Plane Protobuf message (gearup_booster.exe @ 0x57d930..0x57dc60)
struct ControlPacket {
    int32_t command = 0;
    std::optional<int32_t> context;
    std::optional<int32_t> version;
    std::optional<int32_t> compress;
    std::optional<int32_t> extra_int;
    std::optional<std::vector<uint8_t>> extra_bytes;
    std::vector<uint8_t> body;
};

// Relay Node Protobuf message (proxy.proto @ tun2proxy.dll 0x2aeae0)
struct ProxyPacket {
    int32_t command = 0;
    std::optional<int32_t> reserve;
    std::vector<uint8_t> body;
};

// Symmetric 14-byte header for tun2proxy.dll new_udp_proto (TX @ 0x10087235, RX @ 0x100850a0)
struct NewUdpPacket {
    uint32_t session_id = 0;
    uint8_t flags = build_9240::kUdpFlagBase;
    uint8_t atyp = build_9240::kAtypIpv4;
    uint32_t ipv4_be = 0;  // dst IPv4 on TX, src IPv4 on RX
    uint16_t port_be = 0;  // dst port on TX, src port on RX
    uint16_t channel_id = 0;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> encode_control_packet(const ControlPacket& pkt);
std::optional<ControlPacket> decode_control_packet(std::span<const uint8_t> wire);

std::vector<uint8_t> encode_proxy_packet(const ProxyPacket& pkt);
std::optional<ProxyPacket> decode_proxy_packet(std::span<const uint8_t> wire);

// Prepends big-endian uint32 length prefix (htonl(payload.size())).
std::vector<uint8_t> frame_u32be(std::span<const uint8_t> payload);

// Encodes 14-byte new_udp_proto datagram and optionally applies single-byte XOR from offset 5.
std::vector<uint8_t> encode_new_udp(uint32_t session_id,
                                    uint32_t dst_ipv4_be,
                                    uint16_t dst_port_be,
                                    uint16_t channel_id,
                                    std::span<const uint8_t> payload,
                                    bool encrypt_on,
                                    uint8_t xor_key_byte);

// Decodes 14-byte new_udp_proto datagram, decrypting bytes [5..end] if (flags & 0x40) && encrypt_on.
std::optional<NewUdpPacket> decode_new_udp(std::span<const uint8_t> datagram,
                                           bool encrypt_on,
                                           uint8_t xor_key_byte);

}  // namespace gearup::proto
