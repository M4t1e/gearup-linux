# GearUP Booster PC Protocol Specification (Build `2.59.0.490` / `9240`)

This document records the wire protocols recovered from the official GearUP Booster PC client (`GearUP-2.59.0-win.exe`, internal build `9240`, `gearup_booster.exe` + `tun2proxy.dll`) for native Linux interoperability with legitimate paid GearUP PC accounts.

---

## Verification Matrix

| Component | Static RE (Build `9240`) | Live Server Verification |
| --- | --- | --- |
| Control Plane TCP framing & Protobuf `Packet` | Verified (`0x57d930..0x57dc60`) | Live verified (`glg.booster.gearupportal.com:8764`) |
| RSA-512 -> 16-byte Stateful RC4 handshake (`cmd=1`) & heartbeat (`cmd=2`) | Verified (`0x56c240`, `0x6b081d`, `0x572938`) | Live verified (16-byte RC4 keys + echoed `cmd=2`) |
| `cmd=95537` (`AuthInit`), `95539` (`GetGameList`), `95540` (`GetGameZones`), `95541` (`GetAccNodes`), `95550` | Verified (`0x5cf630..0x5d1bb0`) | Live verified with `Version >= 9280` (`9300` -> `200 OK`: 3,804 games, Genshin regions, 2,238 relay nodes) |
| Browser OAuth (`GET /login/social/url/` & `/login/social/status/`) | Verified (`0x47d4e4..0x47d9a6`) | Live verified end-to-end (Google login -> `mobile` + `mcode`) |
| Authenticated `95554` -> `95556` (`StartAcc`) -> paid relay session | Verified (`app_service.cpp`, `login_form_v40.cpp`) | Live verified end-to-end with paid account (`95554` -> `95537` -> `95541` -> `95556` `200 OK`) |
| `Tun2ProxySocket` RC2-128-ECB (`EncryptMethod=0x0a`, `cmd=1`, `cmd=4`) | Verified (`0x574790`, `0x56b5e0`, `0x59b68e..0x59ca00`, `0x5aeeb3`) | Live verified on Moscow->Frankfurt node `66.253.35.21:7006` (`result=0`, `session_id`, `use_new_udp_proto=1`, `cmd=4` heartbeat) |
| Data Plane TCP (`ProxyPacket cmd=8`) & UDP (`new_udp_proto` 14B + XOR) | Verified (`tun2proxy.dll @ 0x100454b0`, `0x10087235`, `0x100850a0`) | Live verified through `66.253.35.21:7006`: TCP `cmd=8 -> cmd=9` HTTP reply with `CF-RAY: ...-FRA`, UDP `new_udp_proto` 72B DNS reply from `1.1.1.1:53` |

---

## 1. Control Plane (`LinkHandler`)

- **Endpoint:** `glg.booster.gearupportal.com:8764` (plain TCP, **not** TLS).
- **Framing:** `uint32_be length` (`htonl`) + serialized Protobuf `ControlPacket`.

```protobuf
message ControlPacket {
  required int32 Command  = 1;
  optional int32 Context  = 2;  // monotonically incremented per RPC
  optional int32 Version  = 3;  // >= 9280 required live (9240/9260 -> 401); client defaults to 9300 (override via GEARUP_CLIENT_VERSION)
  optional int32 Compress = 4;  // 0 = raw, 1 = zlib-compressed after RC4 decrypt
  optional int32 ExtraInt = 5;
  optional bytes Extra    = 6;
  optional bytes Body     = 7;
}
```

### 1.1 Key Exchange (`Command = 1`)

1. Client generates a fresh **512-bit RSA keypair** (`e = 65537`).
2. Client constructs plain `Body`:
   ```
   [0x00] || modulus_n_64_be || random_padding(10..59 bytes, each in [0..99])
   ```
   *(Provenance: `nbase::Pack` writes little-endian `uint32(64)` + `n_64` + `uint32(3)` + `01 00 01`, then `SessionKeyService @ 0x6b081d` erases the first 3 bytes and last 7 bytes, leaving leading `0x00` + 64-byte modulus + random tail.)*
3. Server replies with `Command = 1`, `Body = 64-byte RSA PKCS#1 v1.5 ciphertext`.
4. Client decrypts `Body` with its private key to obtain the **16-byte RC4 `session_key`**.
5. All subsequent packets (`Command != 1`) encrypt/decrypt `Body` using **two independent continuous stateful RC4 streams** (`rc4_tx` for outgoing bodies, `rc4_rx` for incoming bodies; RC4 state is **never** reset per packet).
6. If an incoming packet has `Compress == 1`, the client inflates the RC4-decrypted bytes with standard zlib (`inflate`).

### 1.2 Web OAuth & AuthCode Flow (`https://win.booster.gearupportal.com`)

Required header: `GearUP-Booster: 1`.

1. `GET /login/social/url/` -> returns `{"code": 200, "data": {"token": "...", "area": "...", "google_url": "...", "steam_url": "...", "discord_url": "...", "vkontakte_url": "...", "facebook_url": "...", "twitter_url": "..."}}`.
2. User opens a provider URL in a browser and signs into their GearUP account.
3. Client polls `GET /login/social/status/?token=<token>` until `data.mobile` and `data.mcode` are populated.
4. Client sends Control Plane `Command = 95554` with `phone_uid = data.mobile` and `auth_code = data.mcode`.

### 1.3 Verified Control Plane RPC Commands (`app_service.cpp`)

| Command | Hex | Purpose | Request JSON Keys |
| --- | --- | --- | --- |
| `95537` | `0x17531` | Auth / Session Init | `id` (MAC for guest, `phone_uid` if logged in), `machine`, `lang`, `gclid`, `mac`, `skip: true` **OR** `token` (mutually exclusive), `check_version`, `os_ver` (`1000`), `os_bit` (`64`), `os_lang` (`1033` int), `time_zone` (`"3"`), `ie` (`"11"`), `channel` (`""`), `appsflyer_id`. **Must succeed (`200`) on the TCP connection before `95554`, `95539`, `95540`, or `95541` (otherwise server replies `405`).** |
| `95539` | `0x17533` | GetGameList | `dummy` (`"dummy"`), `list_timestamp` (string `""`), `launch_flag` (bool `true`) |
| `95540` | `0x17534` | GetGameZones | `gid` |
| `95541` | `0x17535` | GetAccNodes | `uid`, `gid`, `sid`, `time_zone` (`"3"`); `platform_config` is an optional object map (omitted when empty; sending a string causes `500`) |
| `95554` | `0x17542` | Login (AuthCode) | `phone_uid`, `auth_code`, `mac_uid`, `machine` (omit `force` initially; resend with `"force": "true"` only on `result=409`) |
| `95555` | `0x17543` | Logout | `phone_uid`, `mac_uid` |
| `95556` | `0x17544` | StartAcc / StopAcc | `gid`, `sid`, `acc_id` |

Node objects returned inside `cmd = 95541` (`array`) expose keys: `id`, `name`, `type` (`"tun2proxy"` or `"proxy"`), `ip`, `port`, `tls_port`, `quic_port`, `ingress_name`, `egress_name`, `rtt`, `weight`, `online`, `total`, `vip`. The user's relay `password` is returned in `cmd = 95537` (`AuthInit`).

---

## 2. Relay Node Session Control (`Tun2ProxySocket`)

- **Endpoint:** `<node_ip>:<node_port>` (TCP).
- **Framing:** `uint32_be length` (`htonl`) + serialized Protobuf `ProxyPacket`.

```protobuf
// Extracted verbatim from proxy.proto descriptor in tun2proxy.dll @ 0x2aeae0
message ProxyPacket {
  required int32 Command = 1;
  optional int32 Reserve = 2;
  optional bytes Body    = 3;
}
```

### 2.1 Encryption (`EncryptMethod = 0x0a`)

- **Cipher:** `RC2-128-ECB` (`OpenSSL EVP_rc2_ecb()`, `NID_rc2_ecb = 38`, 8-byte blocks, 16-byte / 128-effective-bit key, PKCS#7 padding, no IV), verified at `gearup_booster.exe @ 0x574790` / `0x772d20` / `0xab4170`.
- **Key derivation (`AdjustKeySize @ 0x56b5e0` + `0x43b280`):**
  - Start with ASCII string `"<node_ip>:<node_port>"`.
  - If `key.size() < 16`: replace with raw 16-byte `MD5(key)`.
  - If `key.size() > 16`: truncate to the first 16 bytes.

### 2.2 Session Login (`Command = 1`) and Heartbeat (`Command = 4`)

- **Login (`cmd = 1`):** RC2-encrypted JSON containing `username` (formatted as **`<channel>@<uid>`**, verified at `AccService::StartVPN @ 0x5db88d -> 0x5dcc66 -> 0x5aeeb3`, where `channel` and `password` come from `cmd = 95537` `AuthInit`), `password`, `game_id`, `zone_id`, `server_id`, `use_new_udp_proto: 1`, `udp_encrypt_on`, `tcp_proxy_encrypt_on`, `support_kcp`, `support_pure_grp`, `support_acclink`, etc. (`session_id` is omitted on initial login and included only on reconnect `@ 0x59b7c9`).
- **Reply (`OnLoginRes @ 0x59c080`):** RC2-encrypted JSON with `result` (`0` = ok), `session_id` (`uint32`), `encrypt_method` (`"XOR"`), `encrypt_key` (string whose first byte `encrypt_key[0]` is the single-byte XOR key), `udp_encrypt_on`, `tcp_proxy_encrypt_on`, `use_new_udp_proto`.
- **Heartbeat (`cmd = 4`):** Sent every 60 seconds (`0xea60` ms @ `0x59c6ae`): RC2-encrypted `{"timestamp": <monotonic_ms>}`.

---

## 3. Relay Node Data Plane (`tun2proxy.dll`)

### 3.1 TCP Stream Channel (`Command = 8`, `0x100454b0`)

1. Client opens a TCP connection to `<node_ip>:<node_port>`.
2. Client sends `uint32_be length` + **unencrypted** `ProxyPacket`:
   - `Command = 8`
   - `Body = '{"session_id": <u32>, "dst_ip": "<ipv4>", "dst_port": <u16>, "need_responce": 1, "via_acclink": 0, "channel_id": <u16>}'`
   *(Note the literal key spelling `"need_responce"` required by the server.)*
3. Server replies with `uint32_be length` + `ProxyPacket` whose JSON body contains `"result": 0`.
4. After the handshake frame, the TCP socket switches to a raw bidirectional byte stream to `dst_ip:dst_port` (optionally XORed byte-for-byte with `encrypt_key[0]` if `tcp_proxy_encrypt_on == 1`).

### 3.2 UDP Channel (`new_udp_proto`, TX `0x10087235` / RX `0x100850a0`)

The Linux client uses one connected UDP socket to `<node_ip>:<node_udp_port>` per client and game server address/port pair. These sockets share the authenticated relay session. A reply on its original socket is matched by the game server address and port, even when the returned channel ID is zero or duplicated. For replies arriving on a different socket, the client checks the server and channel together and discards ambiguous matches.

The symmetric 14-byte header is unchanged.

```
Offset  Size  Field        Notes
0       4     session_id   uint32 big-endian
4       1     flags        ((encrypt_on & 1) << 6) | 0x01  (0x41 encrypted, 0x01 plain)
5       1     atyp         0x01 = IPv4
6       4     ipv4         uint32 network byte order (dst IP on TX, src IP on RX)
10      2     port         uint16 network byte order (dst port on TX, src port on RX)
12      2     channel_id   uint16 big-endian (client UDP flow multiplexer)
14      N     payload      raw UDP payload
```

**XOR rule (`0x10088ad0`):** When `(flags & 0x40) != 0` and `udp_encrypt_on == 1` and `encrypt_key[0] != 0`, every byte from **offset 5 through the end of the datagram** (`len - 5` bytes, covering `atyp`, `ipv4`, `port`, `channel_id`, and `payload`) is XORed with the single byte `encrypt_key[0]`. Bytes `0..4` (`session_id` and `flags`) remain cleartext.
