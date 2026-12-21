# gearup-linux

Нативный open-source клиент **GearUP Booster PC** для **Linux (x86_64)** на C++20 — с **графическим интерфейсом (Qt6)**, ярлыком в меню приложений и консольным режимом. Без Windows VM, без Wine и без прошивки роутера.

> **Важно / Scope Notice:** Проект предназначен исключительно для работы с **вашим легитимным аккаунтом и активной подпиской GearUP Booster PC** под Linux. Клиент использует официальный OAuth/AuthCode-вход и штатные серверы авторизации GearUP; обхода подписки или авторизации здесь нет и не будет.

## Как это работает

```
  GearUP Linux GUI (Qt6, ~30 MB RAM)
   ├─ Вход в 1 клик через браузер (Google / Steam / Discord / VK) или Email
   ├─ Поиск игры, выбор региона (sid) и ноды ускорения
   └─ Кнопка BOOST -> один графический запрос пароля (pkexec) -> TPROXY + туннель
                      (при нажатии STOP правила nftables снимаются автоматически без второго пароля)

  Игра (Genshin Impact / Steam / Lutris)
        │  запущена в user cgroup2 slice `gearup.slice` (кнопка в GUI или gearup-run)
        ▼
  Linux nftables TPROXY (только процессы внутри `gearup.slice`, остальная система не трогается)
        │  TCP -> 127.0.0.1:19800, UDP -> 127.0.0.1:19801
        ▼
  gearup-linux (C++20 epoll daemon, ~10 MB RAM)
   ├─ Control Plane: TCP glg.booster.gearupportal.com:8764 (Protobuf + RSA-512 -> Stateful RC4)
   ├─ Relay Control: TCP <node_ip>:<port> (ProxyPacket + RC2-128-ECB + 60s heartbeat)
   └─ Data Plane:    TCP ProxyPacket cmd=8 + UDP new_udp_proto (14B header + XOR)
```

Полная спецификация протокола (реверс официальной сборки GearUP PC `2.59.0.490` / `9240`): [docs/PROTOCOL.md](docs/PROTOCOL.md).

## Быстрая установка (GUI + ярлык в меню приложений)

### 1. Зависимости

**Arch Linux / CachyOS / SteamOS:**
```bash
sudo pacman -S --needed base-devel cmake ninja openssl zlib curl qt6-base nftables iproute2 polkit
```

**Ubuntu / Debian:**
```bash
sudo apt install build-essential cmake ninja-build libssl-dev zlib1g-dev libcurl4-openssl-dev qt6-base-dev nftables iproute2 pkexec
```

**Fedora:**
```bash
sudo dnf install gcc-c++ cmake ninja-build openssl-devel zlib-devel libcurl-devel qt6-qtbase-devel nftables iproute polkit
```

*(Если нужен только консольный бинарник без GUI — собирайте с `-DBUILD_GUI=OFF`.)*

### 2. Сборка и установка

```bash
git clone https://github.com/M4t1e/gearup-linux.git
cd gearup-linux
./install.sh
```

Скрипт `./install.sh` сам соберёт `gearup-linux` и `gearup-linux-gui`, положит бинарники в `~/.local/bin/` и добавит иконку **GearUP Linux** в меню приложений (`sudo` для установки не нужен).

После этого просто открой **GearUP Linux** из меню приложений (или запусти `gearup-linux-gui`):
1. Нажми **Google / Steam / Discord / VK** (откроется браузер — войди в свой аккаунт GearUP).
2. Найди игру в поиске (например, `Genshin`), выбери регион и ноду.
3. Нажми **ВКЛЮЧИТЬ УСКОРЕНИЕ (BOOST)** -> введи пароль один раз в окне `pkexec`.
4. Нажми **Запустить Genshin Impact (AAGL)** (или выбери любой другой лаунчер / скопируй строку для Steam Launch Options: `gearup-run %command%`).

Удалить установленные файлы: `./uninstall.sh`.

## Сборка вручную и тесты

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure -V
```

Запуск GUI прямо из папки сборки (без установки):
```bash
./build/gearup-linux-gui
```

## Использование через CLI (если без GUI)

```bash
gearup-linux test-handshake
gearup-linux login
gearup-linux games --search Genshin
gearup-linux zones --gid <GID>
gearup-linux nodes --gid <GID> --sid <SID>

# Терминал 1:
sudo ./scripts/gearup-tproxy.sh up --uid "$(id -u)"
sudo gearup-linux boost --session-file "$HOME/.config/gearup-linux/session.json" --gid <GID> --sid <SID> --verbose

# Терминал 2 (от обычного пользователя):
gearup-genshin
# или:
gearup-run <команда> [аргументы...]
```

## Статус проверки (честно)

- **Проверено unit-тестами + локальным mock-relay + offscreen GUI smoke-test (`ctest`):** MD5 (`AdjustKeySize`), Stateful RC4, RC2-128-ECB (RFC 2268 + побайтно с OpenSSL `EVP_rc2_ecb`), RSA-512 keygen/PKCS#1 v1.5, Protobuf `ControlPacket`/`ProxyPacket`, zlib, 14-байтный `new_udp_proto` + XOR, TCP `cmd=8` handshake + echo, UDP XOR echo, запуск и закрытие Qt6 GUI (`QT_QPA_PLATFORM=offscreen`).
- **Проверено на живых серверах GearUP:** TCP RSA-512 -> 16-byte Stateful RC4 handshake на `glg.booster.gearupportal.com:8764`, шифрованный обмен `cmd=95537`/`95539`, выдача OAuth-ссылок на `win.booster.gearupportal.com/login/social/url/`.
- **Требует живой проверки с оплаченным аккаунтом:** полный авторизованный цикл `login (95554) -> games (95539) -> zones (95540) -> nodes (95541) -> Tun2ProxySocket (cmd=1) -> реальный игровой трафик`. Если на реальной ноде встретится расхождение в JSON-полях ответа, запустите `gearup-linux nodes --gid <GID> --sid <SID> --raw` и откройте issue (удалив `token`/`password`).

## Лицензия

MIT — см. [LICENSE](LICENSE).
