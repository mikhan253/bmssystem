#!/bin/sh
# Startet bmsd (Simulation), bmswebd und bmsmonitord auf dem Entwicklungsrechner.
# Beenden mit Ctrl+C.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BIN="$ROOT/build/host/bin"
CONF="${BMS_CONFIG_DIR:-$ROOT/build/config}"
STATE="${BMS_SIM_STATE:-$ROOT/build/sim/state}"
LOGDIR="${BMS_SIM_LOGDIR:-$ROOT/build/sim}"
SHM="${BMS_SIM_SHM:-/bmsd_sim}"
PORT="${BMS_SIM_PORT:-8080}"
SOCK="${BMS_SIM_SOCKET:-/tmp/bmsmonitord.sock}"
LOAD="${BMS_SIM_LOAD:-35}"
PID_BMSD=
PID_WEB=
PID_MON=

cleanup() {
  [ -n "${PID_MON:-}" ] && kill "$PID_MON" 2>/dev/null || true
  [ -n "${PID_WEB:-}" ] && kill "$PID_WEB" 2>/dev/null || true
  [ -n "${PID_BMSD:-}" ] && kill "$PID_BMSD" 2>/dev/null || true
  wait 2>/dev/null || true
}
trap cleanup EXIT INT TERM

if [ ! -x "$BIN/bmsd" ]; then
  echo "Baue zuerst mit 'make' ..."
  (cd "$ROOT" && make)
fi

mkdir -p "$STATE" "$LOGDIR"

echo "Starte bmsd (Simulation, Profil an, Mittellast ${LOAD} A) ..."
"$BIN/bmsd" --simulate --sim-profile --sim-load "$LOAD" \
  -c "$CONF" --state-dir "$STATE" --shm "$SHM" --no-syslog -v \
  >"$LOGDIR/bmsd.log" 2>&1 &
PID_BMSD=$!

echo "Starte bmsmonitord ..."
"$BIN/bmsmonitord" -s "$SHM" -S "$SOCK" --stdout --no-syslog \
  >"$LOGDIR/monitor.log" 2>&1 &
PID_MON=$!

echo "Starte bmswebd ..."
"$BIN/bmswebd" -p "$PORT" -s "$SHM" -r "$ROOT/bmswebd/web" --no-syslog \
  >"$LOGDIR/bmswebd.log" 2>&1 &
PID_WEB=$!

echo
echo "  Webinterface:  http://127.0.0.1:$PORT/"
echo "  CBOR-API:      http://127.0.0.1:$PORT/api/v1/data"
echo "  Monitor-Socket: $SOCK"
 echo "  Terminal:      $BIN/bmscli -s $SHM status --watch"
echo "  Logs:          $LOGDIR/{bmsd,monitor,bmswebd}.log"
echo
echo "Ctrl+C beendet alle Prozesse."

while :; do
  sleep 1
  if ! kill -0 "$PID_BMSD" 2>/dev/null; then
    echo "bmsd wurde beendet. Letzte Logzeilen:"
    tail -20 "$LOGDIR/bmsd.log" 2>/dev/null || true
    break
  fi
done
