# KRDP Native Transition

Current stable runtime (confirmed working):

- `~/.local/bin/krdpserver`: `1bf8b1fc85f68c9c1228c956ebf33557bf723ca20eb393b6d4782f0dd7ca8b1c`
- `~/.local/lib/libKRdp.so.6.5.5`: `e261beb4cba600f7562510dad2a10e9066e13728647168610ec521d4b6d28634`
- `~/.local/lib/libkrdp_clipfix.so`: `24ee52ef29826bba237a2a850e11540cfe44e4e11fd32ce93ea304525ce97810`
- `~/.local/src/libkrdp_clipfix.cpp`: `cf2f89c41c8f45ff6c0f22091cc2885e431ed8f293243b65b76216a58a658a2c`
- `~/.config/systemd/user/app-org.kde.krdpserver.service.d/40-clipfix-preload.conf` enabled

## Safe workflow

1. Build candidate native KRDP:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$HOME/.local -DCMAKE_PREFIX_PATH="$HOME/.local;/usr"
cmake --build build -j$(nproc)
```

2. Apply update with automatic snapshot and auto-rollback on restart failure:

```bash
./scripts/krdp/safe-update.sh
```

Optional: to test pure native mode (without preload), run:

```bash
KEEP_PRELOAD=0 ./scripts/krdp/safe-update.sh
```

3. Test from Windows RDP client and Linux local session:

- UI responsiveness (no freeze)
- Clipboard Linux -> Windows
- Clipboard Windows -> Linux
- File clipboard Linux -> Windows
- File clipboard Windows -> Linux

4. If any runtime regression appears, restore snapshot immediately:

```bash
./scripts/krdp/restore-snapshot.sh ~/.local/share/krdp-snapshots/<timestamp>
```

## Notes

- `plasma-clipboard-fix.patch` contains source-level clipboard bridge for Plasma session.
- `31-cliprdr-debug.conf` should stay disabled during normal operation to avoid log noise.
