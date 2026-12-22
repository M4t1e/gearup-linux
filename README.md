# GearUP Linux

An unofficial desktop client for **GearUP Booster PC** on Linux (x86-64). Pick a game and its server region, then launch it as usual through Steam, Wine, Proton, or your preferred launcher. GearUP Linux selects a relay, shows estimated latency, and tracks how long your game uses the connection.

You can browse the catalog as a guest. Boosting requires a GearUP account with an active **PC subscription**. The interface is available in **English** and **Russian**.

[Screenshots](#screenshots) · [Install](#install) · [Start playing](#start-playing) · [Routing modes](#routing-modes) · [Troubleshooting](#troubleshooting) · [Update or uninstall](#update-or-uninstall)

## Screenshots

<table>
  <tr>
    <td align="center" width="50%">
      <a href="docs/images/home.png"><img src="docs/images/home.png" alt="Home screen with featured games, account, favorites, and diagnostics"></a>
      <br><strong>Home</strong>
    </td>
    <td align="center" width="50%">
      <a href="docs/images/catalog.png"><img src="docs/images/catalog.png" alt="Game catalog with search, filters, and a grid of game covers"></a>
      <br><strong>Game catalog</strong>
    </td>
  </tr>
  <tr>
    <td align="center" width="50%">
      <a href="docs/images/settings.png"><img src="docs/images/settings.png" alt="Genshin Impact settings with server region, relay, routing mode, and launch options"></a>
      <br><strong>Game settings</strong>
    </td>
    <td align="center" width="50%">
      <a href="docs/images/boost.png"><img src="docs/images/boost.png" alt="Active boost with elapsed time, latency graph, and network statistics"></a>
      <br><strong>Active boost</strong>
    </td>
  </tr>
</table>

*Click a screenshot to view it at full size. The connection statistics are sample data.*

## Install

### 1. Install dependencies

Choose your distribution. The desktop app needs a running polkit authentication agent and a Linux kernel with nftables TPROXY support.

**Arch Linux / CachyOS**

```bash
sudo pacman -S --needed git base-devel cmake ninja openssl curl qt6-base qt6-svg qt6-tools nftables iproute2 polkit
```

**Debian / Ubuntu**

```bash
sudo apt install git build-essential cmake ninja-build libssl-dev zlib1g-dev libcurl4-openssl-dev qt6-base-dev qt6-svg-dev qt6-tools-dev qt6-l10n-tools nftables iproute2 pkexec
```

**Fedora**

```bash
sudo dnf install git gcc-c++ cmake ninja-build openssl-devel zlib-ng-compat-devel libcurl-devel qt6-qtbase-devel qt6-qtsvg-devel qt6-qttools-devel nftables iproute polkit
```

### 2. Build and install the app

Run these commands as your regular desktop user.

```bash
git clone https://github.com/M4t1e/gearup-linux.git
cd gearup-linux
./install.sh
```

The installer builds the desktop app and command-line client, installs them under `~/.local`, and adds **GearUP Linux** to your applications menu. You can also start it with `~/.local/bin/gearup-linux-gui`.

## Start playing

**Choose your language** from **☰ → Language** in the top-right corner. The app starts in Russian on Russian-language systems and in English elsewhere. Switching languages takes effect immediately, even during a session. GearUP remembers your choice.

1. Press **Ctrl+F**, search for your game, and click its cover. Sign in through your browser or use the code sent to your email.
2. Choose the region where your **game server** is located. Leave the relay on **Auto** for the first connection. To pick a relay yourself, use the gear icon on the cover and click **Boost game**.
3. Approve the system prompt. The network helper uses `pkexec` to set up temporary routing rules.
4. Once you see **Connected**, launch the game as usual. In the default mode, you can also connect while the game is running.

**Boosting** appears when the client delivers the first server reply to your game through GearUP. That starts the timer. It pauses when the game closes its connections or receives no replies for 10 seconds, then resumes when traffic returns.

Click **Disconnect** to stop boosting and reset the timer. Closing the window during a session normally keeps GearUP running in the system tray. You can also stop it from the tray menu.

## Routing modes

Use the gear icon on a game cover to change the mode before connecting. **Game servers** is the default and works with your usual launcher.

| Mode | What goes through GearUP |
| --- | --- |
| **Game servers** | Traffic to the game server networks listed by GearUP. This applies to any app connecting to those addresses. |
| **Via gearup-run** | Traffic from programs launched in `gearup.slice`. This mode requires systemd and cgroup v2. |
| **All applications** | External traffic from apps running under your Linux user account. Click **Boost game** to confirm this mode. |

The client routes TCP and UDP over IPv4. It skips local networks and selected service addresses. **Via gearup-run** and **All applications** also block non-loopback IPv6 for the affected apps by default.

<details>
<summary>Using gearup-run with Steam or a standalone game</summary>

For Steam, open **Settings → Copy Steam launch options** on the Boost screen. Paste the result into the game's **Properties → General → Launch Options** in Steam. Connect in GearUP, then start the game from Steam.

For a standalone game, choose its Linux executable under **Settings → Choose game file**. Connect, then use **Settings → Launch game**. You can also run `~/.local/bin/gearup-run` followed by the game command and its arguments.

</details>

## Troubleshooting

**The timer stays at zero while I'm playing.** Check that the selected region matches the game server. If the game is already online, open **Settings → Game detection** and enter the game's executable name without its path. Clear the field to restore automatic detection. This setting affects the status and timer only. Restricted access to `/proc` can prevent detection.

**The in-game ping differs from the graph.** The graph estimates the time to reach the relay and includes the onward delay when GearUP provides it. Compare routes using the game's own ping display. You can test another relay with **Check ping**.

**GearUP won't connect.** Open **Diagnostics** on the home screen and select **Check connection**. If the system prompt never appears, check that `pkexec` is installed and your desktop's polkit agent is running.

## Update or uninstall

Disconnect and quit GearUP from the tray first. To update, run these commands in the cloned repository.

```bash
git pull --ff-only
./install.sh
```

Run `./uninstall.sh` from the same directory to remove the app. Settings and sign-in data remain in `~/.config/gearup-linux/` or `$XDG_CONFIG_HOME/gearup-linux/`. Keep `session.json` private.

## Command line and development

<details>
<summary>Use the command-line client after installation</summary>

Run the following commands in the same Bash session. Open a link printed by `login` to sign in. The desktop app and CLI share the saved session, so you can skip login if you're already signed in.

```bash
gu="$HOME/.local/bin/gearup-linux"
"$gu" login
```

Search for a game, then enter the `gid` and `sid` values shown for your game and server.

```bash
"$gu" games --search "Counter-Strike"
read -rp 'Game ID (gid) > ' gid
"$gu" zones --gid "$gid"
read -rp 'Server ID (sid) > ' sid
"$gu" nodes --gid "$gid" --sid "$sid" --limit 5
```

If the desktop app is boosting a game, click **Disconnect** first. This example uses the default game server routes. Leave the terminal open while playing. Type `STOP` and press Enter to disconnect and let the helper remove its routing rules.

```bash
config="${XDG_CONFIG_HOME:-$HOME/.config}/gearup-linux"
helpers="$HOME/.local/share/gearup-linux"
"$gu" routes --gid "$gid" --sid "$sid" --out "$config/active_routes.txt" &&
  sudo "$helpers/gearup-elevated-boost.sh" --mode routes --uid "$(id -u)" \
    --session-file "$config/session.json" --routes-file "$config/active_routes.txt" \
    --bin "$gu" --tproxy "$helpers/gearup-tproxy.sh" --gid "$gid" --sid "$sid"
```

</details>

<details>
<summary>Build from source and run tests</summary>

The project uses C++20, CMake 3.20 or later, OpenSSL, zlib, and libcurl. The desktop app uses Qt 6 Widgets, Network, SVG, and Linguist Tools. Qt Test enables the desktop workflow tests.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_GUI=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

Run `./build/gearup-linux-gui` to try the app without installing it. Tests use local fixtures. The UDP routing test runs in an isolated Linux network namespace and may be skipped if `unshare`, `ip`, `nft`, or TPROXY support is unavailable.

For a CLI-only build without Qt, use a separate build directory.

```bash
cmake -S . -B build-cli -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_GUI=OFF
cmake --build build-cli --target gearup-linux
```

</details>

[Protocol notes](docs/PROTOCOL.md) · [MIT license](LICENSE)
