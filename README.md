# gearup-linux

Нативный open-source клиент **GearUP Booster PC** для **Linux (x86_64)** на C++20 — с **графическим интерфейсом (Qt6)**, ярлыком в меню приложений и консольным режимом. Без Windows VM, без Wine и без прошивки роутера.

> **Важно / Scope Notice:** Проект предназначен исключительно для работы с **вашим легитимным аккаунтом и активной подпиской GearUP Booster PC** под Linux. Клиент использует официальный OAuth/AuthCode-вход и штатные серверы авторизации GearUP; обхода подписки или авторизации здесь нет и не будет.

## Как это работает

```
  GearUP Linux GUI (нативный KDE Plasma / Breeze Qt6)
   ├─ Боковая панель в стиле KDE + GearUP: Мои игры (с обложками), Каталог (3800+ игр), Ускорение, Журнал
   ├─ Вход в 1 клик через браузер (Google / Steam / Discord / VK) или Email
   ├─ Живой график пинга, замер RTT до нод, счётчики TCP/UDP (вкл. мультиокна) и трей KDE Plasma
   └─ Кнопка УСКОРИТЬ -> один графический запрос пароля (pkexec) -> nftables TPROXY + туннель
                         (при остановке правила nftables снимаются автоматически без второго пароля)

  Три режима маршрутизации (выбираются в окне «Ускорение»):
   1. Авто-маршруты игры (route_table из cmd=95541, по умолчанию):
      Перехватывает подсети серверов выбранной игры для ВСЕХ окон, мультиокон и любых лаунчеров
      (CnepMaKe6u, Lutris, Steam, AAGL, Wine) без gearup-run; браузер и Discord идут напрямую.
   2. Весь трафик системы (global):
      Ускоряет весь IPv4-трафик пользователя для всех окон и приложений.
   3. Только gearup.slice (cgroup):
      Ускоряет только процессы, запущенные через gearup-run / Steam %command%.
        │
        ▼  Linux nftables TPROXY (SO_MARK=0x79 анти-петля) -> TCP 127.0.0.1:19800, UDP 127.0.0.1:19801
  gearup-linux (C++20 epoll daemon, ~10 MB RAM)
   ├─ Control Plane: TCP glg.booster.gearupportal.com:8764 (Protobuf v9300 + RSA-512 -> Stateful RC4)
   ├─ Relay Control: TCP <node_ip>:<port> (ProxyPacket + RC2-128-ECB + <channel>@<uid> + 60s heartbeat)
   └─ Data Plane:    TCP ProxyPacket cmd=8 + UDP new_udp_proto (14B header + XOR, мультиплексирование channel_id)
```

Полная спецификация протокола (реверс официальной сборки GearUP PC `2.59.0.490` / `9240`): [docs/PROTOCOL.md](docs/PROTOCOL.md).

## Быстрая установка (GUI + ярлык в меню приложений)

### 1. Зависимости

**Arch Linux / CachyOS / SteamOS:**
```bash
sudo pacman -S --needed base-devel cmake ninja openssl zlib curl qt6-base qt6-svg nftables iproute2 polkit
```

**Ubuntu / Debian:**
```bash
sudo apt install build-essential cmake ninja-build libssl-dev zlib1g-dev libcurl4-openssl-dev qt6-base-dev qt6-svg-dev nftables iproute2 pkexec
```

**Fedora:**
```bash
sudo dnf install gcc-c++ cmake ninja-build openssl-devel zlib-devel libcurl-devel qt6-qtbase-devel qt6-qtsvg-devel nftables iproute polkit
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
2. Выбери игру в **«Мои игры»** или найди в **«Каталоге»** (поддерживается русский поиск, например `геншин`), выбери регион, режим (`Авто-маршруты` для любых лаунчеров и мультиокон или `Весь трафик`) и ноду (`★` — ближайшие входные ноды).
3. Нажми **УСКОРИТЬ** -> введи пароль один раз в окне `pkexec` -> запускай игру и сколько угодно мультиокон откуда угодно. При закрытии окна во время активного буста клиент сворачивается в трей KDE Plasma.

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

- **Проверено unit-тестами + локальным mock-relay + offscreen GUI smoke-test (`ctest`):** MD5 (`AdjustKeySize`), Stateful RC4, RC2-128-ECB (RFC 2268 + побайтно с OpenSSL `EVP_rc2_ecb`), RSA-512 keygen/PKCS#1 v1.5, Protobuf `ControlPacket`/`ProxyPacket`, zlib, 14-байтный `new_udp_proto` + XOR, локаленезависимый JSON-парсер (`ru_RU.UTF-8`), нормализация и слияние CIDR `route_table`, TCP `cmd=8` + UDP XOR mock-relay, запуск и закрытие Qt6 GUI (`QT_QPA_PLATFORM=offscreen`).
- **Проверено вживую end-to-end на реальных серверах GearUP (оплаченный аккаунт):** Google OAuth → `95554` → `95537` (v9300, `200 OK`) → `95539` (3 804 игры) → `95540` (регионы Genshin) → `95541` (335 `tun2proxy`-нод + 335 объединённых `route_table` VPN-подсетей без перекрытий) → `95556` `StartAcc` → `Tun2ProxySocket` `cmd=1` (`<channel>@<uid>`, `result=0`, `session_id`) → `cmd=4` heartbeat → живой `nftables TPROXY` TCP (выход `CF-RAY: FRA`, Франкфурт) и UDP (`new_udp_proto` с сохранением `channel_id` для мультиокон).

## Лицензия

MIT — см. [LICENSE](LICENSE).
