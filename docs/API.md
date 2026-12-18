# API-Referenz

Programmabläufe, Zustände und interne Funktionen: [`PROGRAMS.md`](PROGRAMS.md).

## HTTP (bmswebd)

### `GET /api/v1/data`

Antwort: `application/cbor`, ein CBOR-Map mit den Messwerten eines
konsistenten Zyklus.

Header:

| Header | Bedeutung |
|---|---|
| `ETag` | `"<Zyklus>-<Zeitstempel>"`; mit `If-None-Match` → `304 Not Modified` |
| `X-BMS-Cycle` | Zyklusnummer als Zahl |
| `X-BMS-Age-Ms` | Alter des Snapshots in ms |
| `Cache-Control` | `no-store` |

Statuscodes:

- `200` – Daten vorhanden und jünger als 10 s
- `304` – ETag unverändert
- `503` – `bmsd` nicht erreichbar, Daten veraltet oder kein Shared Memory

### `POST /api/v1/command`

Body: `application/json`, max. 8 KiB.

```json
{"action":"charge","enable":true,"pack":"all"}
{"action":"discharge","enable":false,"pack":3}
{"action":"clear","pack":"all"}
{"action":"restart","pack":2}
```

- `action`: `charge`, `discharge`, `clear`, `restart`
  (Aliase: `laden`, `entladen`, `clear_errors`, `reset`)
- `enable`: bool oder 0/1, nur für `charge`/`discharge`
- `pack`: `"all"`, `"*"`, `3`, `"3"` oder `"Pack 3 - Name"`; fehlt es, gilt
  `all`

Antworten:

```json
{"ok":true,"affected":6}
{"error":"Befehl oder Pack ungueltig"}
{"error":"bmsd nicht erreichbar"}
```

Die Antwort kommt erst, nachdem `bmsd` den Befehl bestätigt hat (max. 2 s).

### `GET /api/v1/info`

```json
{"service":"bmswebd","cbor_version":1,"shm":"/bmsd_v1",
 "packs":6,"cycle":1234,"data_valid":true,"age_ms":12,"uptime_s":3600}
```

### `GET /healthz`

- `200 ok` bei Datenalter ≤ 5 s
- `503 stale` sonst

## CBOR-Schema

Alle Zahlen sind `uint32`, alle Messwerte `float32`. Ströme sind positiv beim
Laden und negativ beim Entladen. Spannungen in Volt, Ströme in Ampere,
Temperaturen in °C, Kapazitäten in Ah, Zeiten in Sekunden.

### Wurzel

| Schlüssel | Typ | Bedeutung |
|---|---|---|
| `v` | uint | CBOR-Schemaversion (1) |
| `cycle` | uint | Zyklusnummer des Daemons |
| `pack_count` | uint | Anzahl der Strings |
| `bus_voltage` | float | gemessene Busspannung |
| `bus_valid` | bool | Busmessung gültig |
| `total` | map | Gesamtkennzahlen |
| `packs` | array[map] | ein Eintrag pro String |

### `total`

| Schlüssel | Typ | Bedeutung |
|---|---|---|
| `current` | float | Summenstrom der Strings mit geschlossenem Leistungspfad (positiv = laden) |
| `soc` | float | kapazitätsgewichteter SOC in % |
| `power` | float | Summenleistung in W |
| `packs_with_faults` | uint | Anzahl Strings mit Fehlern |
| `discharge_limit` | float | Konfiguriertes Gesamtentladelimit in A (0 = aus) |
| `discharge_tripped` | bool | Gesamtentladelimit hat ausgelöst; Strings bis zur Quittierung gesperrt |

### Pack

| Schlüssel | Typ | Bedeutung |
|---|---|---|
| `id` | uint | 1-basierte Stringnummer |
| `name` | string | Anzeigename |
| `valid` | bool | Messwerte gültig |
| `afe_state` | uint | 0 DISABLED, 1 PROBE, 2 CONFIGURE, 3 DIAGNOSE, 4 RUN, 5 FAULT |
| `power_state` | uint | 0 OFF, 1 PRECHARGE, 2 ON, 3 FAULT |
| `faults` | uint | aktive + gelatchte Fehlerbits |
| `latched` | uint | gelatchte Fehlerbits |
| `warnings` | uint | Warnbits |
| `fault_list` | array[uint] | gesetzte Fehlerbit-Indizes |
| `warn_list` | array[uint] | gesetzte Warnbit-Indizes |
| `charge_req` | bool | Lade-Freigabe des Nutzers |
| `discharge_req` | bool | Entlade-Freigabe des Nutzers |
| `mos` | uint | Bit 0 DSG, Bit 1 CHG, Bit 2 PRE |
| `balancing` | uint | Bitmaske der balancierenden Zellen |
| `spi_errors` | uint | SPI-Fehler insgesamt |
| `diag_result` | uint | Bitmaske der auffälligen Zellen (0 = OK) |
| `cells` | array[16] float | Zellspannungen |
| `temps` | array[4] float | NTC-Temperaturen |
| `die_temp` | float | AFE-Die-Temperatur |
| `voltage` | float | VBLK (Packspannung) |
| `current` | float | Packstrom (positiv = laden, kalibriert) |
| `available_charge` | float | verfügbarer Ladestrom |
| `available_discharge` | float | verfügbarer Entladestrom (negativ) |
| `soc` | float | SOC des Strings in % (Coulomb-Zählung) |
| `cycles` | float | äquivalente Vollzyklen |
| `total_capacity_ah` | float | Nennkapazität |
| `available_capacity_ah` | float | verfügbare Kapazität |

Zellsumme, schneller Strom, I²t und die rohen AFE-Alarmregister
stehen bewusst nur im Shared Memory (`bmscli status --json`) und nicht im
CBOR-Protokoll, weil die Weboberfläche sie nicht nutzt. Eine separate
PVDD-Messung gibt es nicht: PVDD ist auf dieser Platine die Packspannung
(`voltage`).

## Fehlerbits

| Bit | Name | Bedeutung |
|---|---|---|
| 0 | `HW_OC_CHARGE` | Hardware-Überstrom Laden |
| 1 | `HW_OC_DISCHARGE` | Hardware-Überstrom Entladen |
| 2 | `HW_SHORT` | Kurzschluss |
| 3 | `CELL_OVER_VOLTAGE` | Zelle Überspannung |
| 4 | `CELL_UNDER_VOLTAGE` | Zelle Unterspannung |
| 5 | `PACK_OVER_VOLTAGE` | Pack Überspannung |
| 6 | `PACK_UNDER_VOLTAGE` | Pack Unterspannung |
| 7 | `CELL_MISMATCH` | Zellspreizung |
| 8 | `PACK_OVER_TEMP` | Pack Übertemperatur |
| 9 | `PACK_UNDER_TEMP` | Pack Untertemperatur |
| 10 | `DIE_OVER_TEMP` | Die Übertemperatur |
| 11 | `DIE_UNDER_TEMP` | Die Untertemperatur |
| 12 | `HW_OVER_TEMP` | Hardware-Übertemperatur |
| 13 | `COMM_ERROR` | Kommunikationsfehler |
| 14 | `AFE_STATE_ERROR` | AFE-Zustandsfehler |
| 15 | `DIAG_ERROR` | Diagnosefehler |
| 16 | `CONFIG_ERROR` | Konfigurationsfehler |
| 17 | `WATCHDOG` | Watchdog |
| 18 | `CHIP_SUPPLY` | Chipversorgung |
| 19 | `BUS_VOLTAGE_INVALID` | Busspannung ungültig |
| 20 | `PRECHARGE_TIMEOUT` | Vorlade-Timeout |
| 21 | `PRECHARGE_I2T` | Vorlade-I²t überschritten |
| 22 | `SW_OC_CHARGE` | Software-Überstrom Laden |
| 23 | `SW_OC_DISCHARGE` | Software-Überstrom Entladen |
| 24 | `EXTERNAL_PROTECTION` | externer Schutz |
| 25 | `SYSTEM_ERROR` | Systemfehler |
| 26 | `MEASUREMENT_INVALID` | Messwert unplausibel |
| 27 | `TOTAL_OC_DISCHARGE` | Gesamtentladestrom überschritten; alle Strings gesperrt (gelatcht auf allen Strings) |

Harte Fehler werden gelatcht und bleiben bis `clear` aktiv. Dazu zählen
Hardware-Überstrom, Kurzschluss, Kommunikations-, Zustands-, Diagnose-,
Konfigurations-, Watchdog- und Versorgungsfehler, ungültige Messwerte,
Vorlade- und Systemfehler sowie `TOTAL_OC_DISCHARGE`.

Zell-Über-/Unterspannung, Pack-Über-/Unterspannung, Temperaturfehler und
der Software-Überstrom sind dagegen selbstheilend: Sie verschwinden ohne
Quittierung, sobald die Größe unter die Clear-Schwelle zurückgeht
(Zellspannung: `cell_*_clear_v`, Packspannung: 1 V, Temperaturen: 2 K).
Über-/Unterspannung sperren nur die jeweilige Richtung; Temperaturfehler
sperren Laden und Entladen. Der Software-Überstrom bleibt nach dem
Auslösen für 10 s gesperrt und fällt erst danach unter die Freigabe-
schwelle zurück.

## Warnbits

| Bit | Name |
|---|---|
| 0 | `CELL_DELTA_HIGH` |
| 1 | `TEMP_DELTA_HIGH` |
| 2 | `SOC_LOW` |
| 3 | `BALANCING_ACTIVE` |
| 4 | `SPI_RETRY` |
| 5 | `DERATING_TEMPERATURE` |
| 6 | `PACK_TEMP_HIGH` |
| 7 | `PACK_TEMP_LOW` |
| 8 | `CURRENT_NEAR_LIMIT` |
| 9 | `CHARGE_PROHIBIT_LV` — AFE verbietet das Laden (Zellspannung zu niedrig); sperrt nur den Ladepfad |
| 10 | `MEASUREMENT_SUM_MISMATCH` — VBLK und Zellsumme weichen voneinander ab |
| 11 | `DERATING_VOLTAGE` — Ladestrom wegen hoher Zellspannung reduziert |
| 12 | `ALERT_LINE` — ALERT-Leitung liegt low, aber kein Alarmregister meldet eine Ursache (falsche Zuordnung oder defekte Leitung) |

## Shared-Memory-PDO

Zusätzlich zu den über CBOR übertragenen Feldern enthält `bms_pack_pdo`
die unkalibrierten Stromrohwerte `current_raw` und `fast_current_raw`
(CC0 bzw. `CURRENT[14:0]`, jeweils mit dem Sensorfaktor multipliziert).
Sie dienen der Kalibrierung (`bmscli calib`) und der Diagnose.
`hw_alert_line` spiegelt den Zustand der ALERT-Leitung (1 = low = Alarm),
`hw_alert_flags`/`hw_alert_state`/`hw_alert_cells`/`hw_alert_aux` die
rohen AFE-Alarmregister.

Der Header enthält zusätzlich `total_current_valid`: 0 bedeutet, dass
mindestens ein String keinen gültigen Strom liefert (z. B. nach einem
Kommunikationsfehler) und `total_current` deshalb unvollständig ist. Der
Befehlskanal liegt in `bms_pack_cmd`; Freigaben und Sequenznummer stehen
gemeinsam in `flags_seq` und werden per Compare-and-Swap geschrieben.

`BMS_ABI_VERSION` ist **3**. Ältere Programme werden beim Öffnen des
Shared Memory abgewiesen. Nach einem Update müssen `bmsd`, `bmswebd`,
`bmsmonitord` und `bmscli` gemeinsam neu gebaut werden.

## Monitor-Pub/Sub (bmsmonitord)

Der Monitor bindet einen Unix-Datagram-Socket (Standard
`/run/bmsmonitord.sock`). Ablauf eines Abonnenten:

1. Eigenen `AF_UNIX`/`SOCK_DGRAM`-Socket an einen Pfad oder abstrakten Namen
   binden.
2. Ein Byte `S` an den Monitor-Socket senden.
3. Für jeden neuen Zyklus ein Datagramm mit demselben CBOR-Snapshot wie
   `/api/v1/data` empfangen.
4. Mit `U` abbestellen (oder Socket schließen).

Es werden bis zu 16 Abonnenten unterstützt. Nicht erreichbare Abonnenten
werden automatisch entfernt. Der Monitor blockiert nie den Daemon.

## Beispiel: CBOR mit Python lesen

```python
import urllib.request, cbor2
raw = urllib.request.urlopen("http://127.0.0.1:8080/api/v1/data").read()
data = cbor2.loads(raw)
print(data["total"]["soc"], [p["name"] for p in data["packs"]])
```

`cbor2` ist nicht Teil des Zielsystems, sondern nur ein Beispiel für einen
externen Konsumenten.
