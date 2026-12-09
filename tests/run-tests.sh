#!/usr/bin/env bash
# Regression checks for the custom krdp setup.
#
#   tests/run-tests.sh [static|unit|live|all]...   (default: static unit)
#
#   static  Repository invariants: source fixes still in place, deploy files
#           consistent, scripts parse, docs and licensing complete. No build,
#           touches nothing outside the repository.
#   unit    Builds krdp with BUILD_TESTING into build-tests/ (never installs),
#           runs the QtTest unit tests, test-builds the clipfix library.
#   live    Checks the installed and running system on this machine: patched
#           library loaded, service and guards active, portal pre-authorized,
#           installed files identical to deploy/. Read-only.
#
# Exit code is the number of failed checks (0 = all good).

set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT"

PASS=0
FAIL=0
SKIP=0
if [ -t 1 ]; then G=$'\e[32m'; R=$'\e[31m'; Y=$'\e[33m'; B=$'\e[1m'; N=$'\e[0m'; else G= R= Y= B= N=; fi

ok()   { PASS=$((PASS + 1)); echo "  ${G}PASS${N} $1"; }
bad()  { FAIL=$((FAIL + 1)); echo "  ${R}FAIL${N} $1"; [ $# -gt 1 ] && echo "       $2"; }
skip() { SKIP=$((SKIP + 1)); echo "  ${Y}SKIP${N} $1${2:+ ($2)}"; }
section() { echo; echo "${B}== $1${N}"; }

# check "description" command... : PASS when the command succeeds.
check() {
    local desc=$1
    shift
    local out
    if out=$("$@" 2>&1); then ok "$desc"; else bad "$desc" "$(echo "$out" | head -3 | tr '\n' ' ')"; fi
}
# has FILE REGEX "description"
has()    { if grep -Eq -- "$2" "$1"; then ok "$3"; else bad "$3" "no match for /$2/ in $1"; fi; }
# hasnt FILE REGEX "description"
hasnt()  { if grep -Eq -- "$2" "$1"; then bad "$3" "$(grep -En -- "$2" "$1" | head -2 | tr '\n' ' ')"; else ok "$3"; fi; }

# Prints the body of a "case QEvent::<name>:" block in a C++ file.
case_block() { awk -v c="case QEvent::$2:" 'index($0, c) {on=1} on && $0 !~ /^ *\/\// {print} on && /^ *break;/ {exit}' "$1"; }

DROPINS=deploy/systemd/app-org.kde.krdpserver.service.d

run_static() {
    section "Source: input fixes"
    local wheel
    wheel=$(case_block src/PortalSession.cpp Wheel)
    if grep -q 'NotifyPointerAxis(' <<<"$wheel" && ! grep -q 'NotifyPointerAxisDiscrete' <<<"$wheel"; then
        ok "portal wheel uses continuous NotifyPointerAxis (Discrete scrolls far too slowly)"
    else
        bad "portal wheel uses continuous NotifyPointerAxis" "Wheel case: $(echo "$wheel" | grep -o 'NotifyPointerAxis[A-Za-z]*' | sort -u | tr '\n' ' ')"
    fi
    if grep -q 'wheelAngleDeltaToAxisMotion' <<<"$wheel"; then ok "wheel goes through the unit-tested wheelAngleDeltaToAxisMotion()"; else bad "wheel goes through wheelAngleDeltaToAxisMotion()"; fi
    hasnt src/PortalSession.cpp 'NotifyPointerAxisDiscrete\(' "no NotifyPointerAxisDiscrete calls left in PortalSession"
    local keys
    keys=$(case_block src/PortalSession.cpp KeyRelease)
    if grep -q 'keyDeduplicator.accept' <<<"$keys"; then ok "key events go through KeyEventDeduplicator"; else bad "key events go through KeyEventDeduplicator"; fi
    has src/InputHandler.cpp 'Detail::clientScanCode\(' "client key events go through the unit-tested clientScanCode() (Caps Lock via F13)"
    hasnt src/InputHandler.cpp 'flags & KBD_SYNC_' "client lock states are ignored (Windows App on macOS reports wrong ones)"
    has src/InputHandler.cpp 'SetKeyboardIndicators\(' "server lock keys are reported to the client (Windows App otherwise guesses Caps Lock)"
    has src/PortalSession.cpp '"persist_mode"\), PermissionsPersistUntilExplicitlyRevoked' "portal session requests persistent permissions"
    hasnt src/PortalSession.cpp 'new PortalRequest\(d->' "no portal request subscribes after the call (Response race = black screen)"
    local n_req n_tok
    n_req=$(grep -c 'new PortalRequest(' src/PortalSession.cpp)
    n_tok=$(grep -c '"handle_token"), token' src/PortalSession.cpp)
    if [ "$n_req" -ge 4 ] && [ "$n_req" = "$n_tok" ]; then ok "every portal request ($n_req) passes the handle_token it pre-subscribes to"; else bad "every portal request passes its handle_token" "requests=$n_req tokens=$n_tok"; fi
    if awk '/void PortalRequest::start/,/^}/' src/PortalRequest.cpp | awk '/subscribe\(portalRequestPath/ {s=NR} /call\(\)/ {c=NR} END {exit !(s && c && s < c)}'; then
        ok "PortalRequest subscribes to the predicted path before calling"
    else
        bad "PortalRequest subscribes to the predicted path before calling"
    fi
    has src/PortalSession.cpp 'restore_token' "portal session passes the saved restore token"
    has src/PortalSession.cpp '"cursor_mode"\), 4u' "screencast requests cursor metadata (cursor shape updates)"

    section "Source: video fixes"
    has src/VideoStream.cpp 'ParameterSetCache g_parameterSetCache\(Detail::defaultParameterSetSeed\(\)\)' "SPS/PPS cache is seeded (black screen fix)"
    has src/VideoStream.cpp 'ensureParameterSets\(' "frames go through ensureParameterSets()"
    has src/VideoStream.cpp 'receivedFirstIdr' "new connections wait for a real IDR frame"
    has src/VideoStream.cpp 'Detail::gfxCapsRank' "GFX caps selection uses the unit-tested ranking"

    section "Source: build wiring"
    has src/CMakeLists.txt 'InputFilters_p.h' "InputFilters_p.h listed in KRdp sources"
    has src/CMakeLists.txt 'VideoStreamHelpers_p.h' "VideoStreamHelpers_p.h listed in KRdp sources"
    has autotests/CMakeLists.txt 'inputfilterstest.cpp' "inputfilterstest registered"
    has autotests/CMakeLists.txt 'videostreamhelperstest.cpp' "videostreamhelperstest registered"
    has autotests/CMakeLists.txt 'portalrequesttest.cpp' "portalrequesttest registered"

    section "Deploy: systemd"
    local execstart
    execstart=$(grep -h '^ExecStart=' "$DROPINS"/*.conf | grep -v '^ExecStart=$')
    if [ "$(wc -l <<<"$execstart")" = 1 ]; then ok "exactly one effective ExecStart"; else bad "exactly one effective ExecStart" "$execstart"; fi
    if grep -q -- '--plasma' <<<"$execstart"; then bad "ExecStart has no --plasma (black screen, no input)" "$execstart"; else ok "ExecStart has no --plasma (black screen, no input)"; fi
    if grep -q '/.local/bin/krdpserver' <<<"$execstart"; then ok "ExecStart runs the local patched krdpserver"; else bad "ExecStart runs the local patched krdpserver" "$execstart"; fi
    has "$DROPINS/45-local-libkrdp.conf" '^Environment=LD_LIBRARY_PATH=.*/\.local/lib$' "LD_LIBRARY_PATH pins the patched libKRdp (slow wheel regression)"
    has "$DROPINS/40-clipfix-preload.conf" '^Environment=LD_PRELOAD=.*/\.local/lib/libkrdp_clipfix\.so$' "clipfix is preloaded"
    has "$DROPINS/50-port-guard.conf" '^Requires=krdp-port-guard\.service' "port guard required before start"
    has "$DROPINS/50-port-guard.conf" '^After=krdp-port-guard\.service' "port guard ordered before start"
    hasnt "$DROPINS/50-port-guard.conf" '^ExecStartPre' "no ExecStartPre (LD_PRELOAD would crash it)"
    has "$DROPINS/override.conf" '^Restart=always' "Restart=always"
    has "$DROPINS/override.conf" '^TimeoutStopSec=' "short stop timeout"
    has "$DROPINS/override.conf" '^StartLimitIntervalSec=0' "no start rate limit"
    has deploy/systemd/krdp-port-guard.service '^Before=app-org\.kde\.krdpserver\.service' "port guard unit runs before krdp"
    has deploy/systemd/krdp-port-guard.service 'fuser -k -n tcp 3389' "port guard frees port 3389"
    has deploy/systemd/krdp-guard.timer '^OnUnitActiveSec=' "health check timer repeats"
    has deploy/systemd/krdp-guard.timer '^WantedBy=timers\.target' "health check timer installable"
    has deploy/systemd/krdp-guard.service 'krdp-guard\.sh' "health check runs krdp-guard.sh"
    if command -v systemd-analyze >/dev/null; then
        local tmp
        tmp=$(mktemp -d)
        for f in deploy/systemd/krdp-*; do sed "s#/home/erast#$HOME#g" "$f" >"$tmp/$(basename "$f")"; done
        check "systemd-analyze verify accepts the guard units" systemd-analyze --user verify --man=no "$tmp"/krdp-*.service "$tmp"/krdp-guard.timer
        rm -r "$tmp"
    else
        skip "systemd-analyze verify" "systemd-analyze not installed"
    fi

    section "Deploy: scripts and autostart"
    local f
    for f in deploy/bin/*.sh scripts/krdp/*.sh tests/*.sh; do check "bash -n $f" bash -n "$f"; done
    for f in deploy/bin/*.sh scripts/krdp/*.sh tests/*.sh; do if [ -x "$f" ]; then ok "$f is executable"; else bad "$f is executable"; fi; done
    if command -v shellcheck >/dev/null; then
        check "shellcheck (errors only)" shellcheck -S error deploy/bin/*.sh scripts/krdp/*.sh tests/*.sh
    else
        skip "shellcheck" "not installed"
    fi
    has deploy/bin/krdp-postlogin-restart.sh 'ESTAB' "post-login restart skips an active RDP session"
    has deploy/autostart/krdp-postlogin-restart.desktop '^Exec=.*krdp-postlogin-restart\.sh$' "autostart entry runs the post-login script"
    if command -v desktop-file-validate >/dev/null; then
        check "autostart .desktop is valid" desktop-file-validate deploy/autostart/krdp-postlogin-restart.desktop
    else
        skip "desktop-file-validate" "not installed"
    fi
    hasnt deploy/clipfix/libkrdp_clipfix.cpp '#include "/' "clipfix has no absolute includes"

    section "Docs and licensing"
    has deploy/README.md 'kde-authorized true remote-desktop' "README pre-authorizes the portal (no consent dialog)"
    has deploy/README.md 'org\.kde\.krdp-server' "README covers app ID org.kde.krdp-server"
    has deploy/README.md 'org\.kde\.krdpserver' "README covers app ID org.kde.krdpserver"
    has deploy/README.md '45-local-libkrdp' "README explains the libKRdp pinning"
    has README.md 'deploy/README\.md' "root README links the install guide"
    check "LICENSES/MIT.txt present" test -s LICENSES/MIT.txt
    for f in deploy scripts docs tests; do has REUSE.toml "\"$f/\*\*\"" "REUSE.toml covers $f/"; done
    local missing=()
    for f in src/InputFilters_p.h src/VideoStreamHelpers_p.h src/PortalRequest_p.h src/PortalRequest.cpp autotests/*.cpp autotests/CMakeLists.txt; do
        grep -q 'SPDX-License-Identifier' "$f" || missing+=("$f")
    done
    if [ ${#missing[@]} = 0 ]; then ok "new source files carry SPDX headers"; else bad "new source files carry SPDX headers" "${missing[*]}"; fi
}

run_unit() {
    section "Unit tests"
    local build="$ROOT/build-tests"
    local log="$build/run-tests.log"
    mkdir -p "$build"
    if cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DCMAKE_PREFIX_PATH="$HOME/.local;/usr" >"$log" 2>&1; then
        ok "cmake configure"
    else
        bad "cmake configure" "see $log"
        return
    fi
    if cmake --build "$build" -j"$(nproc)" >>"$log" 2>&1; then
        ok "krdp builds"
    else
        bad "krdp builds" "$(grep -m3 'error' "$log" | tr '\n' ' ')"
        return
    fi
    local t
    for t in inputfilterstest videostreamhelperstest portalrequesttest; do
        local out
        if out=$(QT_QPA_PLATFORM=offscreen "$build/bin/$t" 2>&1); then
            ok "$t: $(grep -o 'Totals: [^,]*, [^,]*' <<<"$out")"
        else
            bad "$t" "$(grep -E '^FAIL' <<<"$out" | head -3 | tr '\n' ' ')"
        fi
    done

    local so="$build/libkrdp_clipfix-test.so"
    # shellcheck disable=SC2046
    if g++ -std=c++20 -O2 -fPIC -shared -o "$so" deploy/clipfix/libkrdp_clipfix.cpp \
        -Isrc -I"$build/src" \
        $(pkg-config --cflags --libs Qt6Widgets freerdp3 freerdp-server3 winpr3) \
        -I/usr/include/KF6/KGuiAddons -lKF6GuiAddons -ldl >>"$log" 2>&1; then
        ok "clipfix builds with the command from deploy/README.md"
    else
        bad "clipfix builds" "see $log"
    fi
    rm -f "$so"
}

run_live() {
    section "Live system (this machine)"
    local unit=app-org.kde.krdpserver.service
    if ! systemctl --user cat "$unit" >/dev/null 2>&1; then
        skip "live checks" "$unit not installed"
        return
    fi
    check "$unit is active" systemctl --user is-active --quiet "$unit"
    check "krdp-guard.timer is active" systemctl --user is-active --quiet krdp-guard.timer
    check "$unit is enabled" systemctl --user is-enabled --quiet "$unit"

    local env
    env=$(systemctl --user show "$unit" -p Environment --value)
    if grep -q "LD_LIBRARY_PATH=$HOME/.local/lib" <<<"$env"; then ok "unit environment pins ~/.local/lib"; else bad "unit environment pins ~/.local/lib" "$env"; fi
    local exec
    exec=$(systemctl --user show "$unit" -p ExecStart --value)
    if grep -q -- '--plasma' <<<"$exec"; then bad "effective ExecStart has no --plasma" "$exec"; else ok "effective ExecStart has no --plasma"; fi

    local pid
    pid=$(systemctl --user show "$unit" -p MainPID --value)
    if [ -n "$pid" ] && [ "$pid" != 0 ] && [ -r "/proc/$pid/maps" ]; then
        local libs
        libs=$(grep -o '/[^ ]*\(libKRdp\|libkrdp_clipfix\)[^ ]*' "/proc/$pid/maps" | sort -u)
        if grep -q "^$HOME/.local/lib/libKRdp" <<<"$libs" && ! grep -q '^/usr/lib/libKRdp' <<<"$libs"; then
            ok "running server uses the patched ~/.local/lib/libKRdp"
        else
            bad "running server uses the patched ~/.local/lib/libKRdp (else: slow wheel, no fixes)" "$(tr '\n' ' ' <<<"$libs")"
        fi
        if grep -q 'libkrdp_clipfix' <<<"$libs"; then ok "clipfix is loaded"; else bad "clipfix is loaded"; fi
        if [ "$(readlink -f "/proc/$pid/exe")" = "$HOME/.local/bin/krdpserver" ]; then ok "running binary is ~/.local/bin/krdpserver"; else bad "running binary is ~/.local/bin/krdpserver" "$(readlink -f "/proc/$pid/exe")"; fi
    else
        bad "server process found"
    fi
    if ss -ltnp 2>/dev/null | grep ':3389 ' | grep -q krdpserver; then ok "krdpserver listens on 3389"; else bad "krdpserver listens on 3389"; fi

    local ps=org.freedesktop.impl.portal.PermissionStore auth id
    auth=$(busctl --user call $ps /org/freedesktop/impl/portal/PermissionStore $ps Lookup ss kde-authorized remote-desktop 2>&1)
    for id in org.kde.krdp-server org.kde.krdpserver; do
        if grep -q "\"$id\" 1 \"yes\"" <<<"$auth"; then ok "portal pre-authorizes $id (no consent dialog)"; else bad "portal pre-authorizes $id (no consent dialog)" "$auth"; fi
    done

    section "Live: installed files match deploy/"
    local src dst
    while read -r src dst; do
        if [ ! -e "$dst" ]; then
            bad "installed: $dst" "missing"
        elif diff -q <(sed "s#/home/erast#$HOME#g" "$src") "$dst" >/dev/null; then
            ok "installed: ${dst/#$HOME/\~}"
        else
            bad "installed: ${dst/#$HOME/\~} differs from $src" "run: diff <(sed s#/home/erast#\$HOME#g $src) $dst"
        fi
    done < <(
        for f in "$DROPINS"/*.conf; do echo "$f $HOME/.config/systemd/user/app-org.kde.krdpserver.service.d/$(basename "$f")"; done
        for f in deploy/systemd/krdp-*; do echo "$f $HOME/.config/systemd/user/$(basename "$f")"; done
        for f in deploy/bin/*.sh; do echo "$f $HOME/.local/bin/$(basename "$f")"; done
        echo "deploy/autostart/krdp-postlogin-restart.desktop $HOME/.config/autostart/krdp-postlogin-restart.desktop"
    )
}

modes=("$@")
[ ${#modes[@]} = 0 ] && modes=(static unit)
for m in "${modes[@]}"; do
    case $m in
    static) run_static ;;
    unit) run_unit ;;
    live) run_live ;;
    all) run_static; run_unit; run_live ;;
    *) echo "unknown mode: $m (static|unit|live|all)" >&2; exit 64 ;;
    esac
done

echo
echo "${B}Result:${N} ${G}$PASS passed${N}, ${R}$FAIL failed${N}, ${Y}$SKIP skipped${N}"
exit "$FAIL"
