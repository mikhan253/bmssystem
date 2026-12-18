#!/bin/sh
# Integrationstest: kompletter Stack mit simulierten Werten.
# Wird von `make test` auf dem Entwicklungsrechner ausgeführt.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BIN="$ROOT/build/host/bin"
CONF="${BMS_CONFIG_DIR:-$ROOT/build/config}"
SHM="/bms_it_$$"
PORT=18081
TMP=$(mktemp -d)
STATE="$TMP/state"
SOCK="$TMP/monitor.sock"
PID_BMSD=
PID_WEB=
PID_MON=

cleanup() {
  [ -n "${PID_MON:-}" ] && kill "$PID_MON" 2>/dev/null || true
  [ -n "${PID_WEB:-}" ] && kill "$PID_WEB" 2>/dev/null || true
  [ -n "${PID_BMSD:-}" ] && kill "$PID_BMSD" 2>/dev/null || true
  wait 2>/dev/null || true
  rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

fail() {
  echo "INTEGRATIONSTEST FEHLGESCHLAGEN: $*" >&2
  exit 1
}

# Anzahl der Treffer eines Musters in einem Text.
count_matches() {
  printf '%s\n' "$1" | grep -o "$2" | wc -l | tr -d ' '
}

# Zustand nach einer Notabschaltung: alle Strings ungueltig, SYSTEM_ERROR
# gelatcht, keine MOS mehr freigegeben, Meldung im Log.
check_emergency() {
  label=$1
  log=$2
  snap=$3
  packs=$(printf '%s\n' "$snap" | grep -o '"pack_count":[0-9]*' | head -1 |
          cut -d: -f2)
  [ -n "$packs" ] || fail "$label: kein Snapshot"
  invalid=$(count_matches "$snap" '"valid":false')
  [ "$invalid" = "$packs" ] ||
    fail "$label: nur $invalid von $packs Strings ungueltig"
  latched=$(count_matches "$snap" '"fault_list":\[[^]]*SYSTEM_ERROR')
  [ "$latched" = "$packs" ] ||
    fail "$label: nur $latched von $packs Strings mit SYSTEM_ERROR"
  enabled=$(count_matches "$snap" '"mos":[1-9]')
  [ "$enabled" = "0" ] || fail "$label: $enabled Strings mit aktiven MOSFETs"
  grep -q "Notabschaltung: " "$log" ||
    fail "$label: keine Notabschaltung im Log"
}

[ -x "$BIN/bmsd" ] || fail "bmsd nicht gebaut"
[ -x "$BIN/bmscli" ] || fail "bmscli nicht gebaut"
[ -x "$BIN/bmswebd" ] || fail "bmswebd nicht gebaut"
[ -x "$BIN/bmsmonitord" ] || fail "bmsmonitord nicht gebaut"
[ -x "$BIN/bmsconfigbuilder" ] || fail "bmsconfigbuilder nicht gebaut"
[ -f "$CONF/global.bin" ] || fail "Konfiguration fehlt: $CONF/global.bin"

mkdir -p "$STATE"

"$BIN/bmsd" --simulate --sim-load 20 -c "$CONF" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd.log" 2>&1 &
PID_BMSD=$!

ready=0
i=0
while [ "$i" -lt 60 ]; do
  if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "AFE       "; then
    ready=1
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
[ "$ready" = "1" ] || { cat "$TMP/bmsd.log"; fail "bmsd wurde nicht bereit"; }

"$BIN/bmscli" -s "$SHM" --no-color charge on --all >/dev/null || fail "charge on"
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null || fail "discharge on"
sleep 2

STATUS=$("$BIN/bmscli" -s "$SHM" --no-color status)
echo "$STATUS" | grep -q "MOSFET     Laden EIN   Entladen EIN" \
  || fail "MOSFETs nicht eingeschaltet"
echo "$STATUS" | grep -q "Packs mit Fehler: 0" \
  || fail "unerwartete Fehler"
echo "$STATUS" | grep -q "%L" || fail "CLI-Tabelle ohne Auslastungsspalten"
echo "$STATUS" | grep -q "Grenzen.*%)" \
  || fail "CLI-Grenzen ohne prozentuale Auslastung"
"$BIN/bmscli" -s "$SHM" --no-color --json status | grep -q '"charge_util"' \
  || fail "JSON ohne charge_util/discharge_util"

"$BIN/bmswebd" -p "$PORT" -s "$SHM" -r "$ROOT/bmswebd/web" --no-syslog \
  >"$TMP/webd.log" 2>&1 &
PID_WEB=$!
sleep 1

CODE=$(curl --noproxy '*' -s -o "$TMP/data.cbor" -w "%{http_code}" "http://127.0.0.1:$PORT/api/v1/data")
[ "$CODE" = "200" ] || fail "CBOR-API HTTP $CODE"
[ "$(wc -c < "$TMP/data.cbor")" -gt 1000 ] || fail "CBOR-Antwort zu klein"

# CBOR-Cache: ETag und passender Content-Type müssen gesetzt sein.
ETAG=$(curl --noproxy '*' -s -D - -o /dev/null \
  "http://127.0.0.1:$PORT/api/v1/data" |
  tr -d '\r' | sed -n 's/^[Ee][Tt][Aa][Gg]: //p' | head -1)
[ -n "$ETAG" ] || fail "CBOR-API ohne ETag"
TYPE=$(curl --noproxy '*' -s -o /dev/null -w "%{content_type}" \
  "http://127.0.0.1:$PORT/api/v1/data")
case "$TYPE" in
  *application/cbor*) ;;
  *) fail "CBOR-API Content-Type: $TYPE" ;;
esac

# Statische Dateien des Dashboards müssen ausgeliefert werden.
for asset in / /index.html /style.css /app.js /cbor.js; do
  CODE=$(curl --noproxy '*' -s -o /dev/null -w "%{http_code}" \
    "http://127.0.0.1:$PORT$asset")
  [ "$CODE" = "200" ] || fail "Asset $asset: HTTP $CODE"
done
TYPE=$(curl --noproxy '*' -s -o /dev/null -w "%{content_type}" \
  "http://127.0.0.1:$PORT/app.js")
case "$TYPE" in
  *javascript*) ;;
  *) fail "app.js Content-Type: $TYPE" ;;
esac
TYPE=$(curl --noproxy '*' -s -o /dev/null -w "%{content_type}" \
  "http://127.0.0.1:$PORT/style.css")
case "$TYPE" in
  *text/css*) ;;
  *) fail "style.css Content-Type: $TYPE" ;;
esac
CODE=$(curl --noproxy '*' -s -o /dev/null -w "%{http_code}" \
  "http://127.0.0.1:$PORT/healthz")
[ "$CODE" = "200" ] || fail "healthz HTTP $CODE"

RESP=$(curl --noproxy '*' -s -X POST -H 'Content-Type: application/json' \
  -d '{"action":"charge","enable":false,"pack":"all"}' \
  "http://127.0.0.1:$PORT/api/v1/command")
echo "$RESP" | grep -q '"ok":true' || fail "Web-Kommando: $RESP"

"$BIN/bmsmonitord" -s "$SHM" -S "$SOCK" --once --stdout --no-syslog \
  >"$TMP/mon.log" 2>&1 || fail "bmsmonitord --once"
grep -q "cycle=" "$TMP/mon.log" || fail "bmsmonitord lieferte keine Daten"

"$BIN/bmscli" -s "$SHM" --no-color clear --all >/dev/null || fail "clear"
"$BIN/bmscli" -s "$SHM" --no-color charge off --all >/dev/null || fail "charge off"
"$BIN/bmscli" -s "$SHM" --no-color discharge off --all >/dev/null || fail "discharge off"

kill -TERM "$PID_BMSD"
wait "$PID_BMSD" || true
PID_BMSD=
[ -f "$STATE/pack0_state.bin" ] || fail "persistenter Zustand fehlt"

# Neustart: Zustand muss geladen werden.
"$BIN/bmsd" --simulate --sim-load 10 -c "$CONF" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd2.log" 2>&1 &
PID_BMSD=$!
ready=0
i=0
while [ "$i" -lt 40 ]; do
  if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "SOC"; then
    ready=1
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
[ "$ready" = "1" ] || fail "Neustart fehlgeschlagen"
grep -q "Zustand geladen" "$TMP/bmsd2.log" || fail "Zustand nicht geladen"

# Gesamtentladelimit: Eine eigene Konfiguration mit 5 A Limit und 20 A
# simulierter Last muss alle Strings latchen und sicher abschalten.
kill -TERM "$PID_BMSD"
wait "$PID_BMSD" || true
PID_BMSD=
mkdir -p "$TMP/totalconf"
sed 's/\("max_total_discharge_current_a":\)[[:space:]]*[0-9][0-9.]*/\1 5.0/' \
  "$ROOT/config/bms.json" >"$TMP/total.json"
grep -q '"max_total_discharge_current_a": 5.0' "$TMP/total.json" ||
  fail "Gesamtlimit-Testkonfiguration nicht erzeugt"
"$BIN/bmsconfigbuilder" -i "$TMP/total.json" -o "$TMP/totalconf" >/dev/null ||
  fail "Gesamtlimit-Testkonfiguration nicht baubar"
"$BIN/bmsd" --simulate --sim-load 20 -c "$TMP/totalconf" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd_total.log" 2>&1 &
PID_BMSD=$!

ready=0
i=0
while [ "$i" -lt 60 ]; do
  if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "AFE       "; then
    ready=1
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
[ "$ready" = "1" ] ||
  { cat "$TMP/bmsd_total.log"; fail "bmsd wurde nicht bereit (Gesamtlimit)"; }

"$BIN/bmscli" -s "$SHM" --no-color charge on --all >/dev/null ||
  fail "charge on (Gesamtlimit)"
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null ||
  fail "discharge on (Gesamtlimit)"

i=0
while [ "$i" -lt 100 ] &&
      ! grep -q "Gesamtentladestrom" "$TMP/bmsd_total.log"; do
  i=$((i + 1))
  sleep 0.1
done
grep -q "Gesamtentladestrom" "$TMP/bmsd_total.log" || {
  cat "$TMP/bmsd_total.log"
  fail "Gesamtentladelimit hat nicht ausgeloest"
}

sleep 0.5
TOTAL=$("$BIN/bmscli" -s "$SHM" --no-color --json status)
PACKS=$(printf '%s\n' "$TOTAL" | grep -o '"pack_count":[0-9]*' | head -1 |
        cut -d: -f2)
[ -n "$PACKS" ] || fail "Gesamtlimit: kein Snapshot"
TRIPPED=$(count_matches "$TOTAL" 'TOTAL_OC_DISCHARGE')
[ "$TRIPPED" = "$PACKS" ] ||
  fail "Gesamtlimit: nur $TRIPPED von $PACKS Strings mit TOTAL_OC_DISCHARGE"
SWOC=$(count_matches "$TOTAL" 'SW_OC_')
[ "$SWOC" = "0" ] ||
  fail "Gesamtlimit: $SWOC SW-OC-Fehler durch abklingenden Strom"
ENABLED=$(count_matches "$TOTAL" '"mos":[1-9]')
[ "$ENABLED" = "0" ] ||
  fail "Gesamtlimit: $ENABLED Strings mit aktiven MOSFETs"
printf '%s\n' "$TOTAL" | grep -q '"total_discharge_limit":5' ||
  fail "Gesamtlimit nicht im JSON"
printf '%s\n' "$TOTAL" | grep -q '"total_discharge_tripped":true' ||
  fail "Ausloesung nicht im JSON"

# Ausgänge vor der Quittierung ausschalten, damit die Strings nach dem
# Wiedereinschalten nicht sofort wieder am 5-A-Limit auslösen.
"$BIN/bmscli" -s "$SHM" --no-color discharge off --all >/dev/null ||
  fail "discharge off (Gesamtlimit)"
"$BIN/bmscli" -s "$SHM" --no-color charge off --all >/dev/null ||
  fail "charge off (Gesamtlimit)"
"$BIN/bmscli" -s "$SHM" --no-color clear --all >/dev/null ||
  fail "clear (Gesamtlimit)"

# Regressionstest: Nach clear/restart darf der alte Scheduler-Zeitstempel
# nicht sofort AFE_STATE_ERROR auslösen. Alle Strings müssen wieder RUN
# erreichen.
RUN=0
i=0
while [ "$i" -lt 100 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  [ "$RUN" = "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.2
done
[ "$RUN" = "$PACKS" ] || {
  cat "$TMP/bmsd_total.log"
  fail "Quittierung: nur $RUN von $PACKS Strings in RUN"
}
if grep -q "Scheduler steht" "$TMP/bmsd_total.log"; then
  cat "$TMP/bmsd_total.log"
  fail "Quittierung: Scheduler-Fehler nach Quittierung"
fi

"$BIN/bmscli" -s "$SHM" --no-color restart --all >/dev/null ||
  fail "restart (Gesamtlimit)"

# Warten, bis die Reinitialisierung sichtbar wird (nicht mehr alle RUN).
i=0
while [ "$i" -lt 50 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  [ "$RUN" != "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.1
done
[ "$RUN" != "$PACKS" ] || fail "Neustart: keine Reinitialisierung sichtbar"

i=0
while [ "$i" -lt 100 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  [ "$RUN" = "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.2
done
[ "$RUN" = "$PACKS" ] || {
  cat "$TMP/bmsd_total.log"
  fail "Neustart: nur $RUN von $PACKS Strings in RUN"
}
if grep -q "Scheduler steht" "$TMP/bmsd_total.log"; then
  cat "$TMP/bmsd_total.log"
  fail "Neustart: Scheduler-Fehler nach AFE-Neustart"
fi

# Regressionstest 2.1: Ein AFE-Neustart eines Strings darf dessen alten
# Messwert nicht als zusaetzlichen Strom in das Gesamtlimit einrechnen.
# 50 A Limit und 48 A Last: Der eingefrorene Strom (~8 A) wuerde sonst
# 56 A ergeben und alle Strings abschalten. Waehrend PROBE/CONFIGURE/
# DIAGNOSE hat der String keine stromfuehrenden MOSFETs und darf nicht
# mitzaehlen.
kill -TERM "$PID_BMSD"
wait "$PID_BMSD" || true
PID_BMSD=
mkdir -p "$TMP/restartconf"
sed 's/\("max_total_discharge_current_a":\)[[:space:]]*[0-9][0-9.]*/\1 50.0/' \
  "$ROOT/config/bms.json" >"$TMP/restart.json"
grep -q '"max_total_discharge_current_a": 50.0' "$TMP/restart.json" ||
  fail "Neustart-Testkonfiguration nicht erzeugt"
"$BIN/bmsconfigbuilder" -i "$TMP/restart.json" -o "$TMP/restartconf" >/dev/null ||
  fail "Neustart-Testkonfiguration nicht baubar"
"$BIN/bmsd" --simulate --sim-load 48 -c "$TMP/restartconf" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd_stale.log" 2>&1 &
PID_BMSD=$!

ready=0
i=0
while [ "$i" -lt 60 ]; do
  if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "AFE       "; then
    ready=1
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
[ "$ready" = "1" ] ||
  { cat "$TMP/bmsd_stale.log"; fail "bmsd wurde nicht bereit (Neustart-Strom)"; }

"$BIN/bmscli" -s "$SHM" --no-color charge off --all >/dev/null ||
  fail "charge off (Neustart-Strom)"
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null ||
  fail "discharge on (Neustart-Strom)"

RUN=0
ON=0
i=0
while [ "$i" -lt 120 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  ON=$(count_matches "$SNAP" '"power":"ON"')
  [ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.1
done
[ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] || {
  cat "$TMP/bmsd_stale.log"
  fail "Neustart-Strom: nur $RUN RUN / $ON ON von $PACKS Strings"
}

sleep 0.5
SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status)
TOTAL_I=$(printf '%s\n' "$SNAP" |
  sed -n 's/.*"total_discharge_current":\([0-9][0-9.]*\).*/\1/p' | head -1)
awk -v i="$TOTAL_I" 'BEGIN { exit !(i > 44.0 && i < 50.0) }' || {
  printf '%s\n' "$SNAP"
  fail "Neustart-Strom: Last nicht im erwarteten Bereich ($TOTAL_I A)"
}
printf '%s\n' "$SNAP" | grep -q '"total_discharge_tripped":false' ||
  fail "Neustart-Strom: Limit bereits vor dem Neustart ausgeloest"

"$BIN/bmscli" -s "$SHM" --no-color restart --pack 1 >/dev/null ||
  fail "restart --pack 1 (Neustart-Strom)"

# Waehrend der Neustart laeuft, darf der alte Strom nicht zum Ausloesen
# fuehren. 2 s decken PROBE/CONFIGURE/DIAGNOSE und die 250-ms-Mittelung ab.
i=0
while [ "$i" -lt 20 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  if printf '%s\n' "$SNAP" | grep -q '"total_discharge_tripped":true'; then
    printf '%s\n' "$SNAP"
    cat "$TMP/bmsd_stale.log"
    fail "Neustart-Strom: eingefrorener Strom loeste Gesamtlimit aus"
  fi
  [ "$(count_matches "$SNAP" 'TOTAL_OC_DISCHARGE')" = "0" ] || {
    printf '%s\n' "$SNAP"
    cat "$TMP/bmsd_stale.log"
    fail "Neustart-Strom: TOTAL_OC_DISCHARGE waehrend Neustart"
  }
  i=$((i + 1))
  sleep 0.1
done

RUN=0
ON=0
i=0
while [ "$i" -lt 120 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  ON=$(count_matches "$SNAP" '"power":"ON"')
  [ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.1
done
[ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] || {
  cat "$TMP/bmsd_stale.log"
  fail "Neustart-Strom: nach restart nur $RUN RUN / $ON ON von $PACKS Strings"
}
if grep -q "Gesamtentladestrom" "$TMP/bmsd_stale.log"; then
  cat "$TMP/bmsd_stale.log"
  fail "Neustart-Strom: Gesamtlimit trotz nur 48 A ausgeloest"
fi

# Normalbetrieb: Nach einem AFE-Neustart müssen die Strings mit aktivem
# Fahrwunsch wieder in den Zustand ON zurückkehren.
kill -TERM "$PID_BMSD"
wait "$PID_BMSD" || true
PID_BMSD=
"$BIN/bmsd" --simulate --sim-load 5 -c "$CONF" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd_restart.log" 2>&1 &
PID_BMSD=$!

ready=0
i=0
while [ "$i" -lt 60 ]; do
  if "$BIN/bmscli" -s "$SHM" --no-color status 2>/dev/null | grep -q "AFE       "; then
    ready=1
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
[ "$ready" = "1" ] ||
  { cat "$TMP/bmsd_restart.log"; fail "bmsd wurde nicht bereit (Neustart-ON)"; }

"$BIN/bmscli" -s "$SHM" --no-color charge on --all >/dev/null ||
  fail "charge on (Neustart-ON)"
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null ||
  fail "discharge on (Neustart-ON)"

RUN=0
ON=0
i=0
while [ "$i" -lt 100 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  ON=$(count_matches "$SNAP" '"power":"ON"')
  [ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.2
done
[ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] || {
  cat "$TMP/bmsd_restart.log"
  fail "Neustart-ON: nur $RUN RUN / $ON ON von $PACKS Strings"
}

"$BIN/bmscli" -s "$SHM" --no-color restart --all >/dev/null ||
  fail "restart (Neustart-ON)"

RUN=0
ON=0
i=0
while [ "$i" -lt 120 ]; do
  SNAP=$("$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null || true)
  RUN=$(count_matches "$SNAP" '"afe":"RUN"')
  ON=$(count_matches "$SNAP" '"power":"ON"')
  [ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] && break
  i=$((i + 1))
  sleep 0.2
done
[ "$RUN" = "$PACKS" ] && [ "$ON" = "$PACKS" ] || {
  cat "$TMP/bmsd_restart.log"
  fail "Neustart-ON: nach restart nur $RUN RUN / $ON ON von $PACKS Strings"
}
if grep -q "Scheduler steht" "$TMP/bmsd_restart.log"; then
  cat "$TMP/bmsd_restart.log"
  fail "Neustart-ON: Scheduler-Fehler nach AFE-Neustart"
fi

# CS-Multiplexer: Ein Kernel-Fehler beim Setzen der CS-GPIOs darf im Betrieb
# nicht vorkommen und muss sofort zur Notabschaltung fuehren. Die Simulation
# laesst die Umschaltung auf String 2 nach einigen Zyklen scheitern.
kill -TERM "$PID_BMSD"
wait "$PID_BMSD" || true
PID_BMSD=
"$BIN/bmsd" --simulate --sim-fault mux -c "$CONF" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd_mux.log" 2>&1 &
PID_BMSD=$!

i=0
while [ "$i" -lt 60 ] && ! grep -q "bmsd bereit" "$TMP/bmsd_mux.log"; do
  i=$((i + 1))
  sleep 0.2
done
grep -q "bmsd bereit" "$TMP/bmsd_mux.log" ||
  { cat "$TMP/bmsd_mux.log"; fail "bmsd startet nicht (Mux-Test)"; }

ready=0
i=0
while [ "$i" -lt 60 ]; do
  if "$BIN/bmscli" -s "$SHM" --no-color --json status 2>/dev/null |
     grep -q '"id":1,"name":"[^"]*","valid":true'; then
    ready=1
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
[ "$ready" = "1" ] ||
  { cat "$TMP/bmsd_mux.log"; fail "String 1 ohne Messwerte (Mux-Test)"; }

# MOS einschalten, damit die Notabschaltung sie wieder sperren muss.
"$BIN/bmscli" -s "$SHM" --no-color charge on --all >/dev/null ||
  fail "charge on (Mux-Test)"
"$BIN/bmscli" -s "$SHM" --no-color discharge on --all >/dev/null ||
  fail "discharge on (Mux-Test)"

i=0
while [ "$i" -lt 120 ] &&
      ! grep -q "Notabschaltung: CS-Multiplexer" "$TMP/bmsd_mux.log"; do
  i=$((i + 1))
  sleep 0.2
done
grep -q "Notabschaltung: CS-Multiplexer" "$TMP/bmsd_mux.log" || {
  cat "$TMP/bmsd_mux.log"
  fail "Mux-Ausfall fuehrt nicht zur Notabschaltung"
}
grep -q "CS-Multiplexer nicht umschaltbar" "$TMP/bmsd_mux.log" ||
  fail "nicht schaltbarer String wird nicht gemeldet"

MUX=$("$BIN/bmscli" -s "$SHM" --no-color --json status)
check_emergency "Mux-Ausfall" "$TMP/bmsd_mux.log" "$MUX"

# Nach einem Kernel-Fehler gibt es keine Hardwarezugriffe mehr: bmsd muss
# sich selbst mit Fehlerstatus beenden.
status=0
wait "$PID_BMSD" || status=$?
PID_BMSD=
[ "$status" -eq 1 ] ||
  fail "Mux-Ausfall: bmsd beendet sich nicht mit Fehler (Status $status)"
grep -q "bmsd beendet sich wegen Hardwarefehler" "$TMP/bmsd_mux.log" ||
  fail "Mux-Ausfall: Programmende wird nicht gemeldet"

# SPI-Transfer: Auch ein fehlgeschlagener Kernel-Transfer (ioctl) muss ohne
# Wartezeit auf weitere Fehler zur Notabschaltung fuehren.
"$BIN/bmsd" --simulate --sim-fault comm -c "$CONF" --state-dir "$STATE" \
  --shm "$SHM" --no-syslog --priority 0 -v >"$TMP/bmsd_spi.log" 2>&1 &
PID_BMSD=$!

i=0
while [ "$i" -lt 120 ] &&
      ! grep -q "Notabschaltung: SPI-Transfer" "$TMP/bmsd_spi.log"; do
  i=$((i + 1))
  sleep 0.2
done
grep -q "Notabschaltung: SPI-Transfer" "$TMP/bmsd_spi.log" || {
  cat "$TMP/bmsd_spi.log"
  fail "SPI-Transferfehler fuehrt nicht zur Notabschaltung"
}
grep -q "Kernel-I/O-Fehler" "$TMP/bmsd_spi.log" ||
  fail "Kernel-I/O-Fehler wird nicht gemeldet"

SPI=$("$BIN/bmscli" -s "$SHM" --no-color --json status)
check_emergency "SPI-Transferfehler" "$TMP/bmsd_spi.log" "$SPI"

status=0
wait "$PID_BMSD" || status=$?
PID_BMSD=
[ "$status" -eq 1 ] ||
  fail "SPI-Transferfehler: bmsd beendet sich nicht mit Fehler (Status $status)"
grep -q "bmsd beendet sich wegen Hardwarefehler" "$TMP/bmsd_spi.log" ||
  fail "SPI-Transferfehler: Programmende wird nicht gemeldet"

echo "Integrationstest OK"
