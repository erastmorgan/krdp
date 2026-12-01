# Installing the custom krdp

This repository is KDE krdp 6.5.5 with local fixes for running it in
`--portal` mode over RDP (smooth mouse wheel, reliable video start, key event
de-duplication, text clipboard), plus the files needed to run it as a
self-healing user service. Everything installs into your home directory
(`~/.local`, `~/.config`); the distro `krdp` package stays installed and
untouched.

Tested on Manjaro/Arch, KDE Plasma 6.5 on Wayland, connecting from the
Microsoft Windows App (macOS) and mstsc (Windows).

## What gets installed

| Path | Purpose |
|---|---|
| `~/.local/bin/krdpserver`, `~/.local/lib/libKRdp.so.6*` | Patched krdp server and library |
| `~/.local/lib/libkrdp_clipfix.so` | LD_PRELOAD text clipboard bridge (`deploy/clipfix`) |
| `~/.config/systemd/user/app-org.kde.krdpserver.service.d/*.conf` | Drop-ins for the distro unit: run the local binary in portal mode, preload clipfix, pin `~/.local/lib`, port guard, auto-restart |
| `~/.config/systemd/user/krdp-port-guard.service` | Kills a stale server holding port 3389 before every start |
| `~/.config/systemd/user/krdp-guard.{service,timer}` + `~/.local/bin/krdp-guard.sh` | Health check every 20 s; restarts a hung or leaking server |
| `~/.config/autostart/krdp-postlogin-restart.desktop` + `~/.local/bin/krdp-postlogin-restart.sh` | Restarts portal, PipeWire and krdp 25 s after login, unless an RDP session is already active |

## 1. Prerequisites

```bash
sudo pacman -S --needed krdp base-devel cmake extra-cmake-modules \
    plasma-wayland-protocols qt6-wayland psmisc
```

The distro `krdp` package pulls in the runtime libraries the build needs
(FreeRDP, Qt 6, KF6, KPipeWire, PAM, xkbcommon). It is also required because it provides the
`app-org.kde.krdpserver.service` unit that the drop-ins below extend, and the
System Settings page used to set the RDP username and password.

## 2. Build and install krdp

```bash
git clone https://github.com/erastmorgan/krdp.git
cd krdp
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$HOME/.local" \
      -DCMAKE_PREFIX_PATH="$HOME/.local;/usr"
cmake --build build -j"$(nproc)"
cmake --install build
```

Keep the repository checkout; the clipfix build below uses its headers.

## 3. Build the clipboard bridge

```bash
g++ -std=c++20 -O2 -fPIC -shared \
    -o "$HOME/.local/lib/libkrdp_clipfix.so" deploy/clipfix/libkrdp_clipfix.cpp \
    -Isrc -Ibuild/src \
    $(pkg-config --cflags --libs Qt6Widgets freerdp3 freerdp-server3 winpr3) \
    -I/usr/include/KF6/KGuiAddons -lKF6GuiAddons -ldl
```

## 4. Install the service files

The files in `deploy/` contain absolute paths for the user `erast`. Install
them with your own home directory substituted:

```bash
H="$HOME"
D="$HOME/.config/systemd/user"
mkdir -p "$D/app-org.kde.krdpserver.service.d" "$HOME/.local/bin" "$HOME/.config/autostart"

for f in deploy/systemd/app-org.kde.krdpserver.service.d/*.conf; do
    sed "s#/home/erast#$H#g" "$f" > "$D/app-org.kde.krdpserver.service.d/$(basename "$f")"
done
for f in deploy/systemd/krdp-*; do
    sed "s#/home/erast#$H#g" "$f" > "$D/$(basename "$f")"
done
for f in deploy/bin/*.sh; do
    sed "s#/home/erast#$H#g" "$f" > "$HOME/.local/bin/$(basename "$f")"
    chmod +x "$HOME/.local/bin/$(basename "$f")"
done
sed "s#/home/erast#$H#g" deploy/autostart/krdp-postlogin-restart.desktop \
    > "$HOME/.config/autostart/krdp-postlogin-restart.desktop"
```

`krdp-guard.sh` defaults to the D-Bus session of UID 1000. If your UID is
different, its `XDG_RUNTIME_DIR` and `DBUS_SESSION_BUS_ADDRESS` lines need
the right `/run/user/<uid>` path.

## 5. Enable and start

```bash
systemctl --user daemon-reload
systemctl --user enable --now app-org.kde.krdpserver.service
systemctl --user enable --now krdp-guard.timer
```

Then:

1. In **System Settings → Remote Desktop**, add a user with a password. Do
   not enable or disable the server from there afterwards if you change the
   drop-ins; it only starts and stops this same unit.
2. Pre-authorize krdp in the portal, so the **"Remote control requested"**
   dialog never appears and every RDP session gets screen and input access
   right away:

   ```bash
   PS=org.freedesktop.impl.portal.PermissionStore
   for id in org.kde.krdp-server org.kde.krdpserver; do
       busctl --user call $PS /org/freedesktop/impl/portal/PermissionStore $PS \
           SetPermission sbssas kde-authorized true remote-desktop "$id" 1 yes
   done
   ```

   Both IDs are needed. krdp normally reaches the portal as
   `org.kde.krdp-server`, but if its app-ID registration races at login it
   is identified by its systemd unit as `org.kde.krdpserver`. The KDE portal
   skips the dialog only for an exact app-ID match; the saved restore token
   alone is not enough, because the portal drops it whenever the requested
   devices, screen sharing or clipboard settings differ.

   Check:

   ```bash
   busctl --user call $PS /org/freedesktop/impl/portal/PermissionStore $PS \
       Lookup ss kde-authorized remote-desktop
   ```

   To revoke, use `DeletePermission sss kde-authorized remote-desktop <id>`.

Do not add `--plasma` to `ExecStart`: in that mode Plasma 6.5 never grants
fake input permission and new sessions can get a black screen.
`20-local-krdp.conf` explains this in detail.

## 6. Check that the patched library is in use

```bash
pid=$(systemctl --user show app-org.kde.krdpserver.service -p MainPID --value)
grep -o '/[^ ]*libKRdp[^ ]*' /proc/$pid/maps | sort -u
```

It must print `~/.local/lib/libKRdp.so.6...`. If it shows
`/usr/lib/libKRdp.so.6...`, the server is running the unpatched distro
library: the mouse wheel scrolls very slowly and the other fixes are missing.
`45-local-libkrdp.conf` sets `LD_LIBRARY_PATH` to prevent exactly this;
check that it is installed and run `systemctl --user daemon-reload`.

## Updating and rollback

`scripts/krdp/safe-update.sh` snapshots the working binaries and config into
`~/.local/share/krdp-snapshots/<timestamp>`, applies the new build and
restarts the service, rolling back automatically if the restart fails. Roll
back by hand with:

```bash
./scripts/krdp/restore-snapshot.sh ~/.local/share/krdp-snapshots/<timestamp>
```

Restarting the service drops the current RDP connection for a few seconds;
run it from a local session or be ready to reconnect.

## Uninstall

```bash
systemctl --user disable --now krdp-guard.timer
rm -r ~/.config/systemd/user/app-org.kde.krdpserver.service.d
rm ~/.config/systemd/user/krdp-{guard.service,guard.timer,port-guard.service}
rm ~/.config/autostart/krdp-postlogin-restart.desktop
rm ~/.local/bin/{krdpserver,krdp-guard.sh,krdp-postlogin-restart.sh}
rm ~/.local/lib/libKRdp.so* ~/.local/lib/libkrdp_clipfix.so
systemctl --user daemon-reload
systemctl --user restart app-org.kde.krdpserver.service   # back to the distro krdp
```

## Tests

Run before every change is deployed:

```bash
tests/run-tests.sh            # static + unit: repository checks, build, unit tests
tests/run-tests.sh live       # installed and running system on this machine
tests/run-tests.sh all        # everything
```

- **static** checks that the fixes are still in place (continuous wheel
  axis, key de-duplication, persistent portal permissions, SPS/PPS seeding,
  IDR wait, GFX caps ranking), that the systemd drop-ins keep `--plasma` out
  and pin `~/.local/lib`, that scripts parse and the docs/licensing are
  complete.
- **unit** builds krdp with `BUILD_TESTING=ON` into `build-tests/` (it never
  installs anything) and runs the QtTest suites in `autotests/`:
  wheel conversion, key de-duplication, H.264 NAL parsing, SPS/PPS
  injection and GFX caps selection. It also test-builds the clipfix library
  with the command from step 3.
- **live** is read-only and checks the running server: the patched
  `libKRdp` and clipfix are loaded, port 3389 is served, the guard timer
  runs, the portal pre-authorization exists for both app IDs, and the
  installed files are identical to `deploy/`.

The exit code is the number of failed checks.
