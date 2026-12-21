#include "proto.hpp"

#include "crypto.hpp"

#include <arpa/inet.h>

#include <cstring>

namespace gearup::proto {

namespace {

void append_varint(std::vector<uint8_t>& out, uint64_t val) {
    while (val >= 0x80u) {
        out.push_back(static_cast<uint8_t>((val & 0x7Fu) | 0x80u));
        val >>= 7;
    }
    out.push_back(static_cast<uint8_t>(val));
}

void append_int32_field(std::vector<uint8_t>& out, uint32_t field_num, int32_t val) {
    append_varint(out, (static_cast<uint64_t>(field_num) << 3) | 0u);
    append_varint(out, static_cast<uint64_t>(static_cast<int64_t>(val)));
}

void append_bytes_field(std::vector<uint8_t>& out, uint32_t field_num, std::span<const uint8_t> bytes) {
    append_varint(out, (static_cast<uint64_t>(field_num) << 3) | 2u);
    append_varint(out, bytes.size());
    out.insert(out.end(), bytes.begin(), bytes.end());
}

bool read_varint(std::span<const uint8_t> buf, std::size_t& pos, uint64_t& out) noexcept {
    uint64_t result = 0;
    unsigned shift = 0;
    while (pos < buf.size() && shift < 64) {
        uint8_t b = buf[pos++];
        result |= static_cast<uint64_t>(b & 0x7Fu) << shift;
        if ((b & 0x80u) == 0) {
            out = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

bool skip_field(std::span<const uint8_t> buf, std::size_t& pos, uint32_t wire_type) noexcept {
    switch (wire_type) {
        case 0: {
            uint64_t dummy = 0;
            return read_varint(buf, pos, dummy);
        }
        case 1:
            if (buf.size() - pos < 8) return false;
            pos += 8;
            return true;
        case 2: {
            uint64_t len = 0;
            if (!read_varint(buf, pos, len) || len > buf.size() - pos) return false;
            pos += static_cast<std::size_t>(len);
            return true;
        }
        case 5:
            if (buf.size() - pos < 4) return false;
            pos += 4;
            return true;
        default:
            return false;
    }
}

}  // namespace

std::vector<uint8_t> encode_control_packet(const ControlPacket& pkt) {
    std::vector<uint8_t> out;
    out.reserve(pkt.body.size() + 32);
    append_int32_field(out, 1, pkt.command);
    if (pkt.context) append_int32_field(out, 2, *pkt.context);
    if (pkt.version) append_int32_field(out, 3, *pkt.version);
    if (pkt.compress) append_int32_field(out, 4, *pkt.compress);
    if (pkt.extra_int) append_int32_field(out, 5, *pkt.extra_int);
    if (pkt.extra_bytes) append_bytes_field(out, 6, *pkt.extra_bytes);
    if (!pkt.body.empty()) append_bytes_field(out, 7, pkt.body);
    return out;
}

std::optional<ControlPacket> decode_control_packet(std::span<const uint8_t> wire) {
    ControlPacket pkt;
    bool has_command = false;
    std::size_t pos = 0;
    while (pos < wire.size()) {
        uint64_t tag = 0;
        if (!read_varint(wire, pos, tag)) return std::nullopt;
        uint32_t field_num = static_cast<uint32_t>(tag >> 3);
        uint32_t wire_type = static_cast<uint32_t>(tag & 0x7u);

        if (field_num == 1 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.command = static_cast<int32_t>(v);
            has_command = true;
        } else if (field_num == 2 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.context = static_cast<int32_t>(v);
        } else if (field_num == 3 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.version = static_cast<int32_t>(v);
        } else if (field_num == 4 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.compress = static_cast<int32_t>(v);
        } else if (field_num == 5 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.extra_int = static_cast<int32_t>(v);
        } else if (field_num == 6 && wire_type == 2) {
            uint64_t len = 0;
            if (!read_varint(wire, pos, len) || len > wire.size() - pos) return std::nullopt;
            pkt.extra_bytes.emplace(wire.begin() + static_cast<std::ptrdiff_t>(pos),
                                    wire.begin() + static_cast<std::ptrdiff_t>(pos + len));
            pos += static_cast<std::size_t>(len);
        } else if (field_num == 7 && wire_type == 2) {
            uint64_t len = 0;
            if (!read_varint(wire, pos, len) || len > wire.size() - pos) return std::nullopt;
            pkt.body.assign(wire.begin() + static_cast<std::ptrdiff_t>(pos),
                            wire.begin() + static_cast<std::ptrdiff_t>(pos + len));
            pos += static_cast<std::size_t>(len);
        } else {
            if (!skip_field(wire, pos, wire_type)) return std::nullopt;
        }
    }
    if (!has_command) return std::nullopt;
    return pkt;
}

std::vector<uint8_t> encode_proxy_packet(const ProxyPacket& pkt) {
    std::vector<uint8_t> out;
    out.reserve(pkt.body.size() + 16);
    append_int32_field(out, 1, pkt.command);
    if (pkt.reserve) append_int32_field(out, 2, *pkt.reserve);
    if (!pkt.body.empty()) append_bytes_field(out, 3, pkt.body);
    return out;
}

std::optional<ProxyPacket> decode_proxy_packet(std::span<const uint8_t> wire) {
    ProxyPacket pkt;
    bool has_command = false;
    std::size_t pos = 0;
    while (pos < wire.size()) {
        uint64_t tag = 0;
        if (!read_varint(wire, pos, tag)) return std::nullopt;
        uint32_t field_num = static_cast<uint32_t>(tag >> 3);
        uint32_t wire_type = static_cast<uint32_t>(tag & 0x7u);

        if (field_num == 1 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.command = static_cast<int32_t>(v);
            has_command = true;
        } else if (field_num == 2 && wire_type == 0) {
            uint64_t v = 0;
            if (!read_varint(wire, pos, v)) return std::nullopt;
            pkt.reserve = static_cast<int32_t>(v);
        } else if (field_num == 3 && wire_type == 2) {
            uint64_t len = 0;
            if (!read_varint(wire, pos, len) || len > wire.size() - pos) return std::nullopt;
            pkt.body.assign(wire.begin() + static_cast<std::ptrdiff_t>(pos),
                            wire.begin() + static_cast<std::ptrdiff_t>(pos + len));
            pos += static_cast<std::size_t>(len);
        } else {
            if (!skip_field(wire, pos, wire_type)) return std::nullopt;
        }
    }
    if (!has_command) return std::nullopt;
    return pkt;
}

std::vector<uint8_t> frame_u32be(std::span<const uint8_t> payload) {
    std::vector<uint8_t> out(4 + payload.size());
    uint32_t len_be = htonl(static_cast<uint32_t>(payload.size()));
    std::memcpy(out.data(), &len_be, 4);
    if (!payload.empty()) {
        std::memcpy(out.data() + 4, payload.data(), payload.size());
    }
    return out;
}

std::vector<uint8_t> encode_new_udp(uint32_t session_id,
                                    uint32_t dst_ipv4_be,
                                    uint16_t dst_port_be,
                                    uint16_t channel_id,
                                    std::span<const uint8_t> payload,
                                    bool encrypt_on,
                                    uint8_t xor_key_byte) {
    const bool do_xor = encrypt_on && (xor_key_byte != 0);
    std::vector<uint8_t> out(build_9240::kNewUdpHeaderBytes + payload.size());

    uint32_t sid_be = htonl(session_id);
    uint16_t cid_be = htons(channel_id);
    std::memcpy(out.data() + 0, &sid_be, 4);
    out[4] = static_cast<uint8_t>((do_xor ? build_9240::kUdpFlagEncrypted : 0u) |
                                  build_9240::kUdpFlagBase);
    out[5] = build_9240::kAtypIpv4;
    std::memcpy(out.data() + 6, &dst_ipv4_be, 4);
    std::memcpy(out.data() + 10, &dst_port_be, 2);
    std::memcpy(out.data() + 12, &cid_be, 2);
    if (!payload.empty()) {
        std::memcpy(out.data() + 14, payload.data(), payload.size());
    }

    if (do_xor) {
        // Matches tun2proxy.dll @ 0x1008730d: XOR starting at offset 5 (length = 9 + payload_len).
        crypto::xor_in_place(std::span<uint8_t>(out.data() + 5, out.size() - 5), xor_key_byte);
    }
    return out;
}

std::optional<NewUdpPacket> decode_new_udp(std::span<const uint8_t> datagram,
                                           bool encrypt_on,
                                           uint8_t xor_key_byte) {
    if (datagram.size() < build_9240::kNewUdpHeaderBytes) {
        return std::nullopt;
    }

    std::vector<uint8_t> buf(datagram.begin(), datagram.end());
    uint8_t flags = buf[4];
    if ((flags & build_9240::kUdpFlagEncrypted) != 0 && encrypt_on && xor_key_byte != 0) {
        // Matches tun2proxy.dll @ 0x100850f2: XOR buf[5..end] (length = len - 5).
        crypto::xor_in_place(std::span<uint8_t>(buf.data() + 5, buf.size() - 5), xor_key_byte);
    }

    if (buf[5] != build_9240::kAtypIpv4) {
        return std::nullopt;
    }

    NewUdpPacket pkt;
    uint32_t sid_be = 0;
    uint16_t cid_be = 0;
    std::memcpy(&sid_be, buf.data() + 0, 4);
    pkt.session_id = ntohl(sid_be);
    pkt.flags = flags;
    pkt.atyp = buf[5];
    std::memcpy(&pkt.ipv4_be, buf.data() + 6, 4);
    std::memcpy(&pkt.port_be, buf.data() + 10, 2);
    std::memcpy(&cid_be, buf.data() + 12, 2);
    pkt.channel_id = ntohs(cid_be);
    pkt.payload.assign(buf.begin() + static_cast<std::ptrdiff_t>(build_9240::kNewUdpHeaderBytes),
                       buf.end());
    return pkt;
}

}  // namespace gearup::proto
