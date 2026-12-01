#!/usr/bin/env bash
set -euo pipefail
# Wait for Plasma/Portal/PipeWire to settle after autologin, then restart KRDP.
sleep 25

if ss -tn '( sport = :3389 or dport = :3389 )' 2>/dev/null | awk 'NR>1 && $1 == "ESTAB" { found=1 } END { exit(found ? 0 : 1) }'; then
  logger -t krdp-postlogin-restart 'Skipping post-login KRDP restart because an RDP session is already established'
  exit 0
fi

systemctl --user restart plasma-xdg-desktop-portal-kde.service xdg-desktop-portal.service pipewire.service wireplumber.service || true
systemctl --user restart app-org.kde.krdpserver.service || true
