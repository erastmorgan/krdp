#!/usr/bin/env bash
set -euo pipefail

TS=${1:-$(date +%Y%m%d_%H%M%S)}
BASE="$HOME/.local/share/krdp-snapshots/$TS"
mkdir -p "$BASE"
mkdir -p "$BASE/dropins"

cp -f "$HOME/.local/bin/krdpserver" "$BASE/krdpserver"
cp -f "$HOME/.local/lib/libKRdp.so.6.5.5" "$BASE/libKRdp.so.6.5.5"

if [ -f "$HOME/.local/lib/libkrdp_clipfix.so" ]; then
  cp -f "$HOME/.local/lib/libkrdp_clipfix.so" "$BASE/libkrdp_clipfix.so"
fi

if [ -f "$HOME/.local/src/libkrdp_clipfix.cpp" ]; then
  cp -f "$HOME/.local/src/libkrdp_clipfix.cpp" "$BASE/libkrdp_clipfix.cpp"
fi

if [ -d "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d" ]; then
  cp -f "$HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/"*.conf "$BASE/dropins/" 2>/dev/null || true
fi

sha256sum "$BASE/krdpserver" "$BASE/libKRdp.so.6.5.5" > "$BASE/hashes.sha256"
if [ -f "$BASE/libkrdp_clipfix.so" ]; then
  sha256sum "$BASE/libkrdp_clipfix.so" >> "$BASE/hashes.sha256"
fi
if [ -f "$BASE/libkrdp_clipfix.cpp" ]; then
  sha256sum "$BASE/libkrdp_clipfix.cpp" >> "$BASE/hashes.sha256"
fi

cat "$BASE/hashes.sha256"
echo "SNAPSHOT=$BASE"
