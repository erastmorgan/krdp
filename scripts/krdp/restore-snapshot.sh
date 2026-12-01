#!/usr/bin/env bash
set -euo pipefail

if [ $# -ne 1 ]; then
  echo "Usage: $0 <snapshot_dir>" >&2
  exit 2
fi

SNAPSHOT=$1

cp -f "$SNAPSHOT/krdpserver" "$HOME/.local/bin/krdpserver"
cp -f "$SNAPSHOT/libKRdp.so.6.5.5" "$HOME/.local/lib/libKRdp.so.6.5.5"
if [ -f "$SNAPSHOT/libkrdp_clipfix.so" ]; then
  cp -f "$SNAPSHOT/libkrdp_clipfix.so" "$HOME/.local/lib/libkrdp_clipfix.so"
fi
if [ -f "$SNAPSHOT/libkrdp_clipfix.cpp" ]; then
  mkdir -p "$HOME/.local/src"
  cp -f "$SNAPSHOT/libkrdp_clipfix.cpp" "$HOME/.local/src/libkrdp_clipfix.cpp"
fi

mkdir -p "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d"
rm -f "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/31-cliprdr-debug.conf"
rm -f "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/40-clipfix-preload.conf"
if [ -d "$SNAPSHOT/dropins" ]; then
  cp -f "$SNAPSHOT/dropins/"*.conf "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/" 2>/dev/null || true
fi

systemctl --user daemon-reload
systemctl --user restart app-org.kde.krdpserver.service
sleep 1
systemctl --user --no-pager --full status app-org.kde.krdpserver.service | sed -n '1,80p'
