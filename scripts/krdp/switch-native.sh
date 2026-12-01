#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)

"$ROOT/scripts/krdp/snapshot-working.sh"

cmake --install "$ROOT/build"
rm -f "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/40-clipfix-preload.conf"

systemctl --user daemon-reload
systemctl --user restart app-org.kde.krdpserver.service
sleep 1
systemctl --user --no-pager --full status app-org.kde.krdpserver.service | sed -n '1,80p'
