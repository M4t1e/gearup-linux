#!/usr/bin/env bash
set -euo pipefail

PREFIX="${PREFIX:-$HOME/.local}"
rm -f \
    "${PREFIX}/bin/gearup-linux" \
    "${PREFIX}/bin/gearup-linux-gui" \
    "${PREFIX}/bin/gearup-run" \
    "${PREFIX}/bin/gearup-genshin" \
    "${PREFIX}/share/applications/gearup-linux.desktop" \
    "${PREFIX}/share/icons/hicolor/scalable/apps/gearup-linux-booster.svg" \
    "${PREFIX}/share/icons/hicolor/scalable/apps/gearup-linux.svg"
rm -rf "${PREFIX}/share/gearup-linux"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "${PREFIX}/share/applications" >/dev/null 2>&1 || true
fi

echo "[uninstall] Removed gearup-linux from ${PREFIX} (your ~/.config/gearup-linux/session.json was kept)."
