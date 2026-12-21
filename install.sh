#!/usr/bin/env bash
set -euo pipefail

# Builds and installs gearup-linux + gearup-linux-gui + desktop menu icon
# into PREFIX (default: ~/.local) — no sudo required for installation.
#
# Usage:
#   ./install.sh
#   PREFIX=/custom/dir ./install.sh

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="${PREFIX:-$HOME/.local}"
BIN_DIR="${PREFIX}/bin"
SHARE_DIR="${PREFIX}/share/gearup-linux"
APP_DIR="${PREFIX}/share/applications"
ICON_DIR="${PREFIX}/share/icons/hicolor/scalable/apps"

echo "[install] Building gearup-linux (CLI + Qt6 GUI)..."
cmake -S "${SCRIPT_DIR}" -B "${SCRIPT_DIR}/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_GUI=ON
cmake --build "${SCRIPT_DIR}/build" --target gearup-linux gearup-linux-gui

mkdir -p "${BIN_DIR}" "${SHARE_DIR}" "${APP_DIR}" "${ICON_DIR}"

install -m 755 "${SCRIPT_DIR}/build/gearup-linux" "${BIN_DIR}/gearup-linux"
install -m 755 "${SCRIPT_DIR}/build/gearup-linux-gui" "${BIN_DIR}/gearup-linux-gui"
install -m 755 "${SCRIPT_DIR}/scripts/gearup-run" "${BIN_DIR}/gearup-run"
install -m 755 "${SCRIPT_DIR}/scripts/gearup-genshin" "${BIN_DIR}/gearup-genshin"
install -m 755 "${SCRIPT_DIR}/scripts/gearup-tproxy.sh" "${SHARE_DIR}/gearup-tproxy.sh"
install -m 755 "${SCRIPT_DIR}/scripts/gearup-elevated-boost.sh" "${SHARE_DIR}/gearup-elevated-boost.sh"

install -m 644 "${SCRIPT_DIR}/assets/gearup-linux.svg" "${ICON_DIR}/gearup-linux.svg"
# Give launchers a fresh cache key while keeping the icon matching the app ID.
ln -sfn gearup-linux.svg "${ICON_DIR}/gearup-linux-booster.svg"

sed "s|@BIN_DIR@|${BIN_DIR}|g" "${SCRIPT_DIR}/assets/gearup-linux.desktop.in" > "${APP_DIR}/gearup-linux.desktop"
chmod 644 "${APP_DIR}/gearup-linux.desktop"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "${APP_DIR}" >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f -t "${PREFIX}/share/icons/hicolor" >/dev/null 2>&1 || true
fi
if [[ "${XDG_CURRENT_DESKTOP:-}" == *KDE* ]] && command -v kbuildsycoca6 >/dev/null 2>&1; then
    kbuildsycoca6 || true
fi

echo "[install] Installed successfully into ${PREFIX}:"
echo "  GUI app:      ${BIN_DIR}/gearup-linux-gui"
echo "  CLI binary:   ${BIN_DIR}/gearup-linux"
echo "  Game wrapper: ${BIN_DIR}/gearup-run"
echo "  Desktop icon: ${APP_DIR}/gearup-linux.desktop"
if [[ ":${PATH}:" != *":${BIN_DIR}:"* ]]; then
    echo "  NOTE: Add ${BIN_DIR} to your PATH to run 'gearup-linux-gui' from any shell."
fi
