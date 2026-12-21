# gearup-linux

Неофициальный клиент **GearUP Booster PC** для **Linux (x86_64)**. Работает нативно на C++20 и Qt6. Графический интерфейс ориентирован на [Windows-версию GearUP](https://www.gearupbooster.com/support/how-to-use-gearup.html). Также доступен консольный режим.

> Для просмотра каталога достаточно гостевого доступа. Для ускорения нужен собственный аккаунт с действующей подпиской GearUP Booster PC. Вход проходит через сервисы GearUP.

## Как это работает

```
  GearUP Linux GUI (Qt6)
   ├─ Главная, поиск с подсказками, полный каталог и закреплённые игры
   ├─ Вход через браузер (Google, Steam, Discord, VK) или код из письма
   ├─ Выбор региона, автоматический подбор узла или ручное подключение
   ├─ Запуск через Steam или выбранный исполняемый файл
   └─ График задержки, счётчики TCP/UDP, окно статистики и системный трей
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

Для обновления запустите `./install.sh` ещё раз. Чтобы удалить установленные файлы, используйте `./uninstall.sh`.

## Первое подключение

1. Откройте **GearUP Linux** из меню приложений. Нажмите **Ctrl+F** и введите название игры. Поиск учитывает псевдонимы из каталога, например `геншин`. Нажмите **Enter**, чтобы открыть первое совпадение. Во вкладке **Игры** страницы переключаются стрелками или колесом мыши.
2. Нажмите на обложку и войдите в GearUP. Если доступно несколько регионов, выберите нужный. При повторном запуске клиент использует сохранённый регион игры. В меню **☰ → Настройки** можно отключить запоминание и быстрое ускорение.
3. Подтвердите системный запрос `pkexec`. Когда появится статус **Ускорение активно**, нажмите **Запустить игру**. Клиент ищет совпадения названий в локальных манифестах Steam. Если совпадений нет, выберите исполняемый файл Linux или лаунчер. Путь сохраняется отдельно для каждой игры и имеет приоритет над Steam.
4. Для остановки нажмите **Отключить**. Если доступен системный трей, закрытие окна во время ускорения по умолчанию оставляет туннель активным. Остановить его можно через меню значка в трее.

При наведении на обложку значок **+** закрепляет игру, стрелка переносит её на первое место, а крестик убирает из избранного. На главной видны первые четыре закреплённые игры. Свободные места занимают рекомендации. Раздел **Мои игры** показывает весь список закреплённых игр.

### Узлы и маршруты

Для ручной настройки нажмите шестерёнку на обложке. В режиме **Авто** клиент проверяет до 12 узлов и выбирает ответивший узел с наименьшей суммой времени TCP-подключения и задержки дальнейшего участка, если GearUP её передал. Значение на графике — оценка, которая может отличаться от пинга в игре. Для повторной проверки нажмите **Проверить пинг**.

| Режим | Какой трафик проходит через туннель |
| --- | --- |
| **Авто-маршруты игры** | IPv4-подсети игровых серверов из `route_table` за вычетом исключений. Подходит для нескольких окон и разных лаунчеров. |
| **Весь трафик системы** | Внешний TCP/UDP-трафик IPv4 текущего пользователя с исключениями для служебных адресов. Требует отдельного нажатия **Ускорить**. |
| **Только gearup.slice** | Процессы в `gearup.slice`. Для Steam скопируйте **Параметры Steam** в параметры запуска конкретной игры. Для запуска из терминала используйте `gearup-run`. |

В режимах `global` и `cgroup` скрипт по умолчанию блокирует внешний IPv6 в выбранной области. Для всех режимов требуется поддержка nftables TPROXY. После подключения кнопка **Статистика поверх окон** показывает таймер, оценку задержки и скорость TCP. Видимость поверх полноэкранной игры зависит от оконного менеджера.

Каталог и обложки кэшируются локально. При сбое обновления откройте **Игры** и нажмите кнопку обновления. Диагностика и журнал доступны на главной. Настройки сохраняются в `~/.config/gearup-linux/ui.json` или в соответствующем каталоге `XDG_CONFIG_HOME`.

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

## Проверки

При наличии Qt6 Test цель `gearup_gui_workflows` проверяет поиск и навигацию, избранное, выбор региона и узла, перенос настроек, манифесты Steam, обработку статистики и остановку тестового процесса. Проверки интерфейса используют временный профиль и тестовые данные без запуска `pkexec`.

- **Проверено unit-тестами + локальным mock-relay + offscreen GUI smoke-test (`ctest`):** MD5 (`AdjustKeySize`), Stateful RC4, RC2-128-ECB (RFC 2268 + побайтно с OpenSSL `EVP_rc2_ecb`), RSA-512 keygen/PKCS#1 v1.5, Protobuf `ControlPacket`/`ProxyPacket`, zlib, 14-байтный `new_udp_proto` + XOR, локаленезависимый JSON-парсер (`ru_RU.UTF-8`), нормализация и слияние CIDR `route_table`, TCP `cmd=8` + UDP XOR mock-relay, запуск и закрытие Qt6 GUI (`QT_QPA_PLATFORM=offscreen`).
- **Ранее проверено на реальных серверах GearUP с оплаченным аккаунтом** —  Google OAuth → `95554` → `95537` (v9300, `200 OK`) → `95539` (3 804 игры) → `95540` (регионы Genshin) → `95541` (335 `tun2proxy`-нод + 335 объединённых `route_table` VPN-подсетей без перекрытий) → `95556` `StartAcc` → `Tun2ProxySocket` `cmd=1` (`<channel>@<uid>`, `result=0`, `session_id`) → `cmd=4` heartbeat → живой `nftables TPROXY` TCP (выход `CF-RAY: FRA`, Франкфурт) и UDP (`new_udp_proto` с сохранением `channel_id` для мультиокон).

## Лицензия

MIT — см. [LICENSE](LICENSE).
