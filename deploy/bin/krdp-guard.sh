#!/usr/bin/env bash
set -euo pipefail

export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/1000}"
export DBUS_SESSION_BUS_ADDRESS="${DBUS_SESSION_BUS_ADDRESS:-unix:path=/run/user/1000/bus}"

SERVICE="app-org.kde.krdpserver.service"
PORT=3389
SINCE_WINDOW='3 minutes ago'
ERROR_THRESHOLD=12
MEM_RSS_LIMIT_KB=900000
MAX_IDLE_UPTIME_SEC=21600
ESTAB_STALE_SEC=30
ESTAB_RECVQ_THRESHOLD=32
LISTEN_BACKLOG_STALE_SEC=30
LISTEN_BACKLOG_THRESHOLD=3
CLOSE_WAIT_STALE_SEC=45
CLOSE_WAIT_THRESHOLD=2
# An established session whose socket looks perfectly healthy (low recv-q, no
# close-wait, no krdp error log lines) but which sends zero new bytes for this
# long is almost certainly a video stream stuck black on the client (e.g. a
# network stall on the client's path) even though nothing above catches it.
# Kept generous so a genuinely static, unattended desktop doesn't get flagged.
BYTES_STALL_STALE_SEC=90
STATE_DIR="${XDG_RUNTIME_DIR}/krdp-guard"
STATE_FILE="${STATE_DIR}/state.env"
mkdir -p "$STATE_DIR"

log() {
  logger -t krdp-guard -- "$*"
  printf '%s\n' "$*"
}

load_state() {
  last_estab_key=""
  last_estab_ts=0
  last_backlog_value=""
  last_backlog_ts=0
  last_close_wait_value=""
  last_close_wait_ts=0
  last_bytes_sent_value=""
  last_bytes_sent_ts=0
  if [[ -f "$STATE_FILE" ]]; then
    # shellcheck disable=SC1090
    source "$STATE_FILE"
  fi
}

save_state() {
  cat > "$STATE_FILE" <<STATE
last_estab_key=$(printf '%q' "$last_estab_key")
last_estab_ts=$last_estab_ts
last_backlog_value=$(printf '%q' "$last_backlog_value")
last_backlog_ts=$last_backlog_ts
last_close_wait_value=$(printf '%q' "$last_close_wait_value")
last_close_wait_ts=$last_close_wait_ts
last_bytes_sent_value=$(printf '%q' "$last_bytes_sent_value")
last_bytes_sent_ts=$last_bytes_sent_ts
STATE
}

is_active() {
  systemctl --user is-active --quiet "$SERVICE"
}

service_main_pid() {
  systemctl --user show "$SERVICE" -p MainPID --value 2>/dev/null | tr -d '[:space:]'
}

listener_pid() {
  ss -ltnp "( sport = :$PORT )" 2>/dev/null | sed -n 's/.*pid=\([0-9]\+\).*/\1/p' | head -n 1
}

has_established_sessions() {
  ss -tn "( sport = :$PORT or dport = :$PORT )" 2>/dev/null | awk 'NR>1 && $1 == "ESTAB" { found=1 } END { exit(found ? 0 : 1) }'
}

recent_error_count() {
  journalctl --user -u "$SERVICE" --since "$SINCE_WINDOW" --no-pager 2>/dev/null | grep -Ec 'Filter queue is full|Failed to submit frame for filtering|ERRCONNECT_CONNECT_TRANSPORT_FAILED|disconnect provider ultimatum|Unable to check file descriptor|Closing Plasma Remote Session' || true
}

pid_rss_kb() {
  local pid="$1"
  ps -o rss= -p "$pid" 2>/dev/null | awk '{print $1+0}'
}

pid_uptime_sec() {
  local pid="$1"
  ps -o etimes= -p "$pid" 2>/dev/null | awk '{print $1+0}'
}

listen_recvq() {
  ss -ltn "( sport = :$PORT )" 2>/dev/null | awk 'NR>1 {print $2+0; exit}'
}

close_wait_count() {
  ss -tn "( sport = :$PORT )" 2>/dev/null | awk 'NR>1 && $1 == "CLOSE-WAIT" {c++} END {print c+0}'
}

estab_bytes_sent() {
  ss -ti "( sport = :$PORT )" 2>/dev/null | grep -o 'bytes_sent:[0-9]\+' | head -n1 | cut -d: -f2 || true
}

stale_estab_key() {
  ss -tn "( sport = :$PORT )" 2>/dev/null | awk -v thr="$ESTAB_RECVQ_THRESHOLD" '
    NR>1 && $1 == "ESTAB" && ($2+0) >= thr {
      local_addr=$4
      peer=$5
      sub(/:[0-9]+$/, "", peer)
      print local_addr "|peer=" peer "|recvq=" $2
    }
  ' | sort | paste -sd ';' -
}

restart_service() {
  local reason="$1"
  log "Restarting $SERVICE: $reason"
  systemctl --user restart "$SERVICE"
  sleep 4
  local mpid lpid
  mpid="$(service_main_pid || true)"
  lpid="$(listener_pid || true)"
  if is_active && [[ -n "$mpid" ]] && [[ "$mpid" != "0" ]] && [[ "$mpid" == "$lpid" ]]; then
    last_estab_key=""
    last_estab_ts=0
    last_backlog_value=""
    last_backlog_ts=0
    last_close_wait_value=""
    last_close_wait_ts=0
    last_bytes_sent_value=""
    last_bytes_sent_ts=0
    save_state
    log "$SERVICE restarted successfully (pid=$mpid)"
  else
    log "$SERVICE restart did not recover cleanly (main_pid=${mpid:-none}, listener_pid=${lpid:-none})"
    exit 1
  fi
}

load_state
now=$(date +%s)

if ! is_active; then
  restart_service 'service is not active'
  exit 0
fi

main_pid="$(service_main_pid || true)"
listen_pid="$(listener_pid || true)"

if [[ -z "$main_pid" || "$main_pid" == "0" ]]; then
  restart_service 'service has no main pid'
  exit 0
fi

if [[ -z "$listen_pid" ]]; then
  restart_service 'port 3389 is not listening'
  exit 0
fi

if [[ "$listen_pid" != "$main_pid" ]]; then
  restart_service "listener pid $listen_pid does not match service main pid $main_pid"
  exit 0
fi

errors="$(recent_error_count)"
rss_kb="$(pid_rss_kb "$main_pid")"
uptime_sec="$(pid_uptime_sec "$main_pid")"
listen_q="$(listen_recvq)"
close_waits="$(close_wait_count)"
estab_key="$(stale_estab_key)"
bytes_sent="$(estab_bytes_sent)"
has_established=1
if has_established_sessions; then
  has_established=0
fi

if [[ -n "$estab_key" ]]; then
  if [[ "$estab_key" == "$last_estab_key" ]]; then
    if (( now - last_estab_ts >= ESTAB_STALE_SEC )); then
      restart_service "stale established RDP socket(s): $estab_key"
      exit 0
    fi
  else
    last_estab_key="$estab_key"
    last_estab_ts=$now
  fi
else
  last_estab_key=""
  last_estab_ts=0
fi

if [[ "$listen_q" =~ ^[0-9]+$ ]] && (( listen_q >= LISTEN_BACKLOG_THRESHOLD )); then
  if [[ "$listen_q" == "$last_backlog_value" ]]; then
    if (( now - last_backlog_ts >= LISTEN_BACKLOG_STALE_SEC )); then
      restart_service "listen backlog stuck at recv-q=$listen_q"
      exit 0
    fi
  else
    last_backlog_value="$listen_q"
    last_backlog_ts=$now
  fi
else
  last_backlog_value=""
  last_backlog_ts=0
fi

if [[ "$close_waits" =~ ^[0-9]+$ ]] && (( close_waits >= CLOSE_WAIT_THRESHOLD )); then
  if [[ "$close_waits" == "$last_close_wait_value" ]]; then
    if (( now - last_close_wait_ts >= CLOSE_WAIT_STALE_SEC )); then
      restart_service "close-wait sockets stuck at count=$close_waits"
      exit 0
    fi
  else
    last_close_wait_value="$close_waits"
    last_close_wait_ts=$now
  fi
else
  last_close_wait_value=""
  last_close_wait_ts=0
fi

if (( has_established == 0 )) && [[ "$bytes_sent" =~ ^[0-9]+$ ]]; then
  if [[ "$bytes_sent" == "$last_bytes_sent_value" ]]; then
    if (( now - last_bytes_sent_ts >= BYTES_STALL_STALE_SEC )); then
      restart_service "established RDP session sent 0 new bytes for ${BYTES_STALL_STALE_SEC}s+ (stalled video stream, bytes_sent=$bytes_sent)"
      exit 0
    fi
  else
    last_bytes_sent_value="$bytes_sent"
    last_bytes_sent_ts=$now
  fi
else
  last_bytes_sent_value=""
  last_bytes_sent_ts=0
fi

if [[ "$errors" =~ ^[0-9]+$ ]] && (( errors >= ERROR_THRESHOLD )); then
  if [[ -n "$estab_key" ]]; then
    restart_service "detected $errors recent krdp errors with stale established socket(s): $estab_key"
  elif (( has_established == 0 )); then
    log "Detected $errors recent errors, but keeping service running because an established session exists"
  else
    restart_service "detected $errors recent krdp errors and no established sessions"
  fi
  exit 0
fi

if [[ "$rss_kb" =~ ^[0-9]+$ ]] && (( rss_kb >= MEM_RSS_LIMIT_KB )); then
  if (( has_established == 0 )); then
    log "RSS ${rss_kb}KB is above limit, but keeping service running because an established session exists"
  else
    restart_service "rss ${rss_kb}KB exceeded limit ${MEM_RSS_LIMIT_KB}KB"
  fi
  exit 0
fi

if [[ "$uptime_sec" =~ ^[0-9]+$ ]] && (( uptime_sec >= MAX_IDLE_UPTIME_SEC )); then
  if (( has_established == 0 )); then
    log "Uptime ${uptime_sec}s is above idle recycle limit, but keeping service running because an established session exists"
  else
    restart_service "idle uptime ${uptime_sec}s exceeded limit ${MAX_IDLE_UPTIME_SEC}s"
  fi
  exit 0
fi

save_state
log "Healthy: main_pid=$main_pid listener_pid=$listen_pid recent_errors=$errors rss_kb=$rss_kb uptime_sec=$uptime_sec established=$(( has_established == 0 ? 1 : 0 )) listen_recvq=$listen_q close_waits=$close_waits estab_key=${estab_key:-none} bytes_sent=${bytes_sent:-none}"
