#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD_DIR=${1:-"$ROOT/build"}
KEEP_PRELOAD=${KEEP_PRELOAD:-1}

SNAPSHOT_OUTPUT=$("$ROOT/scripts/krdp/snapshot-working.sh")
echo "$SNAPSHOT_OUTPUT"
SNAPSHOT_DIR=$(echo "$SNAPSHOT_OUTPUT" | awk -F= '/^SNAPSHOT=/{print $2}')
if [ -z "$SNAPSHOT_DIR" ]; then
  echo "Could not determine snapshot directory" >&2
  exit 1
fi

cmake --install "$BUILD_DIR"

mkdir -p "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d"
rm -f "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/31-cliprdr-debug.conf"

if [ "$KEEP_PRELOAD" = "1" ]; then
  cat > "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/40-clipfix-preload.conf" <<EOF
[Service]
Environment=LD_PRELOAD=$HOME/.local/lib/libkrdp_clipfix.so
EOF
else
  rm -f "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/40-clipfix-preload.conf"
fi

set +e
systemctl --user daemon-reload
systemctl --user restart app-org.kde.krdpserver.service
sleep 1
systemctl --user --no-pager --full status app-org.kde.krdpserver.service | sed -n '1,80p'
STATUS=$?
set -e

if [ $STATUS -ne 0 ]; then
  echo "Service restart failed, rolling back snapshot: $SNAPSHOT_DIR" >&2
  "$ROOT/scripts/krdp/restore-snapshot.sh" "$SNAPSHOT_DIR"
  exit 1
fi

echo "SAFE_UPDATE_OK snapshot=$SNAPSHOT_DIR keep_preload=$KEEP_PRELOAD"
