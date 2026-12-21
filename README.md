# gearup-linux

Нативный open-source клиент **GearUP Booster PC** для **Linux (x86_64)** на C++20 — без Windows VM, без Wine и без прошивки роутера.

> **Важно / Scope Notice:** Проект предназначен исключительно для работы с **вашим легитимным аккаунтом и активной подпиской GearUP Booster PC** под Linux. Клиент использует официальный OAuth/AuthCode-вход и штатные серверы авторизации GearUP; обхода подписки или авторизации здесь нет и не будет.

## Как это работает

```
  Игра (Genshin Impact / Steam / Lutris)
        │  запущена в user cgroup2 slice `gearup.slice` (scripts/gearup-run)
        ▼
  Linux nftables TPROXY (только процессы внутри `gearup.slice`, остальная система не трогается)
        │  TCP -> 127.0.0.1:19800, UDP -> 127.0.0.1:19801
        ▼
  gearup-linux (C++20 epoll daemon, ~10 MB RAM)
   ├─ Control Plane: TCP glg.booster.gearupportal.com:8764 (Protobuf + RSA-512 -> Stateful RC4)
   ├─ OAuth Login:   HTTPS win.booster.gearupportal.com (/login/social/url -> status -> cmd=95554)
   ├─ Relay Control: TCP <node_ip>:<port> (ProxyPacket + RC2-128-ECB + 60s heartbeat)
   └─ Data Plane:    TCP ProxyPacket cmd=8 + UDP new_udp_proto (14B header + XOR)
```

Полная спецификация протокола (реверс официальной сборки GearUP PC `2.59.0.490` / `9240`): [docs/PROTOCOL.md](docs/PROTOCOL.md).

## Зависимости для сборки

Требуется компилятор с поддержкой C++20 (`g++` или `clang++`), `cmake`, `openssl`, `zlib`, `libcurl`, а для запуска прозрачного перехвата — `nftables`, `iproute2`, `systemd`.

**Arch Linux / CachyOS / SteamOS:**
```bash
sudo pacman -S --needed base-devel cmake ninja openssl zlib curl nftables iproute2
```

**Ubuntu / Debian:**
```bash
sudo apt install build-essential cmake ninja-build libssl-dev zlib1g-dev libcurl4-openssl-dev nftables iproute2
```

**Fedora:**
```bash
sudo dnf install gcc-c++ cmake ninja-build openssl-devel zlib-devel libcurl-devel nftables iproute
```

## Сборка и тесты

```bash
git clone https://github.com/M4t1e/gearup-linux.git
cd gearup-linux
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure -V
```

Быстрая проверка связи с живыми серверами GearUP (без авторизации):
```bash
./build/gearup-linux test-handshake
./build/gearup-linux oauth-urls
```

## Использование

### 1. Вход в аккаунт GearUP PC

Через браузерный OAuth (Google / Steam / Discord / VK):
```bash
./build/gearup-linux login
```
Или через email-код:
```bash
./build/gearup-linux login-email you@example.com
```
Сессия сохраняется в `~/.config/gearup-linux/session.json` с правами `0600`. Проверить статус:
```bash
./build/gearup-linux status
```

### 2. Найти `gid` игры и `sid` региона (пример: Genshin Impact)

```bash
./build/gearup-linux games --search Genshin
./build/gearup-linux zones --gid <GID>
./build/gearup-linux nodes --gid <GID> --sid <SID>
```

### 3. Включить TPROXY (только для `gearup.slice`) и запустить ускорение

В терминале 1 (нужен `sudo` только для `nftables` и `IP_TRANSPARENT` сокетов):
```bash
sudo ./scripts/gearup-tproxy.sh up --uid "$(id -u)"
sudo HOME="$HOME" ./build/gearup-linux boost --gid <GID> --sid <SID> --verbose
```
*(Флаг `HOME="$HOME"` нужен, чтобы `sudo` прочитал `~/.config/gearup-linux/session.json` вашего обычного пользователя.)*

### 4. Запустить игру внутри `gearup.slice`

В терминале 2 (от обычного пользователя, **не** от `root`):
```bash
# Genshin Impact через An Anime Game Launcher:
./scripts/gearup-genshin

# Любая другая игра / лаунчер:
./scripts/gearup-run <команда> [аргументы...]

# В Steam Launch Options:
# /путь/к/gearup-linux/scripts/gearup-run %command%
```

После завершения игры нажмите `Ctrl+C` в окне `gearup-linux` и уберите правила `nftables`:
```bash
sudo ./scripts/gearup-tproxy.sh down
```

## Статус проверки (честно)

- **Проверено unit-тестами + локальным mock-relay (`ctest`):** MD5 (`AdjustKeySize`), Stateful RC4, RC2-128-ECB (RFC 2268 + PKCS#7), RSA-512 keygen/PKCS#1 v1.5, Protobuf `ControlPacket`/`ProxyPacket`, zlib, 14-байтный `new_udp_proto` + XOR, TCP `cmd=8` handshake + echo, UDP XOR echo.
- **Проверено на живых серверах GearUP:** TCP RSA-512 -> 16-byte Stateful RC4 handshake на `glg.booster.gearupportal.com:8764`, шифрованный обмен `cmd=95537`/`95539`, выдача OAuth-ссылок на `win.booster.gearupportal.com/login/social/url/`.
- **Требует живой проверки с оплаченным аккаунтом:** полный авторизованный цикл `login (95554) -> games (95539) -> zones (95540) -> nodes (95541) -> Tun2ProxySocket (cmd=1) -> реальный игровой трафик`. Если на реальной ноде встретится расхождение в JSON-полях ответа, запустите `./build/gearup-linux nodes --gid <GID> --sid <SID> --raw` или `raw-rpc` и откройте issue с логом (удалив `token`/`password`).

## Лицензия

MIT — см. [LICENSE](LICENSE).
