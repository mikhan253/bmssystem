#!/bin/sh
# Erzeugt die CBOR-Fixtures für die Frontend-Tests (tests/web).
# Die Dateien werden von echten bmsd/bmswebd-Instanzen im Simulationsmodus
# aufgezeichnet, damit die Tests exakt das API-Format prüfen.
# Aufruf: sh tests/web/gen_fixtures.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BIN="$ROOT/build/host/bin"
CONF="${BMS_CONFIG_DIR:-$ROOT/build/config}"
OUT="$ROOT/tests/web/fixtures"
PORT=18092
TMP=$(mktemp -d)
PID_BMSD=
PID_WEB=
SHM=

cleanup() {
  [ -n "${PID_WEB:-}" ] && kill "$PID_WEB" 2>/dev/null || true
  [ -n "${PID_BMSD:-}" ] && kill "$PID_BMSD" 2>/dev/null || true
  wait 2>/dev/null || true
  rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

fail() {
  echo "FEHLER: $*" >&2
  exit 1
}

[ -x "$BIN/bmsd" ] || fail "bmsd nicht gebaut (make)"
[ -x "$BIN/bmswebd" ] || fail "bmswebd nicht gebaut (make)"
[ -x "$BIN/bmscli" ] || fail "bmscli nicht gebaut (make)"
[ -f "$CONF/global.bin" ] || fail "Konfiguration fehlt: $CONF (make config)"

mkdir -p "$OUT" "$TMP/state"

start_bmsd() {
  tag=$1
  shift
  SHM="/bms_fix_${tag}_$$"
  "$BIN/bmsd" --simulate -c "$CONF" --state-dir "$TMP/state/$tag" \
    --shm "$SHM" --no-syslog --priority 0 -v "$@" >>"$TMP/bmsd-$tag.log" 2>&1 &
  PID_BMSD=$!
  i=0
  while [ "$i" -lt 100 ]; do
    if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "AFE RUN"; then
      return 0
    fi
    i=$((i + 1))
    sleep 0.1
  done
  cat "$TMP/bmsd-$tag.log"
  fail "bmsd ($tag) wurde nicht bereit"
}

stop_bmsd() {
  if [ -n "${PID_BMSD:-}" ]; then
    kill -TERM "$PID_BMSD" 2>/dev/null || true
    wait "$PID_BMSD" 2>/dev/null || true
    PID_BMSD=
  fi
}

wait_for() {
  description=$1
  pattern=$2
  i=0
  while [ "$i" -lt 100 ]; do
    if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "$pattern"; then
      return 0
    fi
    i=$((i + 1))
    sleep 0.1
  done
  fail "Timeout: $description"
}

capture() {
  name=$1
  "$BIN/bmswebd" -p "$PORT" -s "$SHM" -r "$ROOT/bmswebd/web" --no-syslog \
    >"$TMP/web-$name.log" 2>&1 &
  PID_WEB=$!
  sleep 1
  curl --noproxy '*' -fsS --max-time 5 -o "$OUT/$name.cbor" \
    "http://127.0.0.1:$PORT/api/v1/data" || {
    cat "$TMP/web-$name.log"
    fail "CBOR-Aufzeichnung fehlgeschlagen: $name"
  }
  kill "$PID_WEB" 2>/dev/null || true
  wait "$PID_WEB" 2>/dev/null || true
  PID_WEB=
  size=$(wc -c <"$OUT/$name.cbor")
  [ "$size" -gt 1000 ] || fail "$name.cbor ist zu klein ($size Byte)"
  echo "  $name.cbor ($size Byte)"
}

echo "Zeichne Fixtures auf:"

# 1) Normale Messwerte: geladen/entladen aktiv, Lastprofil.
start_bmsd normal --sim-load 35
"$BIN/bmscli" -s "$SHM" --no-color charge on --all >/dev/null
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null
wait_for "MOSFETs" "MOSFET     Laden EIN   Entladen EIN"
sleep 1.5
capture normal
stop_bmsd

# 2) Fehlerfall: eine Zelle überspannungsgefährdet -> Fehler + Sperre.
#    cell_uv scheidet aus: der Simulator senkt die Zelle so stark ab, dass
#    der String bereits in der Kabelbruchdiagnose in FAULT geht und keine
#    gültigen Messwerte mehr liefert.
start_bmsd fault --sim-fault cell_ov --sim-load 10
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null
wait_for "Fehler" "Packs mit Fehler: [1-9]"
sleep 1.0
capture fault
stop_bmsd

# 3) Ungültige Busspannung.
start_bmsd bus --sim-fault bus
capture bus_invalid
stop_bmsd

echo "Fixtures geschrieben nach $OUT"
