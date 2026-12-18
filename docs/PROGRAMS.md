# Programm-Dokumentation

Diese Referenz beschreibt alle Programme des BMS, ihre Aufgaben, Abläufe,
Zustände, Funktionen und die wichtigsten Variablen. Ergänzende Dokumente:

- `README.md` – Überblick, Schnellstart, Build, Deployment
- `docs/CONFIG.md` – vollständige Konfigurationsreferenz
- `docs/API.md` – HTTP-, CBOR- und CLI-Formate

---

## 1. Systemübersicht

```mermaid
flowchart LR
    CFG["bmsconfigbuilder · bms.json → *.bin"]
    HW["Hardware · SPI + GPIO-CS + IIO"]
    DAEMON["bmsd · Regelung und Zustände"]
    SHM[("Shared Memory · Header + 8 PDOs + 8 Befehle")]
    WEB["bmswebd · HTTP + CBOR"]
    MON["bmsmonitord · Prüfung + Verteilung"]
    CLI["bmscli · Terminal + Steuerung"]
    BROWSER["Browser"]
    MQTT["MQTT-Broker"]

    CFG -->|"global.bin, packN.bin"| DAEMON
    HW <-->|"SPI/GPIO/IIO"| DAEMON
    DAEMON -->|"seqlock + doorbell"| SHM
    SHM -->|"Snapshot"| WEB
    SHM -->|"Snapshot + Befehle"| MON
    SHM -->|"Snapshot + Befehle"| CLI
    WEB -->|"HTTP/CBOR"| BROWSER
    MON -->|“Unix-Datagram · CBOR”| EXT["Abonnenten"]
    MON -->|“JSON, QoS 0, alle 10 s”| MQTT
```

`bmsd` ist der einzige Schreiber der Messdaten. Alle anderen Prozesse lesen
denselben Speicherbereich und senden Steuerbefehle über einen lockfreien
Befehlskanal zurück. Fällt `bmsd` aus, erkennen die Leser das an
`hdr.alive == 0` bzw. am Alter der Daten.

| Programm | Aufgabe | Schreibt |
|---|---|---|
| `bmsd` | AFE-Auslesung, Schutzlogik, Vorladung, Balancing, SOC, Persistenz | Shared Memory, Zustandsdateien |
| `bmswebd` | Web-Oberfläche und JSON/CBOR-API, Befehlskanal | nur Befehle im Shared Memory |
| `bmsmonitord` | Plausibilitätsprüfung, Anomalie-Logging, CBOR-Abonnenten, optionaler MQTT-Publisher | nur Befehle, Socket, MQTT |
| `bmscli` | Anzeige und Steuerung im Terminal | nur Befehle |
| `bmsconfigbuilder` | JSON → Binärkonfiguration | `global.bin`, `packN.bin` |

---

## 2. Gemeinsame Grundlagen

### 2.1 Build-Ziele

| Ziel | Ergebnis |
|---|---|
| `make` / `make host` | `build/host/bin/*`, `build/config/*` (mit Simulation) |
| `make SIM=0` | dasselbe ohne Simulator → `build/host-nosim/bin/*` |
| `make WERROR=1` | wie oben, Warnungen sind Fehler |
| `make check` | Neubau mit erweiterten Warnungen (`-Wunused-macros`, `-Wlogical-op`, …) und `-Werror` |
| `make test` | Unit-Tests, Frontend-Tests, Integrationstest (immer `SIM=1`) |
| `make test-web` | nur die jsdom-Tests der Web-Oberfläche |
| `make sim` | startet `bmsd` mit Simulation |
| `make config` | erzeugt die Binärkonfiguration neu |
| `make target CROSS_COMPILE=…` | Cross-Build für den Luckfox Pico (`SIM=0` als Default) |

**Build-Schalter `SIM`** (in `mk/config.mk`): steuert `BMS_WITH_SIM`.
Bei `SIM=0` wird `core/src/sim.c` nicht in `libbmscore.a` aufgenommen, die
`bms_sim_*`-Deklarationen in `bms/sim.h` entfallen und `bmsd` lehnt
`--simulate` mit einer Meldung ab. `make test` und `make sim` erzwingen
`SIM=1`. Die beiden Varianten nutzen getrennte Build-Verzeichnisse
(`build/host` / `build/host-nosim`).

Alle Programme linken gegen `libbmscore` (`core/src`). Die Header in
`core/include/bms` definieren die ABI; `BMS_ABI_VERSION` (aktuell `3`) wird
beim Öffnen des Shared Memory geprüft.

### 2.2 Zeitbasis

| Funktion | Bedeutung |
|---|---|
| `bms_now_ms()` | monotone Millisekunden (`CLOCK_MONOTONIC`), Basis für alle Zeitdifferenzen |
| `bms_now_ts(sec, nsec)` | Wanduhr als Sekunden/Nanosekunden für `hdr.timestamp_s/ns` |
| `bms_sleep_ms(ms)` | kurze Pause in Hilfsprozessen |

Alle Zustandsmaschinen rechnen mit `bms_now_ms()`, nicht mit Zykluszählern.
Das bleibt auch bei Timer-Jitter korrekt.

### 2.3 Logging (`core/src/log.c`)

`bms_log_init(ident, verbose, use_syslog)` legt den Syslog-Ident fest.
Makros: `BMS_LOGE`, `BMS_LOGW`, `BMS_LOGI`, `BMS_LOGD`.

- Mit Syslog: jede Meldung geht an `LOG_DAEMON`.
- Mit `-v`: zusätzlich mit Zeitstempel und Level auf `stderr`.
- Ohne `-v` und ohne Syslog (Tests): keine Ausgabe.

### 2.4 Shared Memory (`core/src/ipc.c`)

```text
+----------------------------+  Offset 0
| bms_shm_header  (80 B)     |
+----------------------------+  80
| bms_pack_pdo[8] (je 252 B) |
+----------------------------+  2096
| bms_pack_cmd[8] (je 32 B)  |
+----------------------------+  2352 B gesamt
```

Der Name kommt aus der Konfiguration (`system.shm_name`, Standard
`/bmsd_v1`). `bmsd` legt das Objekt mit `shm_unlink` + `O_CREAT|O_EXCL` neu an;
Leser erkennen einen Neustart an Inode/Device-Wechsel (sie prüfen alle 2 s
`/dev/shm/<name>`).

**Header-Felder (`bms_shm_header`):**

| Feld | Aufgabe |
|---|---|
| `magic` | `BMS_SHM_MAGIC` („BSM1“), erkennt fremde/alte Objekte |
| `abi_version` | muss `BMS_ABI_VERSION` entsprechen |
| `struct_size` | `sizeof(bms_shm)` des Schreibers, Schutz gegen Layout-Drift |
| `pack_capacity` | immer `BMS_MAX_PACKS` (8) |
| `pack_count` | tatsächlich konfigurierte Strings |
| `sync` | Seqlock-Zähler: ungerade = Schreiber aktiv |
| `doorbell` | Futex-Wort, wird pro Veröffentlichung erhöht |
| `alive` | 1 = `bmsd` läuft, 0 = beendet/startet |
| `cycle` | Zyklusnummer des Snapshots |
| `timestamp_s/ns` | Wanduhrzeit der Veröffentlichung |
| `bus_voltage`, `bus_voltage_valid` | gemessene Busspannung und Gültigkeit |
| `total_current` | Summe der Ströme (positiv = laden) |
| `total_current_valid` | 1 = Summe vollständig; 0 = mindestens ein String ohne gültigen Strom (die Summe ist dann unvollständig) |
| `total_soc` | kapazitätsgewichteter Mittelwert |
| `total_voltage` | Mittel der Packspannungen |
| `total_power_w` | Summe `pack_voltage * current` |
| `packs_with_faults` | Anzahl Strings mit `faults != 0` |
| `total_discharge_limit_a` | konfiguriertes Gesamtentladelimit (0 = aus) |
| `total_discharge_tripped` | 1, solange die globale Auslösung nicht quittiert ist |

**Konsistenz (Seqlock):**

```mermaid
sequenceDiagram
    participant D as bmsd
    participant S as Shared Memory
    participant R as Leser
    D->>S: sync++ (ungerade)
    D->>S: Header + PDOs schreiben
    D->>S: sync++ (gerade), doorbell++, futex_wake
    R->>S: sync lesen (muss gerade sein)
    R->>S: Header + PDOs kopieren
    R->>S: sync erneut lesen
    alt beide gleich und gerade
        R-->>R: Snapshot gültig
    else geändert
        R->>S: neuer Versuch (max. 16)
    end
```

`bms_ipc_publish()` fasst `publish_begin`/`publish_end` zusammen. Leser nutzen
`bms_snapshot_read()`; schlägt der stabile Zustand nach 16 Versuchen fehl,
kommt `BMS_ERR_TIMEOUT` zurück (die Leser überspringen dann den Zyklus).

**Warten auf neue Daten:** `bms_ipc_wait(shm, last, timeout_ms, &new)` wartet
per `FUTEX_WAIT` auf `hdr.doorbell`. Rückgabe `0` = neue Daten, `1` = Timeout,
negativ = Fehler. `bmsd` weckt mit `FUTEX_WAKE` alle Wartenden.

### 2.5 Befehlskanal (`bms_pack_cmd`)

Pro String existiert ein 32-Byte-Block. Es gibt keine Sperren; alle Felder
werden atomar mit Acquire/Release geschrieben.

| Feld | Aufgabe |
|---|---|
| `flags_seq` | ein 64-Bit-Wort: [31:0] Sequenznummer, [32] Laden, [33] Entladen |
| `ack` | zuletzt vom Daemon bestätigte Sequenznummer; deckt alle Sequenzen ≤ `ack` ab |
| `clear_request` / `clear_ack` | Zähler für „Fehler quittieren“ |
| `restart_request` / `restart_ack` | Zähler für „AFE neu initialisieren“ |

Freigaben und Sequenznummer liegen bewusst im selben Wort: Zwei gleichzeitige
Schreiber (CLI, Web) können es nur per Compare-and-Swap aktualisieren, sodass
jede Sequenznummer eindeutig zu der Freigabe gehört, die derselbe Vorgang
geschrieben hat. Eine getrennte Ablage von `seq` und `charge_enable` würde
bei zwei Schreibern Sequenz und Wunsch mischen. Der zuletzt erfolgreiche CAS
bestimmt den Zustand; `bms_cmd_read()` lädt das Wort einmal mit Acquire und
leitet daraus Sequenz und beide Freigaben ab.

Ablauf eines Befehls:

```mermaid
sequenceDiagram
    participant C as bmscli / bmswebd
    participant S as Shared Memory
    participant D as bmsd
    C->>S: flags_seq per CAS setzen (Freigabe + seq++)
    C->>S: auf ack >= seq warten (Polling, max. Timeout)
    D->>S: bms_cmd_read() (nicht blockierend)
    D->>D: Befehl anwenden
    D->>S: ack = seq, clear_ack/restart_ack setzen
    C-->>C: bestätigt
```

Zähler statt boolescher Flags sorgen dafür, dass auch ein zweiter
Quittierbefehl erkannt wird, ohne dass ein Feld zurückgesetzt werden muss.
`bms_command_execute()` sendet den Befehl an alle oder einen String und wartet
auf die Bestätigung (Standard-Timeout 2000 ms).

### 2.6 Fehler- und Warnbits

`core/include/bms/common.h` definiert 28 Fehlerbits und 13 Warnbits. Die
Namen werden über `BMS_FAULT_BITS(X)`/`BMS_WARNING_BITS(X)` als X-Makro
erzeugt, damit Enum, Namenstabelle und Logformat nicht auseinanderlaufen.

Wichtige Gruppen:

- **Hardware:** `HW_OC_CHARGE`, `HW_OC_DISCHARGE`, `HW_SHORT`, `HW_OVER_TEMP`,
  `CELL_MISMATCH`, `CHIP_SUPPLY`
- **Messung/Zellen:** `CELL_OVER_VOLTAGE`, `CELL_UNDER_VOLTAGE`,
  `PACK_OVER_VOLTAGE`, `PACK_UNDER_VOLTAGE`, `MEASUREMENT_INVALID`
- **Lifecycle:** `COMM_ERROR`, `AFE_STATE_ERROR`, `CONFIG_ERROR`, `DIAG_ERROR`,
  `WATCHDOG`, `SYSTEM_ERROR`
- **Betrieb:** `PRECHARGE_TIMEOUT`, `PRECHARGE_I2T`,
  `SW_OC_CHARGE`, `SW_OC_DISCHARGE`, `EXTERNAL_PROTECTION`,
  `TOTAL_OC_DISCHARGE`
- **Warnungen:** `CELL_DELTA_HIGH`, `TEMP_DELTA_HIGH`, `SOC_LOW`,
  `BALANCING_ACTIVE`, `SPI_RETRY`, `DERATING_TEMPERATURE`, `PACK_TEMP_HIGH`,
  `PACK_TEMP_LOW`, `CURRENT_NEAR_LIMIT`, `CHARGE_PROHIBIT_LV`,
  `MEASUREMENT_SUM_MISMATCH`, `DERATING_VOLTAGE`, `ALERT_LINE`

Harte Fehler werden gelatcht und bleiben bis zur Quittierung in
`latched_faults`. Selbstheilende Fehler – Zell-/Pack-Über- und -Unterspannung,
Temperaturfehler und der Software-Überstrom – werden nur in
`active_faults` geführt und verschwinden, sobald die Ursache weg ist; die
Hysterese steckt im AFE bzw. in der 2-K-Grenze der NTC-Auswertung. `bms_direction_blocks()` leitet daraus ab, ob Laden, Entladen oder
beides gesperrt ist, und ob ein „fataler“ Fehler vorliegt.

### 2.7 Konfigurations- und Zustandsdateien

Alle Binärdateien haben einen 20-Byte-Kopf (`bms_file_header`): Magic,
Version, Header-Größe, ABI-Version, Payload-Größe, CRC32.

| Datei | Magic | Inhalt |
|---|---|---|
| `global.bin` | `BSMG` | `bms_global_config` |
| `packN.bin` | `BSMP` | `bms_pack_config` inkl. AFE-Registerliste |
| `packN_state.bin` | `BMST` | `bms_pack_persist` (SOC pro String) |

`bms_config_read()` prüft Magic, Version, Größe und CRC32. Geschrieben wird
atomar über eine temporäre Datei + `rename` (`bms_write_file_atomic`).
`BMS_CONFIG_VERSION` ist 2 (neu: Clear-Schwellen für Zell-OV/UV),
`BMS_STATE_VERSION` ist 2 (Persistenzfelder als `double`).

---

## 3. Core-Bibliothek (`libbmscore`)

| Modul | Inhalt |
|---|---|
| `afe.c` | PB7170-Framing, Registerzugriffe, Umrechnung, Diagnose |
| `control.c` | Fehlerbewertung, Stromlimits, Leistungs-FSM, Balancing |
| `soc.c` | SOC pro String (Coulomb-Zählung + voller Ladeendpunkt) |
| `sim.c` | vollständige AFE-/Zell-/Bus-Simulation |
| `ipc.c` | Shared Memory, Seqlock, Doorbell, Befehle |
| `command.c` | Befehl parsen/ausführen |
| `protocol.c` | CBOR-Kodierung des Snapshots |
| `config.c` | Defaults, Validierung, Binärdateien, Persistenz |
| `calib.c` | Ausgleichsgerade für die Dreipunkt-Kalibrierung |
| `model.c` | Aggregation der Gesamtwerte inkl. Netto-Entladestrom |
| `common.c` | Namen und Textformatierung von Bits/Zuständen |
| `util.c` | CRC8/CRC32, Zeit, Arrays, Datei-Helfer |
| `log.c` | Syslog/stderr |

### 3.1 `afe.c` – PB7170-Anbindung

**Transport-Abstraktion** (`bms_afe_transport`): `select(pack)`, `read(pack,
addr, out, count)`, `write(pack, addr, value)`. Damit laufen echte Hardware
(`bmsd/src/hw.c`) und Simulation (`core/src/sim.c`) durch denselben Code.

| Funktion | Aufgabe |
|---|---|
| `bms_pb7170_prepare_read()` | baut CMD0/CMD1 für Einzel- oder Blocklesen |
| `bms_pb7170_decode_read()` | prüft CRC8 und liefert die Registerwerte |
| `bms_pb7170_prepare_write()` | baut CMD0 + Daten + CRC8 |
| `bms_afe_probe()` | liest `TOP_STATUS`, prüft `PWR_STATE == 0b11` |
| `bms_afe_safe()` | schaltet MOS, Balancing und Timer aus |
| `bms_afe_write_config()` | entsperrt `LOCK_USER`, schreibt alle konfigurierten Register, sperrt wieder |
| `bms_afe_verify_config()` | liest alle Register zurück und vergleicht |
| `bms_afe_clear_alerts()` | löscht `ALRT_FLG0/1`, `ALRT_STAT0`-RST/SLP und `ALRT_STAT1`-CLK |
| `bms_afe_enable_watchdog()` | schreibt `WD_CTRL = 0x020B` (2,75 s) |
| `bms_afe_read_status()` | liest 16 Register ab `STATUS_MISC` |
| `bms_afe_read_measurements()` | liest 28 Register ab `CC0` (Strom, Summe, Zellen, AUX, Temperatur) |
| `bms_afe_convert()` | rechnet Rohwerte in physikalische Größen um |
| `bms_afe_set_mos()` | schreibt die `MOS_TRIG`-Bits |
| `bms_afe_set_balancing()` | schreibt `BLSWEN` (Zellmaske) und `BLSW_CMD` (Timer) |
| `bms_afe_diag_*` | Kabelbruch-Diagnose (Unlock, Pull-up, Pull-down, Clear); `bms_afe_diag_read()` liest `SUM`, `VBLK` und alle Zellen in einem Zug, `bms_afe_diag_compare()` wertet nach AN2022-02 aus |

**Roh- und Messstrukturen:**

| Struktur/Feld | Inhalt |
|---|---|
| `bms_afe_raw.cc0` | CADC-Stromrohwert (vorzeichenbehaftet, 250 ms-Integration) |
| `bms_afe_raw.sum` | Summe der Zellspannungen (1,6 mV/LSB) |
| `bms_afe_raw.vblk` | Packspannung (2,5 mV/LSB) |
| `bms_afe_raw.cells[16]` | Zellrohwerte (100 µV/LSB, ≥ `0xE000` = negativ) |
| `bms_afe_raw.auxin[4]` | AUXIN-Rohwerte für die NTCs |
| `bms_afe_raw.temp` | Die-Temperatur-Rohwert |
| `bms_afe_raw.current` | schneller VADC-Strom (`CURRENT`) |
| `bms_afe_diag_raw` | `sum`, `vblk`, `cells[16]` — Rohwerte der Kabelbruchdiagnose |
| `bms_afe_measurement` | umgerechnete Werte inkl. Kalibrierung |
| `bms_afe_status` | `status_misc`, Alarmflags, Alarmstatus, Zell-/AUX-Alarme, Balancer |

**Umrechnung** (`bms_afe_convert`):

```text
Strom      = (int16)CC0 * cadc_current_factor_a
Zellsumme  = SUM   * 1.6 mV
Packspan.  = VBLK  * 2.5 mV
Zelle      = raw   * 100 µV   (raw ≥ 0xE000 → negativ, danach auf 0 V begrenzt)
NTC        = Polynom(AUXIN-Rohwert), Grad 10 (Horner-Schema, double)
Die-Temp.  = (25437 − TEMP) / 59,17 − 64,5
Fast-Strom = (CURRENT[14:0]) * vadc_current_factor_a
             Bit15 = 1 → laden; CURRENT[14:12] == 0b111 → 0 A
```

Alle Werte laufen zusätzlich durch Gain/Offset der Pack-Kalibrierung.
`finite_or_zero()` verhindert NaN/Inf im PDO.

### 3.2 `control.c` – Schutz, Limits, Leistung, Balancing

| Funktion | Aufgabe |
|---|---|
| `bms_runtime_to_pdo()` | kopiert Laufzeitfelder ins PDO (Zustand, Fehler, MOS, Balancing) |
| `bms_measurement_step()` | blockweise Messsatz-Erkennung (`SCH_CNT >> 2`), liefert `n` für `dt = 0,25 s · n`; verändert keinen Zustand |
| `bms_measurement_commit()` | bucht den Block erst nach erfolgreichem Lesen; bei einem Lesefehler bleibt derselbe Block offen |
| `bms_faults_from_hw()` | übersetzt `ALRT_FLG*`/`ALRT_STAT*` in Fehlerbits |
| `bms_evaluate_faults()` | bewertet Messwerte, Schwellen, Limits und Hardwarealarme |
| `bms_direction_blocks()` | ermittelt Lade-/Entladesperre und „fatal“ |
| `bms_update_i2t()` | integriert/zerlegt den Vorlade-I²t-Wert |
| `bms_compute_limits()` | dynamische Lade-/Entladeströme aus Temperaturtabelle, Zellspannungs-Derating und Pfadstatus |
| `bms_balancing_mask()` | wählt Zellen zum Entladen aus |
| `bms_correct_balancing_cells()` | rechnet aus dem Balancerstrom (`U_mess/R_bal`) und den Leitungswiderständen der Zellabgriffe den fehlenden Spannungsabfall heraus, inklusive der Auswirkung auf die Nachbarzellen |
| `bms_power_step()` | Lade-/Entlade-Zustandsmaschine |
| `bms_pack_update()` | vollständiger Messzyklus in fester Reihenfolge |
| `bms_clear_faults()` | setzt Fehlerbild (latch/active/warnings), I²t, SW-OC-Sperre, MOS-Wunsch sowie Scheduler-/Messsatzreferenz zurück |
| `bms_bus_ready()` | prüft Busspannung gegen `bus_voltage_min/max` |

`bms_pack_update()` ist die zentrale Pro-String-Funktion:

```text
1. bms_evaluate_faults()      Fehler + Warnungen aktualisieren
2. Lifecycle-Prüfung          COMM/AFE_STATE/CONFIG/DIAG/WATCHDOG/CHIP_SUPPLY
                              → Rückgabe 1, Aufrufer schaltet sicher ab
3. bms_power_step()           Vorladung, MOS-Bits, 0-A-Ladepfad mit Hysterese
4. bms_compute_limits()       available_charge/discharge_current
5. bms_balancing_mask()       Zellmaske + Warnung BALANCING_ACTIVE
6. bms_runtime_to_pdo()       Ergebnis ins PDO
```

**Dynamische Stromgrenzen (`bms_compute_limits`):** Maßgeblich ist für beide
Richtungen jeweils der ungünstigere Tabellenwert aus kältester und wärmster
Sensortemperatur (Minimum der Beträge). Ein einzelner heißer NTC begrenzt
damit das Laden genauso wie ein einzelner kalter das Entladen; die
Zustandsmaschine sieht nicht nur ein Extrem. Liegt eine der beiden
Temperaturen außerhalb des Tabellenbereichs, wird der Strom dieser Richtung
auf 0 gesetzt. Jede Begrenzung setzt `DERATING_TEMPERATURE`.

Zusätzlich wird der Ladestrom stufenlos reduziert, wenn die höchste
Zellspannung über `cell_over_voltage_clear_v` liegt: Zwischen Clear- und
Set-Schwelle fällt das Limit linear von 100 % auf 0 %; das setzt
`DERATING_VOLTAGE`. So wird die Ladeendphase weich abgeregelt, statt erst
an der Abschaltschwelle hart zu sperren.

Ein Ladestromlimit von 0 A öffnet ausschließlich den Ladepfad; der
Entladepfad bleibt freigegeben. Die erneute Freigabe verlangt 2 K Abstand zu
beiden Tabellengrenzen. Wird trotz gesperrtem Ladepfad ein Strom oberhalb
der 2-A-Toleranz gemessen, löst `SW_OC_CHARGE` aus.

**Bewertete Größen in `bms_evaluate_faults()`:**

- Hardwareflags und -status (siehe `bms_faults_from_hw`)
- Plausibilität: Packspannung 1…100 V, Zellsumme 1…100 V, Strom ±2000 A,
  Zelle 0,5…5 V, NTC −60…150 °C
- Zell-OV/UV, Pack-OV/UV, Zellabgleich und Die-Temperatur kommen
  ausschließlich aus den AFE-Registern (`ALRT_OVCELL`, `ALRT_UVCELL`,
  `ALRT_FLG0/1`, `ALRT_STAT0/1`). Schwellen und Hysterese stehen im
  Silizium (`THR_OVSET/OVCLR`, `THR_UVSET/UVCLR`, `THR_VBLKH/L`,
  `THR_MSMTCH`, `THR_DIOT/DIOTU`); die Software rechnet diese Grenzen
  nicht nach. Sie darf die AFE-Erkennung nicht durch eine eigene, leicht
  abweichende Schwelle überstimmen.
- Warnschwellen: wärmste/kälteste Zelle gegen `temp_warn_high_c` /
  `temp_warn_low_c` (2 K Hysterese) und Stromauslastung gegen
  `current_warn_percent` des dynamischen Limits (5 Prozentpunkte Hysterese)
- Zelldifferenz: Warnung ab `cell_mismatch_warn_v`; der Fehler selbst
  kommt als `FLG1.MIS` aus dem AFE
- Temperaturspreizung sowie Über-/Untertemperatur der NTCs aus der
  Stromtabelle (2 K Hysterese)
- ALERT-Leitung: liegt sie low, ohne dass ein Alarmregister etwas meldet,
  wird die Warnung `ALERT_LINE` gesetzt (falsche Zuordnung oder defekte
  Leitung). Ein Fehler wird daraus nicht, weil die Register auswertbar
  bleiben.
- SPI-Fehlerzähler gegen `max_consecutive_spi_errors`
- Software-Überstrom gegen die zuletzt berechneten Limits (5 % Toleranz,
  mindestens 2 A). Geprüft wird nur bei geschlossenem jeweiligem FET
  (`CHG` bzw. `DSG`) und außerhalb von `OFF`/`FAULT`; das gilt in beide
  Richtungen auch für ein Limit von 0 A (Vorzeichenbetrag, damit auch
  `-0.0 A` greift). Während der Vorladung sind diese Prüfungen ausgesetzt.
  Nach einer Abschaltung darf der noch abklingende 250-ms-Mittelwert deshalb
  keinen zusätzlichen `SW_OC_*`-Fehler auslösen.
- Packspannung gegen Zellsumme: Abweichung über
  `measurement_sum_tolerance_v` setzt `MEASUREMENT_SUM_MISMATCH`

Der Software-Überstrom ist selbstheilend. Nach dem Auslösen bleibt die
betroffene Richtung für `SW_OC_RETRY_DELAY_MS` (10 s) gesperrt; danach
wird erst wieder freigegeben, wenn der Strom unter
`Limit + halbe Toleranz` gefallen ist.

Der SOC wird vom Schätzer immer auf 0…100 % geklemmt und ist bewusst kein
Fehlerkriterium: Ein Schätzerproblem darf keine Sicherheitsabschaltung
auslösen.

**Vorzeichen:** Strom > 0 lädt, Strom < 0 entlädt.
`available_discharge_current` ist negativ.

### 3.3 `soc.c` – SOC pro String

Der SOC wird pro String geführt, nicht pro Zelle. Primär wird der vom AFE
gemessene Strom über die Zeit integriert (Coulomb-Zählung) und mit der
Nennkapazität in eine SOC-Änderung umgerechnet. Ein tatsächlich voller
Ladezustand wird anhand von mittlerer Zellspannung, Taperstrom,
Temperaturfenster und Haltezeit erkannt; danach wird der SOC auf 100 %
synchronisiert. Ohne gespeicherten Zustand wird der SOC einmalig aus der
OCV-Kennlinie geschätzt. Eine SOH-Schätzung gibt es nicht.

SOC, Durchsatz, Zyklenzähler und Voll-Lade-Timer werden als `double`
geführt. `float` hätte bei großen Durchsätzen keine Auflösung mehr für
kleine Ströme (bei 64 % SOC ging 0,17 A pro String verloren) und würde den
Durchsatz ab einigen Tausend Ah einfrieren. An der PDO-/CBOR-Grenze wird
wieder `float` übertragen.

Ströme unterhalb von `SOC_CURRENT_DEADBAND_A` (0,1 A) werden als 0
integriert; außerdem übergibt der Daemon bei `power_state` `OFF` oder
`FAULT` den Strom 0. Damit driftet der CADC-Offset bei offenen Ausgängen
nicht über Tage in den SOC.

| Funktion | Aufgabe |
|---|---|
| `bms_soc_model_init()` | kopiert Kapazität, OCV-Tabelle und Voll-Ladekriterien |
| `bms_soc_persist_init()` | initialisiert SOC aus der mittleren Zellspannung (OCV) |
| `bms_soc_update()` | ein String: Coulomb-Zählung, Zyklen, Voll-Ladeendpunkt; Rückgabe `BMS_SOC_SYNC_FULL` bei Neusynchronisation |
| `bms_soc_ocv_from_soc()` / `bms_soc_from_ocv()` | Tabelleninterpolation |
| `bms_soc_pack_soc()` | SOC des Strings |
| `bms_soc_total_capacity_ah()` | Nennkapazität |
| `bms_soc_available_capacity_ah()` | Nennkapazität × SOC |

**Persistente Felder (`bms_pack_persist`):**

| Feld | Aufgabe |
|---|---|
| `initialized` | Zustand gültig (sonst Startwert aus OCV) |
| `version` | Formatversion (`BMS_STATE_VERSION`) |
| `soc` | SOC des Strings [%] (`double`) |
| `cycle_count` | äquivalente Vollzyklen aus Durchsatz (`double`) |
| `throughput_ah` | Summe der Strombeträge über die Zeit (`double`) |
| `full_timer_s` | Verweildauer in den Voll-Ladekriterien (`double`) |
| `full_synced` | im laufenden Ladeabschnitt bereits synchronisiert |

Parameter: `BMS_SOC_FULL_CELL_VOLTAGE_V`, `BMS_SOC_FULL_CHARGE_CURRENT_RATIO`,
`BMS_SOC_FULL_MIN_TEMP_C`, `BMS_SOC_FULL_MAX_TEMP_C`, `BMS_SOC_FULL_HOLD_S`
(Standardwerte in `common.h`, pro String in der Konfiguration überschreibbar).

### 3.4 `sim.c` – Simulation

Nur bei `SIM=1` (bzw. `BMS_WITH_SIM=1`) enthalten. Bei `SIM=0` fehlen die
Datei in `libbmscore.a` und die Deklarationen in `bms/sim.h`; `bmsd` kann
dann nicht mit `--simulate` gestartet werden.

| Funktion | Aufgabe |
|---|---|
| `bms_sim_create()` | legt Packs, Zellen, OCV-Zustand und Registerabbild an |
| `bms_sim_destroy()` | gibt alles frei |
| `bms_sim_transport()` | füllt eine `bms_afe_transport` auf die Simulation |
| `bms_sim_step()` | elektrischer Zeitschritt (Last/PV, Ströme, Bus, Balancing inkl. Leitungsspannungsabfall) |
| `bms_sim_bus_voltage()` | Busspannung wie vom IIO-ADC |
| `bms_sim_set_profile()` | dynamisches Profil mit Rauschen ein/aus |
| `bms_sim_set_load()` | mittlere Netzbuslast (positiv = entladen) |
| `bms_sim_set_fault()` | Fehlerbild erzwingen (siehe Abschnitt 9) |
| `bms_sim_true_soc()` | wahrer SOC für Tests |
| `bms_sim_pack_voltage/current()`, `bms_sim_bus()` | wahre Werte für Tests |

Die Simulation bildet auch die AFE-Register ab: Status, Alarme, Balancer,
Diagnose-Pull-up/-down und die Umrechnungsfaktoren. Dadurch läuft der
komplette Daemon-Code unverändert.

### 3.5 `ipc.c`, `command.c`, `protocol.c`

Siehe Abschnitte 2.4/2.5. `protocol.c` erzeugt die CBOR-Struktur; das Schema
ist in `docs/API.md` dokumentiert. `bms_cbor_encode_snapshot_into()` kodiert in
einen vorhandenen Puffer (kein malloc im Betrieb); reicht der Puffer nicht,
liefert sie `BMS_ERR_NOMEM` und die benötigte Größe.

### 3.6 `config.c`

| Funktion | Aufgabe |
|---|---|
| `bms_config_global_defaults()` | Standardwerte für globale Parameter |
| `bms_config_pack_defaults()` | Standardwerte für einen String |
| `bms_config_pack_calibration_identity()` | Gain = 1, Offset = 0 |
| `bms_config_validate_global()` | Bereichsprüfung der globalen Parameter |
| `bms_config_validate_pack()` | Prüfung von Schwellen, Tabellen, Registern, `afe_index` |
| `bms_config_validate_balancing()` | prüft je Pack den Balancerwiderstand gegen die Leitungswiderstände |
| `bms_config_write()` / `bms_config_read()` | Binärdatei mit Kopf und CRC32 |
| `bms_config_load_dir()` | lädt `global.bin` und `packN.bin`, prüft `afe_index` |
| `bms_config_measurement_frames()` | Basisframes pro Messsatz aus dem Scheduler-Register 0x3A (Prüfung auf 4) |
| `bms_state_read()` / `bms_state_write()` | persistenter SOC-Zustand pro String |
| `bms_config_dump_pack()` | Textausgabe für `--dump` |

### 3.7 `model.c`, `util.c`, `common.c`

`bms_model_aggregate()` berechnet die Summen im Header: Spannungen mitteln,
SOC mit der Kapazität gewichten, Ströme und Leistung addieren und fehlerhafte
Strings zählen. Spannung, SOC, Kapazität und Fehlerzähler stammen von allen
gültigen PDOs. In Strom- und Leistungssumme gehen nur Strings mit
geschlossenem Leistungspfad ein (`valid`, `AFE RUN`, `power_state` nicht
`OFF`/`FAULT`, mindestens ein MOS-Bit `CHG`/`DSG`/`PRE`); ein String in
`PROBE`/`CONFIGURE`/`DIAGNOSE`/`FAULT` oder mit offenen FETs trägt nicht bei,
auch wenn sein letzter Messwert noch im PDO steht. Dieselbe Auswahl nutzt
`bms_model_total_discharge_current()`.

`util.c` enthält CRC8 (PB7170), CRC32 (Dateien), monotone Zeit, Array-Helfer
(Min/Max/Mittel/Summe), Interpolation, sicheres Kopieren, atomares Schreiben,
`bms_mkdir_p`, `bms_float_valid` sowie die generische Bit-Formatierung.

---

## 4. `bmsd` – Batteriemanagement-Daemon

### 4.1 Aufgaben

- zyklische AFE-Auslesung über SPI und CS-Multiplexer
- AFE-Lebenszyklus (Probe, Konfiguration, Diagnose, Lauf)
- Schutzlogik, dynamische Stromgrenzen, Vorladung, MOSFET-Steuerung
- passives Balancing
- SOC-Schätzung und Persistenz
- Veröffentlichung im Shared Memory, Befehlsverarbeitung
- sicherer Zustand bei Fehlern und beim Herunterfahren

### 4.2 Aufruf

```sh
bmsd -c build/config --state-dir build/sim/state \
     --simulate --sim-profile --sim-load 30 -v
```

| Option | Bedeutung |
|---|---|
| `-c, --config DIR` | Konfigurationsverzeichnis (Standard `conf`) |
| `-s, --shm NAME` | Shared-Memory-Name (überschreibt Config) |
| `--state-dir DIR` | Verzeichnis für `packN.state` |
| `--spi DEV` | SPI-Gerät |
| `--gpio-chip DEV` | GPIO-Chip des CS-Multiplexers |
| `--iio PATH` | IIO-Rohdatei der Busspannung |
| `--lock-file FILE` | Lock-Datei (Standard `<state-dir>/bmsd.lock`) |
| `--priority N` | `SCHED_FIFO`-Priorität (Standard 20, 0 = aus) |
| `--simulate` | Hardware durch Simulation ersetzen (nur bei `SIM=1`) |
| `--sim-load A` | mittlere Netzbuslast |
| `--sim-profile` | dynamisches Last-/PV-Profil |
| `--sim-fault MODE` | `none`, `overtemp`, `cell_uv`, `cell_ov`, `wirebreak`, `wirebreak_top`, `comm`, `bus`, `mux` |
| `--cycles N` / `--once` | nach N Zyklen bzw. einem Zyklus beenden (Tests) |
| `--no-syslog`, `-v` | Logging steuern |

### 4.3 Startablauf

```mermaid
flowchart TD
    A["Optionen parsen, Logging initialisieren"] --> B["Konfiguration laden · global.bin + packN.bin"]
    B --> D["Overrides aus Kommandozeile"]
    D --> C{"gültig?"}
    C -- nein --> X["Fehler, Exit 1"]
    C -- ja --> E["state_dir anlegen"]
    E --> F["Lock-Datei flocken"]
    F --> G{"Lock frei?"}
    G -- nein --> X
    G -- ja --> H{"priority > 0?"}
    H -- ja --> I["SCHED_FIFO + mlockall"]
    H -- nein --> J
    I --> J{"--simulate?"}
    J -- ja --> K["Simulation anlegen, Transport füllen"]
    J -- nein --> L["Hardware öffnen · SPI, GPIO-CS, IIO"]
    K --> M["Shared Memory neu anlegen"]
    L --> M
    M --> N["pro Pack: Runtime, SOC-Zustand laden, PDO initialisieren"]
    N --> O["timerfd + signalfd anlegen"]
    O --> P["erste Veröffentlichung (alive=1)"]
    P --> Q["Hauptschleife"]
```

### 4.4 Hauptschleife

```mermaid
sequenceDiagram
    participant T as timerfd
    participant S as signalfd
    participant D as bmsd
    participant AFE as AFE/Simulation
    participant SHM as Shared Memory
    loop bis SIGTERM/SIGINT/SIGQUIT
        D->>T: poll()
        D->>S: poll()
        alt Signal
            S-->>D: SIGHUP → Zustände einreihen, Queue leeren
            S-->>D: anderes → Schleife beenden
        end
        T-->>D: Zyklus fällig
        D->>D: Überläufe prüfen (expirations > 1)
        D->>D: dt berechnen und begrenzen
        D->>AFE: simulation_step(dt) bzw. IIO-Bus lesen
        loop jeder String
            D->>AFE: CS wählen
            D->>D: Befehle lesen und bestätigen
            D->>AFE: AFE-FSM-Schritt
            D->>D: PDO id/cycle setzen
        end
        D->>SHM: publish() (Seqlock + Doorbell)
        D->>D: ggf. einen String zur Sicherung einreihen
    end
    D->>AFE: alle Strings sicher abschalten
    D->>SHM: alive=0 veröffentlichen
    D->>D: Queue leeren, Persistenz-Thread beenden
```

**Reihenfolge pro Zyklus (`run_cycle`):**

1. `ctx->cycle++`
2. Simulation: `bms_sim_step(dt_s)`
3. `read_bus()` – Busspannung aus Simulation oder IIO
4. `read_alert_lines()` – ALERT-Leitungen der Strings einlesen (nur im
   Hardwarebetrieb) und je String in `pdo.hw_alert_line` ablegen
5. Für jeden String: CS wählen, `handle_commands()`, `run_afe_fsm()`,
   `pdo.id`/`pdo.cycle` setzen. Schlägt die CS-Umschaltung fehl oder
   scheitert ein SPI-Transfer (Kernel-Fehler), wird sofort notabgeschaltet
   und der Daemon beendet sich mit Exit-Code 1.
6. `publish(ctx, 1)` – Header + PDOs, Doorbell
7. Persistenz: alle `persist_interval_s` genau einen String zur Sicherung
   einreihen (Round-Robin); der Persistenz-Thread schreibt ihn außerhalb
   des Echtzeitzyklus, damit ein langsames `fsync` den 125-ms-Zyklus nicht
   überzieht

### 4.5 Wichtige Variablen (`daemon_ctx`)

| Variable | Aufgabe |
|---|---|
| `global` | globale Konfiguration (Zeiten, SPI, ShMem, IIO, Grenzen) |
| `cfg[8]` | Pack-Konfiguration inkl. AFE-Registerliste |
| `pack_count` | Anzahl konfigurierter Strings |
| `shm` | Zeiger auf den Shared Memory |
| `pdo[8]` | Prozessdaten, die veröffentlicht werden |
| `persist[8]` | SOC-Zustand pro String |
| `rt[8]` | flüchtiger Laufzeitzustand (Zustände, Fehler, Zähler) |
| `soc[8]` | SOC-Modell (Kapazität, OCV-Kennlinie, Voll-Ladekriterien) |
| `transport` | AFE-Transport (Hardware oder Simulation) |
| `hw`, `sim` | darunterliegende Implementierung |
| `diag_up[8]`, `diag_down[8]` | Rohwerte der Kabelbruchdiagnose (`bms_afe_diag_raw`: SUM, VBLK, 16 Zellen) |
| `last_cmd_seq/clear_req/restart_req[8]` | zuletzt gesehene Befehlszähler |
| `cycle` | fortlaufende Zyklusnummer |
| `bus_valid`, `bus_voltage` | Ergebnis von `read_bus()` |
| `last_cycle_ms` | Zeitpunkt des letzten Zyklus für `dt` |
| `last_persist_ms`, `next_persist_pack` | Persistenz-Takt und Round-Robin-Zeiger |
| `cycle_overrun_since_ms` | Zeitpunkt des ersten Zyklus-Überlaufs (0 = keiner) |
| `persist_thread`, `persist_started` | Persistenz-Thread und Startzustand |
| `persist_mutex`, `persist_cond` | Schutz und Aufwecken der Sicherungs-Queue |
| `persist_queue[8]`, `persist_pending` | Kopien der Zustände und Bitmaske offener Aufträge |
| `persist_busy`, `persist_stop` | laufender Schreibvorgang bzw. Thread-Ende |
| `last_bus_warn_ms` | Drosselung der Bus-Warnung (60 s) |

**Laufzeitfelder (`bms_pack_runtime`, pro String):**

| Feld | Aufgabe |
|---|---|
| `afe_state`, `power_state` | aktuelle Zustände |
| `latched_faults`, `active_faults`, `warnings` | Fehlerbild |
| `desired_charge`, `desired_discharge` | Nutzerwunsch aus dem Befehlskanal |
| `mos_bits`, `mos_bits_written` | gewünschte und zuletzt geschriebene MOS-Bits |
| `balancing_mask`, `balance_mask_written` | Balancing-Auswahl und Schreibcache |
| `diag_step`, `diag_step_ms`, `diag_result` | Fortschritt/Ergebnis der Diagnose |
| `consecutive_spi_errors`, `total_spi_errors` | Fehlerzähler |
| `last_sch_cnt`, `sch_cnt_valid`, `last_sch_change_ms` | Scheduler-Timeout |
| `last_block`, `block_valid`, `block_settle_guard` | 250-ms-Blockerkennung aus `SCH_CNT >> 2` |
| `measurement_valid` | erste gültige Messung nach dem Start |
| `charge_limit_blocked` | 0-A-Ladepfad aktiv |
| `sw_oc_block_until_ms` | Sperrzeit nach Software-Überstrom (10 s) |
| `precharge_i2t`, `precharge_start_ms` | Vorlade-Integrator und Startzeit |
| `bus_invalid_since_ms` | Beginn einer ungültigen Busspannung |

### 4.6 AFE-Lebenszyklus (`run_afe_fsm`)

```mermaid
stateDiagram-v2
    [*] --> PROBE
    PROBE --> PROBE: noch nicht bereit / Fehler
    PROBE --> CONFIGURE: PWR_STATE == 3
    CONFIGURE --> CONFIGURE: Schreiben/Prüfen fehlgeschlagen
    CONFIGURE --> DIAGNOSE: Config OK, Alarme gelöscht, Watchdog an
    DIAGNOSE --> DIAGNOSE: warten (1000 ms) oder Schritt-Fehler
    DIAGNOSE --> RUN: Vergleich ohne Befund
    DIAGNOSE --> FAULT: Kabelbruch erkannt
    RUN --> FAULT: Lifecycle-Fehler, AFE-Reset, Zyklus-Überlauf, Scheduler steht
    FAULT --> PROBE: Quittierung/Neustart
    FAULT --> DISABLED: Herunterfahren
    RUN --> DISABLED: Herunterfahren
```

| Zustand | Aktion pro Zyklus |
|---|---|
| `DISABLED` | nichts (String ist abgeschaltet/beendet) |
| `PROBE` | `TOP_STATUS` lesen; `BMS_ERR_UNAVAILABLE` = Selbsttest läuft, kein Fehlerzähler; bei Erfolg `bms_afe_safe()` und weiter |
| `CONFIGURE` | alle Register schreiben, zurücklesen, Alarme löschen, Watchdog aktivieren; bei Fehler nach `max_consecutive_spi_errors` `CONFIG_ERROR` |
| `DIAGNOSE` | Schritt 0: entsperren + Pull-up setzen; nach 1000 ms Schritt 1: Pull-up lesen + Pull-down setzen; nach weiteren 1000 ms Schritt 2: Pull-down lesen, clear, vergleichen |
| `RUN` | Status lesen und auf `ALRT_STAT0.RST` prüfen, bei neuem Messsatz Messwerte lesen und umrechnen, SOC, `bms_pack_update()`, MOS/Balancing nur bei geänderten Bits schreiben |
| `FAULT` | alle 5 Zyklen `bms_afe_safe()`; PDO als ungültig/FAULT markieren |

**Reset-Erkennung statt Konfigurations-Scrubbing:** Ein AFE-Reset durch
EMV oder Brown-out setzt Schwellen, Watchdog und `MOS_SHUT_EN` auf
Defaultwerte. Der PB7170 meldet das selbst: `ALRT_STAT0[14]` (`RST`) ist
nach einem Reset gesetzt und bleibt es, bis die Software es per
Write-1-to-Clear löscht. `RUN` prüft dieses eine Bit pro Zyklus und
startet bei Befund über `reset_afe_lifecycle()` neu durch (`PROBE` →
`CONFIGURE` → `DIAGNOSE`); das Löschen der Alarme dort entfernt auch das
`RST`-Bit. Harte Verriegelungen (u. a. Überstrom, Kurzschluss, Watchdog,
externe Auslösung und `TOTAL_OC_DISCHARGE`) überleben den Reset:
`reset_afe_lifecycle()` nimmt sie als `keep_faults` mit, damit ein
EMV-Reset die Ausgänge nicht ohne Quittung wieder freigibt. Nur Fehler, die
die Neukonfiguration selbst aufhebt (`AFE_STATE_ERROR`, `CONFIG_ERROR`,
`DIAG_ERROR`, `COMM_ERROR`, `MEASUREMENT_INVALID`), werden verworfen. Ein
zyklisches Rücklesen aller Konfigurationsregister ist damit
überflüssig: Ein Reset, der die Konfiguration verlieren würde, kann nicht
unbemerkt bleiben, und das `RST`-Bit ist der vom Hersteller dafür
vorgesehene Weg (siehe `FunctionAFEInit.c`).

**MOS_TRIG nur bei Änderung:** `MOS_TRIG` ist write-only. Geschrieben wird
nur, wenn sich `mos_bits` gegenüber `mos_bits_written` unterscheidet.
`bms_clear_faults()` setzt `mos_bits_written = 0xFFFFFFFF`, sodass nach
einer Quittung oder Neukonfiguration genau einmal neu geschrieben wird –
das ist die vom Datenblatt geforderte Wiederfreigabe der MOS-Ausgänge
(z. B. nach `UV`/`OV`: Alarm löschen, FET erneut freigeben). Ein
sekündliches Rewrite bringt keinen Sicherheitsgewinn: Der Watchdog des
AFE (3 s) und `FLG_EN_SPI` sorgen dafür, dass ein gestörter AFE selbst
in den sicheren Zustand geht und den Alarm zieht.

**Ereignis-Flags zurücknehmen:** Laut Datenblatt (Abschnitt 10.8) verlässt
der PB7170 einen Schutz-Zustand nicht von selbst – die Software muss das
Ereignis-Flag in `ALRT_FLG0/1` löschen und die MOS erneut freigeben. Das
ist Teil der Schutzlogik, nicht nur eine Quittung: Ohne diese Rücknahme
bliebe eine Zell-Überspannung gesperrt, bis der Nutzer eingreift, obwohl
der AFE die Spannung längst nicht mehr meldet. `bmsd` ruft deshalb pro
Messsatz `bms_ackable_alert_flags()` auf. Die Funktion gibt nur Flags
zurück, deren Fehler selbstheilend ist (`PB7170_FLG0_AUTO_ACK`/`_FLG1_`:
Zell-Über-/Unterspannung, Pack-Über-/Unterspannung, Die-Temperatur,
Balancer- und Messereignisse) **und** nur, solange kein Live-Schutzbit in
`ALRT_STAT0/1` und kein Zell-/AUXIN-Alarm ansteht. Harte Flags –
Überstrom, Kurzschluss, Watchdog, externe Auslösung, PVDD, Zellabgleich,
AUXIN, SPI-Fehler und das Ladeverbot `FLG_LV` – werden nicht angefasst;
sie warten auf `clear`/`restart`. Nach dem Löschen wird `mos_bits_written`
auf `0xFFFFFFFF` gesetzt, damit die MOS-Ausgänge im selben Zyklus neu
angesteuert werden. `bms_afe_clear_alerts()` (Quittung/Neustart) nimmt die
Schutz-Zustandsbits in `ALRT_STAT0[5:0]` zusätzlich per Write-1-to-Clear
zurück; ohne das bliebe der AFE nach einem gelatchten Schutz-Zustand
gesperrt, obwohl die Ereignis-Flags schon gelöscht sind.

Ein Neustart oder eine Quittung durchläuft wieder `PROBE`. Dabei setzt
`reset_afe_lifecycle()` das PDO auf `valid = 0`, Strom und Fast-Strom auf 0
sowie die available-Limits auf 0 und veröffentlicht `power_state = OFF` mit
`mosfet_status = 0`. Ein neu startender String zählt deshalb nicht mit einem
eingefrorenen Messwert zum Summenstrom, bis er wieder `RUN` erreicht und
einen Leistungspfad geschlossen hat.

**Messwert-Frische:** `SCH_CNT` steht in `STATUS_MISC[14:10]`, zählt die
62,5-ms-Basisframes (0…31) und läuft nach 2 s über. Ein Messsatz umfasst
4 Basisframes (250 ms, `SCAN Period = 4`); `bms_measurement_step()` bildet
daraus den Block `SCH_CNT >> 2` (0…7). Bei einem Blockwechsel wird der
28-Register-Block gelesen; `n = (block − last_block) & 7` ist normalerweise
1 und ergibt `dt = 0,25 s · n`. Der erste Satz nach dem Start setzt nur die
Referenz und den OCV-Startwert, er wird nicht integriert. Fehlende Blöcke
vergrößern `n` und damit `dt`, sodass die Coulomb-Zählung die Lücke
korrekt überbrückt. Der Block wird erst nach erfolgreichem Lesen mit
`bms_measurement_commit()` gebucht: Schlägt der Registerzugriff fehl (CRC,
Format), bleibt derselbe Block offen und wird im nächsten Zyklus erneut
gelesen; `measurement_valid` wird dabei auf 0 gesetzt, damit das PDO den
alten Messsatz nicht weiter als frisch ausgibt. Bei 125 ms Poll-Takt wird der
Grenzstand `SCH_CNT mod 4 == 0` um eine Basisframe verschoben, damit die
Messregister sicher fertig geschrieben sind. Zwischen zwei Messsätzen laufen
Zustandsmaschine und Fehlerbewertung mit `dt = 0` weiter. Bleibt `SCH_CNT`
länger als 2 s unverändert, liefert der AFE keine neuen Werte →
`AFE_STATE_ERROR` und sicherer Zustand.

**Diagnose:** AN2022-02 schreibt je Umschaltvorgang eine Sekunde Messzeit vor
(`BMS_DIAG_SETTLE_MS`); der AFE liefert in dieser Zeit vier Messsätze, der
letzte zählt. Ausgewertet wird `DATA = Pull-down − Pull-up`:

1. `DATA[n] < −Schwelle` startet einen Bruchbereich; `Cell n` wird markiert.
2. Ab `n+1` werden Zellen so lange zum Bereich gezählt, bis eine Zelle einen
   positiven Ausschlag zeigt und die **nächste** Zelle entweder normal
   (`|DATA| < Schwelle`) oder selbst stark negativ ist. Diese Grenzzelle
   gehört nicht mehr zum Bereich (geteilte Abgriffe: ein Bruch betrifft
   immer zwei benachbarte Zellmessungen).
3. Zusätzlich gilt der oberste Abgriff als unterbrochen, wenn
   `VBLK · 2,5 mV − SUM · 1,6 mV > 100 mV` ist (`bms_afe_diag_read()` liest
   `SUM` und `VBLK` mit).

Der Ablauf ist vierstufig: Unlock + Pull-up, nach 1 s Pull-up lesen und
auf Pull-down umschalten, nach 1 s Pull-down lesen, dann loeschen und
vergleichen. Schlaegt ein Lesen fehl, bleibt die jeweilige
Diagnosekonfiguration aktiv und derselbe Schritt wird im naechsten Zyklus
wiederholt – die Konfiguration wird erst zurueckgenommen, wenn beide
Messungen gueltig vorliegen. Ein fehlgeschlagenes `clear` wiederholt nur
das Loeschen, nicht die Messung.

`diag_wire_break_delta` ist die Schwelle in Zell-LSB (100 µV); Standard
1000 = 100 mV wie in der Applikationsnote. Die Schritte sind bewusst über
mehrere Zyklen verteilt, weil der AFE pro Zyklus nur einen Messsatz liefert.

### 4.7 Lade-/Entlade-Zustandsmaschine (`bms_power_step`)

```mermaid
stateDiagram-v2
    [*] --> OFF
    OFF --> OFF: kein Wunsch
    OFF --> PRECHARGE: Wunsch, Bus fern
    OFF --> ON: Wunsch, Bus nah genug
    PRECHARGE --> PRECHARGE: Vorladen, I2t/Timeout prüfen
    PRECHARGE --> ON: Differenz Pack zu Bus ≤ delta
    PRECHARGE --> FAULT: I2t überschritten / Timeout / Bus ungültig zu lange
    ON --> ON: Richtungen einzeln freigeben
    ON --> FAULT: beide Richtungen gesperrt
    FAULT --> OFF: Quittierung
    FAULT --> FAULT: harter Fehler oder TOTAL_OC
```

| Zustand | MOS-Bits | Bedingung |
|---|---|---|
| `OFF` | 0 | kein Lade-/Entladewunsch oder alles gesperrt |
| `PRECHARGE` | `BMS_MOS_PRE` | Bus nicht bereit oder Spannungsdifferenz zu groß |
| `ON` | `CHG`/`DSG` je nach Wunsch und Sperre | Bus gültig, Differenz ≤ `precharge_delta_voltage_v` |
| `FAULT` | 0 | harter Fehler, `TOTAL_OC_DISCHARGE`, I²t oder Timeout |

Beim Übergang von `OFF`/`FAULT` wird `precharge_start_ms` gesetzt. Während
`PRECHARGE` läuft `bms_update_i2t()` mit dem gemessenen Strom; außerhalb wird
der Wert mit `precharge_decay_per_s` abgebaut.

Nur harte Fehler und `TOTAL_OC_DISCHARGE` halten die Leistungsstufe in
`FAULT`. Selbstheilende Fehler sperren nur die betroffene Richtung: Bei
Zell-Überspannung bleibt der Entladepfad offen, bei Unterspannung der
Ladepfad. Temperaturfehler sperren beide Richtungen, sind aber nicht fatal;
nach dem Abkühlen unter die Clear-Schwelle schaltet der String ohne
Quittierung wieder frei. `power_outputs_off()` setzt in allen Fällen
`power_state`, MOS-Bits, Balancing, Vorlade- und Busfelder konsistent.

**Richtungssperren** (`bms_direction_blocks`):

| Laden gesperrt durch | Entladen gesperrt durch | Beide Richtungen (nicht fatal) | Fatal (beide) |
|---|---|---|---|
| `HW_OC_CHARGE`, `SW_OC_CHARGE`, `CELL_OVER_VOLTAGE`, `PACK_OVER_VOLTAGE`, `ALRT_FLG0[12]` (`FLG_LV`) | `HW_OC_DISCHARGE`, `SW_OC_DISCHARGE`, `CELL_UNDER_VOLTAGE`, `PACK_UNDER_VOLTAGE`, `TOTAL_OC_DISCHARGE` | `PACK_OVER_TEMP`, `PACK_UNDER_TEMP`, `DIE_OVER_TEMP`, `DIE_UNDER_TEMP`, `HW_OVER_TEMP` | `HW_SHORT`, `COMM_ERROR`, `AFE_STATE_ERROR`, `DIAG_ERROR`, `CONFIG_ERROR`, `WATCHDOG`, `CHIP_SUPPLY`, `CELL_MISMATCH`, `MEASUREMENT_INVALID`, `PRECHARGE_*`, `EXTERNAL_PROTECTION`, `SYSTEM_ERROR`, `BUS_VOLTAGE_INVALID` |

`FLG_LV` („Low Voltage Prohibit Charge“) bedeutet, dass der AFE das Laden
wegen zu niedriger Zellspannung verbietet. Er wird als Warnung
`CHARGE_PROHIBIT_LV` geführt und sperrt ausschließlich den Ladepfad; das
Entladen regeln weiterhin die Unterspannungsschwellen.

### 4.8 Balancing

`bms_balancing_mask()` wählt Zellen, die

- mindestens `balancer_start_voltage` haben,
- mindestens `balancer_diff_voltage` über der niedrigsten Zelle liegen,
- innerhalb `balance_min_temp_c`…`balance_max_temp_c` liegen,
- und bei einem Stringstrom ≤ `balance_max_current_a` (Betrag).

Der Daemon schreibt die Maske nur bei Änderung oder wenn der AFE-Timer
abgelaufen ist (`BLSW_CMD == 0`), mit 40 Einheiten = 10 s. `BMS_WARN_BALANCING_ACTIVE`
wird gesetzt, solange eine Maske aktiv ist.

**Spannungskorrektur:** Balancing und Zellmessung teilen sich dieselben
Zellabgriffe. Durch den Balancer einer Zelle fließt `I = U_mess / R_bal`;
an den beiden zugehörigen Abgriffen entsteht ein Spannungsabfall. Weil
benachbarte Zellen sich einen Abgriff teilen, wird auch die Messung der
Zelle darüber und darunter beeinflusst: Der Balancer einer Zelle senkt
deren Messwert und hebt die Messwerte der beiden Nachbarn an. Nach jedem
Messwertblock werden deshalb alle Zellen, deren Balancer-Schalter laut
`BLSW_STAT` aktiv sind, gemeinsam korrigiert
(`bms_correct_balancing_cells()`); die Zellsumme wird um die Summe der
Korrekturen ergänzt. Die Korrektur wirkt vor Fehlerbewertung, SOC-Update
und Balancing-Entscheidung, damit eine balancierende Zelle nicht fälschlich
als „niedrig“ gilt und das Balancing ein- und ausschaltet.

Der Balancerwiderstand kann pro String unterschiedlich sein und steht in
der `Hardware Configuration` (`Balancer Resistor [Ohm]`). Die
Leitungswiderstände sind pro Pack und pro Abgriff verschieden und stehen als
Array mit `Cell Count + 1` Werten in `Balancer Line Resistance [Ohm]`
(Index 0 = C0/BAT−, Index *i* = Plusklemme von Zelle *i*). Alle Werte 0 =
Korrektur aus. Die Formel setzt
voraus, dass der Balancerzweig am AFE-Messpunkt abgreift; die Werte sind
dann die gemeinsamen Serienwiderstände von Leitung und Messwiderstand
(Datenblatt: R4/R7/R8/R11). Gemessen wird nach T5-08.

Die Korrektur gilt für das in der Konfiguration verwendete
Dauer-Balancing (`BLSW_PWM_DUTY = 8/8`). Bei gepulstem Balancing hängt der
Messfehler vom momentanen Tastverhältnis ab und die Formel ist nicht mehr
anwendbar.

**Sicherheitshinweis:** Die Hardwaregrenzen des AFE (`THR_OVSET`,
`THR_UVSET`) arbeiten auf dem *unkorrigierten* Messwert. Während des
Balancings ist deshalb die Softwareprüfung auf den korrigierten Wert die
maßgebliche Schranke. Eine falsch konfigurierte Korrektur kann die
OV/UV-Erkennung verschieben; die Config-Prüfung lehnt Leitungswerte ohne
Balancerwiderstand sowie unplausibel große Verhältnisse ab.

### 4.9 Lebenszyklus-Fehler und Abschaltung

`lifecycle_mask` in `bms_pack_update()`: `COMM_ERROR`, `AFE_STATE_ERROR`,
`CONFIG_ERROR`, `DIAG_ERROR`, `WATCHDOG`, `CHIP_SUPPLY`. Tritt einer auf,
liefert die Funktion `1`; der Aufrufer setzt `BMS_AFE_FAULT` und ruft
`bms_afe_safe()`.

**Gesamtentladelimit:** `max_total_discharge_current_a` wird nach dem
Stringdurchlauf eines Zyklus geprüft. `bms_model_total_discharge_current()`
bildet den Netto-Summenstrom der Strings mit geschlossenem Leistungspfad
(siehe `model.c`); ein String in `PROBE`/`CONFIGURE`/`DIAGNOSE`/`FAULT` oder
mit offenen FETs zählt nicht, auch wenn sein letzter Messwert noch im PDO
steht. Ist der Betrag größer als das konfigurierte Limit, setzt
`trip_total_discharge()` auf **allen** Strings `TOTAL_OC_DISCHARGE` (latchend),
schaltet `power_state` auf `FAULT` und sendet sofort `bms_afe_safe()` an jeden
String. Die AFEs bleiben in `RUN`; Messwerte und Anzeige laufen weiter.
Solange das Bit gesetzt ist, erzwingt `bms_power_step()` in jedem Zyklus
`FAULT` und MOS 0, damit auch ein später eintreffender Ladewunsch den
Leistungspfad nicht wieder schließt. `trip_total_discharge()` überschreibt
die available-Limits nicht; der
SW-Überstrom ist über den FET-Zustand gegated und löst beim Abklingen des
250-ms-Mittelwerts nicht zusätzlich aus. Kann ein String seinen Strom nicht
mehr messen (Kommunikationsfehler), ist die Summe unvollständig:
`bms_model_current_known()` liefert dann 0, der Header veröffentlicht
`total_current_valid = 0`, und `check_total_discharge()` bewertet das Limit
nicht (rate-limited Warnung im Log), statt eine zu kleine Summe als wahr zu
nehmen. Strings mit `power_state = OFF` gelten als bekannt (kein Strompfad,
exakt 0 A). `check_total_discharge()` bewertet
erst wieder, wenn kein String mehr `TOTAL_OC_DISCHARGE` gelatcht hat: Die
Quittung eines einzelnen Strings lässt die übrigen nicht erneut abschalten
(kein Kontaktorspiel), und erst nach der letzten Quittung wird ein weiterhin
zu hoher Summenstrom neu ausgewertet. Der Zustand steht als
`hdr.total_discharge_limit_a` / `hdr.total_discharge_tripped` im Shared Memory
und als `discharge_limit` / `discharge_tripped` im CBOR-Snapshot. `0`
deaktiviert die Prüfung.

**Zyklus-Überläufe:** Meldet der `timerfd` mehr als einen Ablauf,
merkt sich der Daemon den ersten Zeitpunkt in `cycle_overrun_since_ms`.
Überschreitet ein einzelner Zyklus `BMS_CYCLE_STALL_TIMEOUT_MS` (1500 ms)
oder bleibt der Rückstand seit dem ersten Überlauf so groß, folgt
`emergency_off()`: alle Strings sicher abschalten, `SYSTEM_ERROR` latchen,
`AFE_FAULT`. Ein einzelner später Zyklus unterhalb der Schwelle (z. B. durch
einen kurz blockierten SPI-Zugriff) löst keine Abschaltung aus; der normale
Zyklus setzt den Zeitstempel zurück. Die Schwelle liegt bewusst unter dem
AFE-Watchdog von etwa 3 s, aber deutlich über der Zykluszeit.

**Kernel-Fehler an der Hardware (GPIO/SPI/IIO):** Schlägt das Setzen der
CS-Leitungen (`gpiod_line_request_set_values()`), ein SPI-Transfer
(`ioctl()`) oder ein `pread()` auf die IIO-Busspannung fehl (Rückgabe
`BMS_ERR_IO`), wird **sofort** `emergency_off()` ausgeführt: alle Strings
werden bestmöglich gesperrt, `SYSTEM_ERROR` wird gelatcht. Anschließend
beendet sich der Daemon mit Exit-Code 1 — ohne die Gerätefiles kann er seine
Aufgabe nicht mehr erfüllen. Solche Fehler werden nicht erst nach
`max_consecutive_spi_errors` behandelt. Ein beim Start fehlendes IIO-Gerät
bleibt dagegen eine Warnung: Die Vorladung bleibt aktiv (Black-Start), der
Übergang nach ON scheitert aber; nach dem Vorlade-Timeout wird
`BUS_VOLTAGE_INVALID` gelatcht. Erst ein später fehlschlagender Zugriff
auf ein geöffnetes Gerätefile ist tödlich.

**Datenfehler (CRC/Format):** Sie entstehen durch Störungen auf der Leitung.
Jede AFE-Lesetransaktion wird bis zu dreimal wiederholt (`AFE_READ_ATTEMPTS`
in `afe.c`); Kernel-Fehler werden dabei nicht wiederholt. Erst wenn alle
Versuche scheitern, zählt der Fehler gegen `max_consecutive_spi_errors` und
führt zu `COMM_ERROR` sowie dem sicheren Zustand des betroffenen Strings.

**Fehlgeschlagene CS-Umschaltung:** Wechselt der CS-Multiplexer nicht auf den
nächsten String, bleibt der vorherige AFE ausgewählt. Der Daemon sendet für
diesen String nichts mehr, meldet, dass er nicht gesperrt werden konnte, und
beendet sich (siehe oben). Ein Safe-Kommando an der falschen Adresse
unterbleibt bewusst; das gilt auch für `emergency_off()` und das
Herunterfahren (dort nur Logmeldung).

**Signale:** `SIGTERM`, `SIGINT`, `SIGQUIT` beenden die Schleife geordnet.
`SIGHUP` speichert sofort alle Zustände und läuft weiter. Die Signale sind per
`sigprocmask` blockiert und werden über `signalfd` gelesen; dadurch gibt es
keine asynchronen Unterbrechungen der SPI-Zugriffe.

**Herunterfahren:** Alle MOS werden ausgeschaltet, die PDOs auf
`DISABLED/OFF` gesetzt und `alive=0` veröffentlicht. Danach werden alle
Zustände in die Sicherungs-Queue gegeben, der Persistenz-Thread leert sie
(`persist_flush()`) und wird beendet. Der Shutdown darf die Zykluszeit
überschreiten; Datensicherung und Safe-State haben Vorrang.

### 4.10 Persistenz

`persist_interval_s` (Standard 300 s) gibt das Intervall vor. Pro Zyklus
wird höchstens ein String (Round-Robin) zur Sicherung eingereiht. Ein
eigener Thread mit niedriger Priorität (`SCHED_OTHER`, nice 19) schreibt
die Kopie außerhalb des Echtzeitzyklus; `save_state()`/`save_states()`
blockieren daher nicht auf `fsync`. Beim Herunterfahren und bei `SIGHUP`
werden alle Strings eingereiht und die Queue vor dem Weiterlaufen bzw.
Beenden geleert (`persist_flush()`).

Der Thread wird erst gestartet, nachdem `SIGTERM`/`SIGINT`/`SIGQUIT` per
`sigprocmask` blockiert sind. Sonst könnte ein prozessgerichtetes Signal
den Persistenz-Thread statt der Hauptschleife treffen und den Daemon ohne
geordnetes Herunterfahren beenden.

Beim Start wird ein vorhandener Zustand geladen und auf Plausibilität
geprüft (SOC −0,5…100,5 %, Durchsatz und Zähler ≥ 0, `full_synced` ∈
{0,1}); sonst wird er verworfen und aus der OCV-Kennlinie neu
initialisiert. `BMS_STATE_VERSION` ist 2: Die Persistenzfelder SOC,
Durchsatz, Zyklen und Voll-Lade-Timer sind jetzt `double`. Ältere
Zustandsdateien werden verworfen und neu initialisiert.

### 4.11 Hardwarezugriff (`hw.c`)

| Funktion | Aufgabe |
|---|---|
| `bms_hw_open()` | öffnet SPI (`spidev`), setzt Modus/Bits/Takt, reserviert die CS-GPIO-Leitungen und – falls konfiguriert – die ALERT-Eingänge, merkt sich den IIO-Pfad |
| `bms_hw_close()` | schließt FDs und gibt die GPIO-Anforderung frei |
| `bms_hw_transport()` | füllt `bms_afe_transport` mit `hw_select`, `hw_afe_read`, `hw_afe_write` |
| `bms_hw_alert_lines()` | liest die ALERT-Leitungen aller Strings in eine Bitmaske (Bit gesetzt = Leitung low = Alarm); ohne konfigurierte Pins `BMS_OK` mit Maske 0 |
| `bms_hw_bus_voltage()` | liest die IIO-Rohdatei, skaliert mit Gain/Offset und prüft den Bereich; bei Lesefehler wird der FD geschlossen (Lazy-Reopen) |
| `hw_select()` | stellt die CS-Multiplexer-Leitungen auf `afe_index` des Strings; ohne MUX (`cs_pin_count == 0`) ein No-Op, bei GPIO-Fehler `BMS_ERR_IO` |
| `hw_afe_read()` | baut den Lesebefehl, führt `SPI_IOC_MESSAGE` aus und prüft CRC |
| `hw_afe_write()` | sendet einen 4-Byte-Schreibbefehl |

| Variable | Aufgabe |
|---|---|
| `spi_fd` | offener SPI-Charaktergeräte-Deskriptor |
| `bus_fd` | offener IIO-Rohwert-Deskriptor (kann −1 sein) |
| `speed_hz` | SPI-Takt aus der Konfiguration |
| `afe_index[8]`, `pack_count` | Zuordnung String → Multiplexer-Adresse |
| `cs_pin_count`, `cs_pins[8]` | GPIO-Nummern der Multiplexer-Leitungen |
| `alert_pin_count`, `alert_pins[8]` | GPIO-Offsets der ALERT-Eingänge (String 1 → Element 0) |
| `chip`, `request` | libgpiod-Chip und reservierte CS-Leitungen |
| `alert_chip`, `alert_request` | libgpiod-Chip und reservierte ALERT-Leitungen (eigener Chip möglich) |
| `iio_path` | Pfad zur Busspannungs-Rohdatei |

**ALERT-Leitungen:** Jeder String hat eine eigene ALERT-Leitung vom
AFE (Open-Collector über Optokoppler im Slave, externer 47-kΩ-Pull-up auf
3,3 V), die im Alarmfall auf low zieht – sie ist also **aktiv low** und
wird als Eingang mit Pull-up reserviert. Die Leitungen werden über
`system.gpio.alert_chip` und `system.gpio.alert_pins` konfiguriert
(Reihenfolge = String 1…N, GPIO-Offsets der Rockchip-Bank, z. B.
`GPIO3_B0` → 8). `bms_hw_alert_lines()` liefert daraus eine Bitmaske,
`read_alert_lines()` schreibt sie in `pdo.hw_alert_line`. Die Leitung
dient der schnellen Anzeige und Plausibilisierung; die Abschaltung hängt
weiterhin an den AFE-Registern, die über SPI gelesen werden.

---

## 5. `bmswebd` – Weboberfläche und HTTP-API

### 5.1 Aufgaben

- statische Dateien aus dem Webroot ausliefern
- den zuletzt veröffentlichten Snapshot als CBOR bereitstellen
- Befehle per JSON annehmen und im Befehlskanal absetzen
- Health-/Info-Endpunkte für Monitoring

### 5.2 Aufruf

| Option | Bedeutung |
|---|---|
| `-p, --port PORT` | TCP-Port (Standard 8080) |
| `-b, --bind ADDR` | IPv4-Adresse (Standard alle Interfaces) |
| `-r, --webroot DIR` | Verzeichnis mit `index.html` (Standard `web`) |
| `-s, --shm NAME` | Shared-Memory-Name |
| `-c, --config DIR` | `global.bin` für den Default-ShMem lesen |
| `--no-syslog`, `-v`, `-h` | Logging/Hilfe |

### 5.3 Threads und Datenfluss

```mermaid
flowchart LR
    SHM[("Shared Memory")]
    PUB["Publisher-Thread · wartet auf Doorbell"]
    CACHE[("2 × 8 KiB CBOR-Puffer · aktiv / inaktiv")]
    HTTP["HTTP-Threads (Ulfius)"]
    CLIENT["Browser / curl"]

    SHM -->|"bms_ipc_wait + snapshot_read"| PUB
    PUB -->|"encode in inaktiven Puffer, dann tauschen"| CACHE
    HTTP -->|"web_state_read"| CACHE
    HTTP -->|"200 / 304 / 503"| CLIENT
    HTTP -->|"POST command"| SHM
```

Es gibt **keine zyklischen Allokationen**: Der Publisher kodiert immer in den
inaktiven der beiden Puffer und tauscht danach die Indizes unter einem Mutex.
Nur wenn das Protokoll größer wird, erfolgt einmalig ein `realloc` (mit Log).
`web_state_read()` hält den Daten-Mutex, ruft den Callback auf und gibt ihn
wieder frei; Ulfius kopiert den Body, bevor der Puffer wieder frei wird.

### 5.4 Endpunkte

| Methode/Pfad | Antwort |
|---|---|
| `GET /api/v1/data` | CBOR-Snapshot, `ETag`, `X-BMS-Cycle`, `X-BMS-Age-Ms`; `304` bei unverändertem ETag; `503` wenn älter als 10 s |
| `POST /api/v1/command` | JSON `{"ok":true,"affected":N}` oder Fehlerobjekt |
| `GET /api/v1/info` | JSON mit ShMem, Packzahl, Zyklus, Alter, Uptime, CBOR-Version |
| `GET /healthz` | `ok` (200) oder `stale` (503, wenn Daten älter als 5 s) |
| sonstige GET/HEAD | statische Datei aus dem Webroot |

Details zu Feldern und Statuscodes: `docs/API.md`.

**Befehlsverarbeitung:**

```mermaid
sequenceDiagram
    participant B as Browser
    participant W as bmswebd
    participant S as Shared Memory
    participant D as bmsd
    B->>W: POST /api/v1/command (JSON)
    W->>W: web_command_parse (action, enable, pack)
    W->>S: bms_command_execute (max. 2000 ms)
    S->>D: seq++ / Zähler
    D->>S: Befehl anwenden, ack
    W-->>B: {"ok":true,"affected":N}
```

### 5.5 Wichtige Variablen (`web_state`)

| Variable | Aufgabe |
|---|---|
| `shm_name` | Name des Shared-Memory-Objekts |
| `shm` | gemappter Bereich (Lesen + Schreiben für Befehle) |
| `shm_lock` | RW-Lock; schützt Zeiger und Neumappen |
| `data_lock` | Mutex; schützt aktiven Puffer, Länge, Zyklus, Alter |
| `frame[2]`, `frame_cap[2]` | zwei feste CBOR-Puffer |
| `frame_len`, `active` | Länge und Index des aktuell gültigen Puffers |
| `cycle`, `updated_ms`, `valid` | Metadaten für ETag, Altersprüfung, `/healthz` |
| `pack_count` | Anzahl Strings aus dem letzten Snapshot |
| `thread`, `stop`, `thread_started` | Publisher-Thread |
| `started_ms` | Startzeit für `/api/v1/info` |

Der Publisher prüft alle 2 s Inode/Device von `/dev/shm/<name>`; ändern sie
sich (Neustart von `bmsd`), wird das Objekt geschlossen, der Cache geleert und
neu geöffnet.

### 5.6 Statische Dateien

`static_file_cb()` erlaubt nur `GET`/`HEAD`, lehnt `..` ab, löst den Pfad mit
`realpath` auf und prüft, dass er innerhalb des Webroots liegt. MIME-Typen
werden über die Endung bestimmt; ausgeliefert wird gestreamt (4 KiB-Blöcke),
mit `Cache-Control: no-cache` und `X-Content-Type-Options: nosniff`.
`/` wird auf `index.html` abgebildet.

### 5.7 Web-Oberfläche

Der Webroot enthält vier Dateien ohne externe Abhängigkeiten:

| Datei | Aufgabe |
|---|---|
| `index.html` | Grundgerüst, Container für Gesamt- und Pack-Ansicht |
| `app.js` | Rendering, Polling, Kommandos |
| `cbor.js` | schlanker CBOR-Decoder |
| `style.css` | responsives Layout, Farben für Zustände |

Verhalten:

- `fetchData()` ruft jede Sekunde `/api/v1/data` ab, sendet `If-None-Match`
  mit dem letzten ETag und bricht nach 4 s ab. Bei `304` wird nicht neu
  gerendert. Im Hintergrund-Tab (`document.hidden`) wird nicht gepollt.
- Die Antwort wird als CBOR dekodiert; die Anzeige nutzt dieselben Felder wie
  die API (`docs/API.md`).
- Die Gesamtansicht zeigt Summenstrom, Gesamtspannung, SOC, einen
  bipolaren Auslastungsbalken von −100…100 %, einen Balken für die
  Auslastung des konfigurierten Gesamtentladelimits (aktueller Entladestrom /
  Limit, 0…100 %, ab 90 % gelb, ab 95 % rot) und ob irgendein Pack einen
  Fehler hat. Ist die globale Auslösung aktiv, erscheint zusätzlich der
  Fehlerchip „Gesamtentladestrom-Limit ausgelöst“. Ohne konfiguriertes Limit
  zeigt der Balken „kein Limit“ und bleibt leer.
- Jedes Pack zeigt Zellspannungen (balancierende Zellen farblich markiert),
  Temperaturen (Mittelwert T1–T4), MOS-Status, Fehler, SOC und die
  prozentuale Lade-/Entladeauslastung als Balken.
- Schalter senden `POST /api/v1/command` mit `action`, `enable` und `pack`;
  während eines Kommandos sind alle Schalter gesperrt. Zusätzlich gibt es
  „Alles Ein/Aus“ und „Fehler löschen“ für alle und für einzelne Packs.

---

## 6. `bmsmonitord` – Überwachung und Verteilung

### 6.1 Aufgaben

- erkennt Anomalien und Zustandswechsel im veröffentlichten Datenbild
- schreibt Ereignisse dedupliziert nach Syslog/stdout
- verteilt jeden neuen Snapshot als CBOR an Abonnenten
- erkennt einen Neustart von `bmsd` und verbindet sich neu

### 6.2 Aufruf

| Option | Bedeutung |
|---|---|
| `-s, --shm NAME` | Shared-Memory-Name |
| `-c, --config DIR` | `global.bin` für ShMem-, Socket- und MQTT-Defaults |
| `-S, --socket PATH` | Unix-Datagram-Socket (Standard `/run/bmsmonitord.sock`) |
| `--no-socket` | Verteilung deaktivieren |
| `--stdout` | Ereignisse und Zykluszeile auf stdout |
| `--repeat MS` | Wiederholungsintervall gleicher Ereignisse (Standard 30000, gültig 0..86400000) |
| `--once` | einen Snapshot prüfen und beenden (max. 3 s auf `bmsd` warten) |
| `--no-syslog`, `-v` | Logging |

### 6.3 Ablauf

```mermaid
flowchart TD
    A["Start, Logging, Signalhandler"] --> B{"Socket gewünscht?"}
    B -- ja --> C["AF_UNIX SOCK_DGRAM binden"]
    B -- nein --> D
    C --> D["Monitor-Zustand initialisieren, CBOR-Puffer einmalig allozieren"]
    D --> E{"ShMem offen?"}
    E -- nein --> F["500 ms warten, Warnung einmal loggen"]
    F --> E
    E -- ja --> G["Inode alle 2 s prüfen"]
    G --> H["Abonnenten-Nachrichten lesen"]
    H --> I["bms_ipc_wait auf Doorbell"]
    I --> J["bms_snapshot_read"]
    J --> K["bms_monitor_check"]
    K --> L["emit_report (dedupliziert)"]
    L --> M{"neue Daten?"}
    M -- ja --> N["CBOR an alle Abonnenten senden"]
    M -- nein --> Q
    N --> Q["MQTT: service, puffern, ggf. flush"]
    Q --> O{"--once?"}
    O -- ja --> P["beenden"]
    O -- nein --> I
```

### 6.4 Prüfungen (`bms_monitor_check`)

| Prüfung | Schwere | Schlüssel |
|---|---|---|
| `hdr.alive == 0` | Fehler | `alive` |
| Zyklusnummer steht > 3 s | Fehler | `stale` |
| keine Packs | Fehler | `packs` |
| Busspannung wird ungültig / wieder gültig | Fehler / Info | `bus` |
| Busspannung dauerhaft ungültig | Warnung | `bus-invalid` |
| Anzahl fehlerhafter Packs ändert sich | Warnung / Info | `fault-count` |
| neuer Fehler / quittierter Fehler | Fehler / Info | `fault-new`, `fault-clear` |
| AFE-Zustand wechselt (FAULT) | Fehler / Info | `afe-fault`, `afe-state` |
| Leistungsstufe wechselt (FAULT) | Fehler / Info | `power-state` |
| SPI-Fehlerzähler steigt | Warnung | `spi-errors` |
| RUN ohne gültige Messwerte | Warnung | `invalid` |
| Zellspannung unplausibel (< 0,5 V / > 5 V) | Fehler | `cell-invalid` |
| Zellspreizung > 300 mV | Warnung | `cell-spread` |
| NTC unplausibel (−60…150 °C) | Fehler | `temp-invalid` |
| Temperaturspreizung > 10 K | Warnung | `temp-spread` |
| Strom außerhalb der Limits (+5 A Toleranz) | Warnung | `current-limit` |
| SOC unplausibel | Fehler | `soc` |
| `VBLK` vs. Zellsumme > 2 V | Warnung | `sum-mismatch` |

### 6.5 Deduplizierung

`should_emit()` hält bis zu 32 Schlüssel mit Zeitstempel. Ein Ereignis wird
erst nach `--repeat` erneut ausgegeben; Info-Ereignisse werden immer
ausgegeben. Das verhindert Syslog-Fluten bei anhaltenden Fehlern.

### 6.6 Abonnenten-Protokoll

1. Client bindet einen eigenen `AF_UNIX`-Datagram-Socket.
2. Client sendet ein Byte `S` an den Monitor-Socket → Aufnahme (max. 16).
3. Der Monitor sendet pro neuem Zyklus einen CBOR-Snapshot per `sendto`
   (`MSG_DONTWAIT`).
4. `U` meldet den Client wieder ab. Verschwundene Clients (`ENOENT`,
   `ECONNREFUSED`) werden automatisch entfernt; `EAGAIN` wird nur für diesen
   Zyklus übersprungen.

### 6.7 MQTT-Publisher (`mqtt.c`)

Ist `system.mqtt.enabled` gesetzt, puffert `bmsmonitord` jeden neuen Snapshot
(alle Packs eines Zyklus) in einem festen Array (`mqtt_batch_rows` Zeilen,
Standard 512). Alle `mqtt_interval_s` Sekunden (Standard 10 s) werden die
gepufferten Zyklen als JSON-Nachrichten mit **QoS 0** publiziert. Die
Verbindung bleibt offen; `bms_mqtt_service()` hält sie per PINGREQ wach und
baut sie bei Verlust nach `mqtt_reconnect_s` (Standard 5 s) automatisch neu
auf.

- Topic: `system.mqtt.topic` (Standard `bms/measurements`)
- Client-ID, Benutzername und Passwort sind konfigurierbar.
- Wiederverbindung: alle `mqtt_reconnect_s` Sekunden und sofort beim nächsten
  geplanten Senden. Ein erfolgreicher Aufbau wird geloggt.
- Puffer/Fehler: Ist beim Senden keine Verbindung herstellbar, wird der
  gesamte Puffer verworfen und die Warnung höchstens einmal pro Minute
  geloggt. Während einer kurzen Unterbrechung wird weiter gepuffert; kommt
  die Verbindung vor dem Sendezeitpunkt zustande, werden die Daten noch
  gesendet. Es gibt keinen Retry für bereits verworfene Daten.
- Kein TLS: der eingebaute Client spricht Klartext-MQTT (Port 1883). Für
  TLS/Port 8883 wäre eine TLS-Bibliothek nötig.
- Kein zyklisches `malloc`: Zeilen- und JSON-Puffer werden in
  `bms_mqtt_init()` einmalig angelegt.

JSON-Aufbau pro Nachricht (ein Zyklus, alle Packs):

```json
{"ts":1700000000123,"cycle":4711,"bus":52.10,"bus_valid":1,
 "packs":[{"id":1,"voltage":52.20,"current":-3.5,"cell_sum":52.00,
           "soc":55.0,"avail_charge":125.0,
           "avail_discharge":-125.0,"power_state":2,"afe_state":3,
           "faults":0,"warnings":0,"mos":3,"balancing":32,
           "valid":1,"cells":[3.25,...16 Werte...],
           "temps":[22.0,...4 Werte...]}]}
```

`ts` ist Unix-Zeit in Millisekunden aus dem Shared-Memory-Header. Details,
Schema und Testanleitung stehen in `docs/MQTT.md`.

### 6.8 Wichtige Variablen

| Variable | Aufgabe |
|---|---|
| `g_subs[16]`, `g_sub_count` | Abonnentenadressen |
| `g_sock`, `g_sock_path` | Verteiler-Socket |
| `g_pub_buffer`, `g_pub_capacity` | wiederverwendeter CBOR-Puffer (einmalig `malloc`/`realloc`) |
| `g_dedup[32]` | Dedup-Schlüssel mit Zeitstempel |
| `state` (`bms_monitor_state`) | letzter Zyklus, Zeitpunkt, Vorwerte pro Pack |
| `last_doorbell` | zuletzt gesehene Doorbell |
| `last_ident_check`, `dev`, `ino` | Erkennung eines neuen Shared Memory |
| `mqtt` (`bms_mqtt_writer`) | gepufferte Messzeilen, JSON-Puffer, Intervall-/Fehlerstatus |

---

## 7. `bmscli` – Terminalanzeige und Steuerung

### 7.1 Aufruf

```sh
bmscli [Optionen] <Befehl> [Argumente]
```

| Option | Bedeutung |
|---|---|
| `-s, --shm NAME` | Shared-Memory-Name |
| `-c, --config DIR` | `global.bin` für den Default-ShMem |
| `-j, --json` | JSON statt Text (auch pro Befehl) |
| `--no-color` | keine ANSI-Farben |
| `-h, --help` | Hilfe |

| Befehl | Wirkung |
|---|---|
| `status [--watch] [--interval MS]` | Übersicht + Detailblock pro String; `--watch` zeichnet neu (Standard 1000 ms, gültig 10..60000) |
| `packs` | Alias für die Statusliste (ohne Detailblock) |
| `listen [--interval MS]` | eine Zeile pro neuem Zyklus (Doorbell); `--interval` ist das Timeout des Futex-Wartens |
| `charge on\|off --pack N\|--all` | Lade-MOSFET freigeben/sperren |
| `discharge on\|off --pack N\|--all` | Entlade-MOSFET freigeben/sperren |
| `clear --pack N\|--all` | Fehler quittieren |
| `restart --pack N\|--all` | AFE neu initialisieren |
| `calib [--pack N] [--samples N] [--interval MS]` | dreipunkt-kalibrierte Strommessung; gibt den `Calibration`-Block aus (siehe [CALIBRATION.md](CALIBRATION.md)) |

`--pack` akzeptiert `3`, `#3`, `"Pack 3 - Name"`; `--all` wirkt auf alle
Strings. Aliase: `laden`/`entladen`.

### 7.2 Ausgabe

Der Kopf zeigt Zyklus, Busspannung (grün/rot je nach Gültigkeit) und die
Summenwerte. Zusätzlich steht dort das konfigurierte Gesamtentladelimit mit
aktuellem Entladestrom und prozentualer Auslastung; bei ausgelöster
Begrenzung erscheint `[ausgeloest]`. Die Tabelle enthält pro String
AFE-Zustand, Leistungsstufe, Spannung, Strom, SOC, prozentuale Auslastung von
Lade- (`%L`) und Entladegrenze (`%E`) sowie Fehler.

Der Detailblock enthält: Spannung/Strom/Leistung, SOC/Zyklen,
Kapazitäten, dynamische Grenzen mit Prozentwerten, MOSFET- und Wunschzustand,
Balancing inkl. Zellliste, Fehler/Warnungen, Zellspannungen, Zelldelta,
NTC- und Die-Temperatur, SPI-/Diagnose-Zähler, Vorlade-I²t und die
Rohregister (`HW`, `Flags`, `Status`, `Balancer`).

Auslastung: `|I| / |Limit| * 100`, aber nur wenn der Strom in Richtung des
Limits fließt; sonst 0 %. Ein unbekanntes Limit wird als `-` angezeigt.

Die JSON-Ausgabe enthält dieselben Werte inklusive `fault_list`,
`warn_list`, `charge_util` und `discharge_util`. Für die Gesamtbatterie
liefert sie zusätzlich `total_discharge_limit`, `total_discharge_current`,
`total_discharge_util` (`null` ohne Limit) und `total_discharge_tripped`.

### 7.3 Rückgabecodes

| Code | Bedeutung |
|---|---|
| 0 | Erfolg |
| 1 | `bmsd`/Shared Memory nicht erreichbar |
| 2 | Aufruffehler (unbekannter Befehl, fehlende Argumente) |
| 3 | Befehl von `bmsd` nicht bestätigt |

### 7.4 Interna

`bmscli` liest immer einen konsistenten Snapshot (`bms_snapshot_read`).
`listen` wartet per Futex auf die Doorbell. Bei `status --watch` wird das
Terminal geleert (`ESC[2J ESC[H`) und neu gezeichnet; `SIGINT`/`SIGTERM`
beenden die Schleife.

| Variable | Aufgabe |
|---|---|
| `g_stop` | Abbruchflag aus dem Signalhandler |
| `g_color` | Farbausgabe aktiv (TTY und `NO_COLOR` berücksichtigt) |
| `g_json` | JSON statt Text |
| `fault_name_arr`, `warn_name_arr` | vorab aufgelöste Bitnamen für die JSON-Ausgabe |
| `shm_name`, `shm_buf` | Name des Shared Memory aus Option oder `global.bin` |
| `action`, `pack_text`, `all_packs`, `enable_text` | geparste Befehlsargumente |
| `watch`, `interval_ms` | Anzeigemodus und Aktualisierungsintervall |

---

## 8. `bmsconfigbuilder` – Konfiguration erzeugen

### 8.1 Aufruf

| Option | Bedeutung |
|---|---|
| `-i, --input FILE` | JSON-Eingabe (Standard `bms.json`) |
| `-o, --output DIR` | Ausgabeverzeichnis (Standard `conf`) |
| `--check` | nur prüfen, nichts schreiben |
| `--dump` | wirksame Konfiguration als Text ausgeben |
| `-v, --verbose` | mehr Ausgaben |

Ergebnis: `global.bin` und `pack0.bin` … `packN-1.bin` (mit Kopf und CRC32).

### 8.2 Ablauf

```mermaid
flowchart TD
    A["bms.json laden (json-c)"] --> B["Systemabschnitt → bms_global_config"]
    B --> C["pack_defaults + packs[] → bms_pack_config je String"]
    C --> D["Werte prüfen, Register berechnen"]
    D --> E{"Fehler?"}
    E -- ja --> X["Meldung mit Feldname, Exit 1"]
    E -- nein --> F{"--check?"}
    F -- ja --> G["Prüfung OK, Exit 0"]
    F -- nein --> H["global.bin schreiben"]
    H --> I["packN.bin schreiben"]
    I --> J["Übersicht ausgeben"]
```

### 8.3 JSON-Abschnitte

| Abschnitt | Inhalt |
|---|---|
| `system` | Zykluszeit, ShMem, Pfade, SPI, GPIO-CS, IIO, Diagnose |
| `pack_defaults` | gemeinsame Vorlage für alle Strings |
| `pack_defaults.Battery Configuration` | Zellzahl, Kapazität, Innenwiderstand, Balancer, OCV-Tabelle, Stromtabelle |
| `pack_defaults.User Configuration` | Schutzschwellen, Zeitverzögerungen, MOSFET-Quellen, Alarme, Scheduler |
| `pack_defaults.Hardware Configuration` | Shunt, Stromgrenzen, Vorlade-I²t, NTC-Polynom |
| `pack_defaults.AFE Registers` | optional: rohe Registerliste statt berechneter Werte |
| `packs[]` | Name, `afe_index`, optionale Überschreibungen pro String |

Genaue Schlüssel und Bereiche: `docs/CONFIG.md`. Die datenblattbasierte
Vorlage für die EVE MB31 liegt in `config/bms_mb31.json`; der Testplan in
`docs/TESTPLAN.md` beschreibt die Inbetriebnahme.

### 8.4 Berechnete Werte

| Ziel | Formel/Quelle |
|---|---|
| `cadc_current_factor_a` | `(250 / ((Periode/62,5) * 8000)) * 1e-3 / Shunt` |
| `vadc_current_factor_a` | `200e-6 / Verstärkung / Shunt` |
| `cell_over/under_voltage_v` | aus `Cell Overvoltage/Undervoltage Set/Clear [V]` |
| `pack_over/under_voltage_v` | aus `Pack Under/Overvoltage [V]` |
| `max_charge/discharge_current_a` | aus `Max Current [A]` bzw. separaten Feldern |
| `precharge_*` | aus `Precharge Resistor I2t`, Decay, Timeout, Delta |
| `ntc_polynomial` | aus `NTC Polynom` (11 Koeffizienten) |

### 8.5 AFE-Register

`build_userconf()` erzeugt die Registerliste aus den Schutz-/Messfeldern:

| Register | Inhalt |
|---|---|
| `0x0D` | `BLSW_CTRL`: Fixed-Channel-Balancing, 8/8-Duty, UV-Stopp, OVRD-Abschaltung |
| `0x14` | `MOS_CTRL`: Lade-/Lasterkennung + PREMOS-Schutzquellen |
| `0x15` | `MOS_SHUT_EN`: Abschaltquellen für CHG/DSG |
| `0x16/0x17` | Alarmfreigaben (`ALRT_EN0/1`) aus der Liste `Alert` |
| `0x1A…0x1F` | Zell-OV/UV- und Pack-OV/UV-Schwellen |
| `0x20` | `THR_MSMTCH`: maximale Zelldifferenz |
| `0x21` | `DLY_OVUV`: Schutzverzögerungen in Messungen |
| `0x22/0x23` | Die-Temperatur-Schwellen |
| `0x24…0x2B` | AUXIN-OV/UV-Bereiche |
| `0x2C` | `THR_CD`: Lade-/Kurzschluss-/Entlade-Überstromschwellen |
| `0x2D` | `PROT_AUTO`: `CD_SIG_CFG=2`, Erkennung optional aus |
| `0x2E` | `PROT_CTRL`: `TOCD[10:7]`, `TSCD[6:3]`, `TOCC[2:0]` |
| `0x33` | `THR_3`: Ladeverbot bei niedriger Zellspannung |
| `0x36/0x37` | `CELL_EN=0xFFFF`, `AUX_EN=0x000F` (16 Zellen, 4 AUX) |
| `0x38` | `VADC_MSR`: Verstärkung und Wandlungsgeschwindigkeit |
| `0x39` | `CADC_MSR`: Periode (250 ms) und `CADC_OPTCK=6` |
| `0x3A` | `SCHEDULE`: Scan alle 4 Basisframes, alle Größen je Scan |
| `0x3B` | `SLEEP_CTRL` |
| `0x3C` | `ANA_CTRL`: PVDD-Warnungen an, DRIVE aus |
| `0x3D` | `GPIO`-Konfiguration |

`AFE Registers` im JSON überschreibt die automatisch erzeugte Liste
vollständig und wird nach Adresse sortiert.

### 8.6 Validierung

Der Builder prüft pro String und global:

- `pack_count` 1…8, `cycle_time_ms` 20…2000, `spi_mode` 0…3
- Name, Zell-/NTC-Zahl, `afe_index` 0…7, Registerzahl und -adressen
- Kapazität, Innenwiderstand, Balancer-Parameter und -Temperaturbereich
- Stromgrenzen: reduzierte Grenze ≤ Maximum
- Zell-OV > Zell-UV, Pack-OV > Pack-UV, Differenz-Fehler ≥ Differenz-Warnung
- Temperatur-Warngrenzen (low < high) und Strom-Warnauslastung 50…100 %
- Vorladeparameter, Stromskalen, Kalibrier-Gains/-Offsets
- beide Tabellen aufsteigend, OCV-Tabelle deckt 0…100 % ab
- NTC-Polynom endlich

Beim Laden in `bmsd` (`bms_config_load_dir`) kommen die Querprüfungen hinzu:
`afe_index` eindeutig, `afe_index` < 2^`cs_pin_count` und nicht mehr Packs als
CS-Adressen.

### 8.7 Wichtige Variablen

| Variable | Aufgabe |
|---|---|
| `global` | Ergebnis des `system`-Abschnitts |
| `packs`, `pack_count` | Feld der Pack-Konfigurationen (Heap, einmalig) |
| `bctx ctx` | Parserkontext: Fehlerpuffer, `failed`-Flag |
| `merged` | tiefe Kopie von `pack_defaults` mit den Werten aus `packs[i]` |
| `path` | Ausgabepfad `global.bin` bzw. `packN.bin` |
| `check`, `dump`, `verbose` | Ausgabemodus |

In `config_json.c` sammelt `append_reg()` die AFE-Register in `cfg->registers`
und prüft dabei Anzahl und Adressbereich; `fail()` setzt `ctx->failed`, sodass
alle weiteren Schritte abbrechen und eine Meldung mit Feldnamen entsteht.

---

## 9. Simulation

`bmsd --simulate` ersetzt SPI, CS-Multiplexer und IIO-ADC durch `core/src/sim.c`.
Konfiguration, Zustandsmaschinen, Shared Memory und alle Leser laufen
unverändert. Voraussetzung ist ein Build mit `SIM=1` (Host-Default); bei
`SIM=0` ist die Option nicht verfügbar.

Modelliert werden:

- 6 (konfigurierbare) parallele Strings mit eigener Zellspannung, OCV/SOC,
  Innenwiderstand und ungleicher Stromaufteilung
- Last-/PV-Profil mit Rauschen und Vorzeichenwechsel (`--sim-profile`)
- Busspannung inkl. Vorladeverhalten und Leitungswiderstand
- Zellbalancing, Alarme, Statusregister, Diagnose-Pull-up/-down
- Fehlerbilder (`--sim-fault`):

| Wert | Wirkung |
|---|---|
| `none` | Normalbetrieb |
| `overtemp` | Die-Temperatur 90 °C, passende Alarmbits |
| `cell_uv` | eine Zelle unter die UV-Schwelle |
| `cell_ov` | eine Zelle über die OV-Schwelle |
| `wirebreak` | Diagnose liefert für zwei Zellen eine große Pull-up-/Pull-down-Differenz |
| `comm` | alle SPI-Zugriffe schlagen mit Kernel-I/O-Fehler fehl → Notabschaltung, bmsd endet mit Exit-Code 1 |
| `bus` | Busspannung ungültig |
| `mux` | CS-Multiplexer fällt im Betrieb aus: die Umschaltung auf String 2 scheitert ab dem 65. Simulationsschritt, der Mux bleibt auf dem zuletzt gewählten String → Notabschaltung, bmsd endet mit Exit-Code 1 |

---

## 10. Tests und Betrieb

```sh
make WERROR=1
make test
ASAN_OPTIONS=detect_leaks=0 make test   # LeakSanitizer in dieser Umgebung aus
```

`make test` führt aus:

- C-Unit-Tests in `core/tests`, `bmsconfigbuilder/tests`, `bmswebd/tests`,
  `bmsmonitord/tests`
- Frontend-Tests mit jsdom (`tests/web`, Fixtures aus `gen_fixtures.sh`)
- Integrationstest `tests/integration/test_sim_stack.sh`: startet `bmsd`,
  `bmswebd` und `bmsmonitord` mit Simulation, prüft CBOR-API, HTTP-Status,
  Befehle, CLI-Ausgabe und den Abonnenten-Socket

Simulationsbetrieb:

```sh
build/host/bin/bmsd --simulate --sim-profile --sim-load 30 \
  -c build/config --state-dir build/sim/state \
  --shm /bmsd_sim --no-syslog -v

build/host/bin/bmscli -s /bmsd_sim status --watch
build/host/bin/bmswebd -p 8080 -s /bmsd_sim -r bmswebd/web -v
```

---

## Anhang: Funktionsindex

| Funktion | Datei | Aufgabe |
|---|---|---|
| `bms_afe_probe` | `core/src/afe.c` | AFE-Bereitschaft prüfen |
| `bms_afe_safe` | `core/src/afe.c` | Ausgänge sicher abschalten |
| `bms_afe_write_config` | `core/src/afe.c` | Register schreiben |
| `bms_afe_verify_config` | `core/src/afe.c` | Register zurücklesen |
| `bms_afe_clear_alerts` | `core/src/afe.c` | Alarme löschen |
| `bms_afe_enable_watchdog` | `core/src/afe.c` | AFE-Watchdog aktivieren |
| `bms_afe_read_status` | `core/src/afe.c` | Statusblock lesen |
| `bms_afe_read_measurements` | `core/src/afe.c` | Messblock lesen |
| `bms_afe_convert` | `core/src/afe.c` | Rohwerte umrechnen |
| `bms_afe_set_mos` | `core/src/afe.c` | MOS-Bits schreiben |
| `bms_afe_set_balancing` | `core/src/afe.c` | Balancing schreiben |
| `bms_afe_diag_*` | `core/src/afe.c` | Kabelbruchdiagnose |
| `bms_afe_ack_flags` | `core/src/afe.c` | ausgewählte `ALRT_FLG`-Bits löschen |
| `bms_evaluate_faults` | `core/src/control.c` | Fehler bewerten |
| `bms_ackable_alert_flags` | `core/src/control.c` | selbstheilende Alarme zur Rücknahme auswählen |
| `bms_compute_limits` | `core/src/control.c` | Stromlimits berechnen |
| `bms_power_step` | `core/src/control.c` | Leistungs-FSM |
| `bms_balancing_mask` | `core/src/control.c` | Balancing-Auswahl |
| `bms_pack_update` | `core/src/control.c` | Messzyklus komplett |
| `bms_clear_faults` | `core/src/control.c` | Quittierung |
| `bms_soc_update` | `core/src/soc.c` | SOC-Schritt pro String |
| `bms_soc_persist_init` | `core/src/soc.c` | SOC initialisieren |
| `bms_ipc_create/open/close` | `core/src/ipc.c` | Shared Memory |
| `bms_ipc_publish` | `core/src/ipc.c` | Seqlock + Doorbell |
| `bms_snapshot_read` | `core/src/ipc.c` | konsistenter Snapshot |
| `bms_cmd_submit/read/ack` | `core/src/ipc.c` | Befehlskanal |
| `bms_command_parse/execute` | `core/src/command.c` | Befehle |
| `bms_cbor_encode_snapshot_into` | `core/src/protocol.c` | CBOR |
| `bms_config_load_dir` | `core/src/config.c` | Konfiguration laden |
| `bms_state_read/write` | `core/src/config.c` | Persistenz |
| `bms_model_aggregate` | `core/src/model.c` | Summen im Header |
| `bms_model_total_discharge_current` | `core/src/model.c` | Netto-Entladestrom der Strings mit geschlossenem Leistungspfad |
| `bms_model_current_known` | `core/src/model.c` | 1, wenn jeder String einen bekannten Strom liefert |
| `check_total_discharge` | `bmsd/src/daemon.c` | Gesamtentladelimit prüfen |
| `trip_total_discharge` | `bmsd/src/daemon.c` | alle Strings bei Überschreitung sperren |
| `bms_sim_*` | `core/src/sim.c` | Simulation |
| `bms_hw_open/close/transport` | `bmsd/src/hw.c` | SPI, GPIO-CS, ALERT-Eingänge, IIO |
| `bms_hw_alert_lines` | `bmsd/src/hw.c` | ALERT-Leitungen als Bitmaske lesen |
| `bms_hw_bus_voltage` | `bmsd/src/hw.c` | Busspannung lesen |
| `bmsd_run` | `bmsd/src/daemon.c` | Daemon |
| `run_afe_fsm` | `bmsd/src/daemon.c` | AFE-Lebenszyklus |
| `run_cycle` | `bmsd/src/daemon.c` | ein Zyklus |
| `publish` | `bmsd/src/daemon.c` | Veröffentlichung |
| `handle_commands` | `bmsd/src/daemon.c` | Befehlskanal |
| `web_state_*` | `bmswebd/src/web_state.c` | Cache und Thread |
| `api_*_cb` | `bmswebd/src/http_api.c` | HTTP-Endpunkte |
| `static_file_cb` | `bmswebd/src/http_static.c` | statische Dateien |
| `web_command_parse` | `bmswebd/src/web_command.c` | JSON-Befehl |
| `bms_monitor_check` | `bmsmonitord/src/checks.c` | Prüfungen |
| `pub_*` | `bmsmonitord/src/main.c` | Abonnentenverteilung |
| `bms_mqtt_*` | `bmsmonitord/src/mqtt.c` | Puffer, JSON und MQTT-Publish |
| `command_mode` | `bmscli/src/main.c` | CLI-Befehle |
| `calib_mode` | `bmscli/src/main.c` | dreipunkt-kalibrierte Strommessung |
| `print_status` | `bmscli/src/main.c` | Textausgabe |
| `bms_json_load` | `bmsconfigbuilder/src/config_json.c` | JSON → Konfiguration |
| `build_userconf` | `bmsconfigbuilder/src/config_json.c` | AFE-Register erzeugen |
