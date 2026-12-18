# Konfigurationsreferenz

Die Eingabedatei ist JSON (`config/bms.json`). `bmsconfigbuilder` erzeugt
daraus die Binärdateien `global.bin` und `pack0.bin`…`packN-1.bin`.

Für die EVE MB31 (314 Ah) liegt eine datenblattbasierte Vorlage in
`config/bms_mb31.json` (Ladeschluss 3,60 V statt 3,65 V, Derating nach
Datenblatt-Tabelle 5/7). Erzeugen mit
`make config CONFIG_JSON=config/bms_mb31.json`.

Programmabläufe und interne Funktionen: [`PROGRAMS.md`](PROGRAMS.md).
Inbetriebnahme und Prüfschritte: [`TESTPLAN.md`](TESTPLAN.md).

Alle Felder unter `system` sind optional und fallen auf die in den Tabellen
genannten Defaults zurück. In den Pack-Abschnitten sind dagegen die Objekte
`Battery Configuration`, `User Configuration` und `Hardware Configuration`
Pflicht, ebenso die meisten Schlüssel darin: Der Builder bricht mit
`Schluessel '…' fehlt` ab. Die Spalte „Default“ kennzeichnet solche
Schlüssel mit **Pflicht**; die Defaults im C-Struct (`core/src/config.c`)
gelten nur, wenn die Struktur ohne JSON gefüllt wird. Nach dem Parsen wird
die vollständige Konfiguration validiert; Fehler werden mit Packnummer und
Feldname gemeldet.

## Aufbau

```json
{
  "system": { ... },
  "pack_defaults": { ... },
  "packs": [
    {"name": "String 1", "afe_index": 0},
    {"name": "String 2", "afe_index": 1}
  ]
}
```

`pack_defaults` wird rekursiv mit jedem Eintrag aus `packs` verschmolzen.
Objekte werden tief verschmolzen, alle anderen Werte ersetzt. Ein Pack kann
daher jeden Default überschreiben.

Die drei Abschnitte der alten `packN.json` (`Battery Configuration`,
`User Configuration`, `Hardware Configuration`) können unverändert übernommen
werden; sie werden unter `pack_defaults` oder direkt in einem Pack-Eintrag
platziert.

## `system`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `cycle_time_ms` | int | 125 | Zykluszeit des Daemons (20…2000) |
| `shm_name` | string | `/bmsd_v1` | Name des POSIX-Shared-Memory-Objekts |
| `state_dir` | string | `/var/lib/bmsd` | Verzeichnis für persistente Zustände |
| `monitor_socket` | string | `/run/bmsmonitord.sock` | Unix-Datagram-Socket des Monitors |
| `persist_interval_s` | int | 300 | Intervall für Zustands-Snapshots (ein String pro Zyklus, Sicherung im Hintergrund-Thread) |
| `max_consecutive_spi_errors` | int | 3 | Fehlerschwelle bis `COMM_ERROR` |
| `measurement_sum_tolerance_v` | float | 2.0 | Erlaubte Abweichung VBLK ↔ Zellsumme |
| `max_total_discharge_current_a` | float | 0.0 | Maximaler Entladestrom aller Strings zusammen (0 = aus). Überschreitet der Netto-Summenstrom diesen Wert, sperrt `bmsd` alle Strings sofort und latcht `TOTAL_OC_DISCHARGE` bis zur Quittierung. |

### `system.spi`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `device` | string | `/dev/spidev0.0` | SPI-Gerät |
| `speed_hz` | int | 1250000 | SPI-Takt |
| `mode` | int | 0 | SPI-Modus 0…3 |

### `system.gpio`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `chip` | string | `/dev/gpiochip1` | GPIO-Chip für den CS-Multiplexer |
| `cs_pins` | array[int] | `[24,25,26]` | Adressleitungen des CS-Multiplexers (max. 8; jeder `afe_index` muss eindeutig und < 2^Anzahl sein) |
| `alert_chip` | string | `/dev/gpiochip3` | GPIO-Chip der ALERT-Eingänge (darf ein anderer Chip als `chip` sein) |
| `alert_pins` | array[int] | leer (ALERT aus) | GPIO-Offsets der ALERT-Leitungen, Reihenfolge = String 1…N. Leer oder weggelassen = keine ALERT-Auswertung; sonst muss die Anzahl `pack_count` entsprechen (max. 8). Der C-Struct ist mit `[8,9,12,13,14,15,16,17]` vorbelegt, aktiviert wird die Auswertung aber erst über `alert_pin_count` |

Die ALERT-Leitungen sind **aktiv low**: Der Slave zieht sie im Alarmfall
über einen Optokoppler (Open-Collector) gegen GND, ein 47-kΩ-Widerstand
zieht sie auf 3,3 V. Der Daemon reserviert sie als Eingang mit Pull-up.
Die Offsets sind die Rockchip-Bank-Offsets des jeweiligen Chips, also
`GPIO3_B0` → 8, `GPIO3_B1` → 9, `GPIO3_B4` → 12, `GPIO3_B5` → 13,
`GPIO3_B6` → 14, `GPIO3_B7` → 15, `GPIO3_C0` → 16, `GPIO3_C1` → 17
(für `/dev/gpiochip3`). Bei einem Chip, der alle Banken in einer Nummer
zusammenfasst, sind stattdessen die globalen Nummern zu verwenden.
Die Leitung dient der Anzeige und Plausibilisierung (`hw_alert_line`,
Warnung `ALERT_LINE`); abgeschaltet wird weiterhin über die AFE-Register,
weil nur sie die Ursache benennen.

### `system.bus_adc`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `iio_path` | string | `/sys/bus/iio/devices/iio:device0/in_voltage0_raw` | Rohwert der Busspannung |
| `gain` | float | 0.02 | Rohwert → Volt |
| `offset` | float | 0.0 | Offset in Volt |
| `min_voltage` | float | 5.0 | Unterhalb gilt die Messung als ungültig |
| `max_voltage` | float | 70.0 | Oberhalb gilt die Messung als ungültig |

### `system.diagnostics`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `wire_break_delta` | int | 1000 | Rohwert-Differenz Pull-down − Pull-up in Zell-LSB (100 µV/LSB, 1000 = 100 mV). Empfehlung aus AN2022-02; kleinere Werte erhöhen die Empfindlichkeit, größere unterdrücken Rauschen. |

Die Diagnose vergleicht zusätzlich `VBLK · 2,5 mV − SUM · 1,6 mV` gegen eine
feste Schwelle von 100 mV, um einen gebrochenen obersten Abgriff zu erkennen.

### Gesamtentladelimit

`max_total_discharge_current_a` begrenzt die **Summe aller Strings**, nicht
den einzelnen String. Beispiel: Sechs Strings mit je 125 A könnten zusammen
750 A liefern; mit `"max_total_discharge_current_a": 300.0` schaltet das BMS
bei mehr als 300 A Entladestrom alle Strings ab. Maßgeblich ist der
Netto-Summenstrom der Strings mit geschlossenem Leistungspfad (Laden eines
Strings reduziert den Entladestrom eines anderen): `valid = 1`, `AFE RUN`,
`power_state` nicht `OFF`/`FAULT` und mindestens ein MOS-Bit `CHG`/`DSG`/`PRE`.
Ein String in `PROBE`/`CONFIGURE`/`DIAGNOSE`/`FAULT` oder mit offenen FETs
trägt nicht bei, auch wenn sein letzter Messwert noch im PDO steht. Die
Anzeige `total_current` in `bms_model_aggregate()` verwendet dieselbe Auswahl.
Bei Kommunikationsausfällen ist die Schutzfunktion daher nur so gut wie die
verbleibende Messkette.

Die Auslösung ist ein latchender Fehler (`TOTAL_OC_DISCHARGE`, Bit 27) auf
allen Strings. Die MOS werden sofort gesperrt; die AFEs bleiben in `RUN`,
damit die Anzeige weiterläuft. Erst eine Quittierung (`clear`) gibt die
Strings wieder frei; liegt danach erneut zu viel Last an, löst die Prüfung
sofort wieder aus. `0` deaktiviert die Funktion.

### `system.mqtt`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `enabled` | bool | false | MQTT-Publisher in `bmsmonitord` aktivieren |
| `host` | string | `127.0.0.1` | Broker-Host (IP oder Name) |
| `port` | int | 1883 | Broker-Port (Klartext-MQTT) |
| `client_id` | string | `bmsmonitord` | MQTT-Client-ID |
| `topic` | string | `bms/measurements` | PUBLISH-Topic (keine Wildcards `+`/`#`) |
| `user` / `password` | string | leer | optionale Anmeldung; `password` nur mit gesetztem `user` |
| `interval_s` | int | 10 | Sendeintervall (1…3600) |
| `timeout_ms` | int | 1000 | Verbindungs-/Sende-Timeout (100…30000) |
| `reconnect_s` | int | 5 | Wiederverbindungsversuch bei Verlust (1…3600) |
| `batch_rows` | int | 512 | Puffergröße in Zeilen (Packs × Zyklen, 16…512) |

Der Publisher nutzt MQTT 3.1.1 mit QoS 0. Die Verbindung bleibt offen; bei
Verlust wird sie alle `reconnect_s` Sekunden und sofort beim nächsten Senden
neu aufgebaut. Ist der Broker beim Senden nicht erreichbar, wird der Puffer
verworfen (kein Retry). Details und das JSON-Schema stehen in `docs/MQTT.md`.

## Pack-Abschnitte

Jeder Pack besteht aus vier Abschnitten:

- `Battery Configuration` – Zellen, Kapazität, Balancer, Kennlinien
- `User Configuration` – AFE-Schutzschwellen und Verhalten
- `Hardware Configuration` – Ströme, Shunt, Vorladeenergie, NTC-Polynom
- `Calibration` – optionale Gain-/Offset-Korrekturen

Zusätzlich auf Pack-Ebene:

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `name` | string | `String N` | Anzeigename (max. 31 Zeichen) |
| `afe_index` | int | Pack-Index | Adresse am CS-Multiplexer (0…7) |
| `AFE Registers` | object | – | Rohe AFE-Register, überschreibt `User Configuration` |

### `Battery Configuration`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `Nominal Capacity [Ah]` | float | Pflicht | Nennkapazität |
| `Internal Resistance [Ohm]` | float | Pflicht | Nenn-Innenwiderstand pro Zelle |
| `Cell Count` | int | 16 | Zellen pro String (1…16) |
| `NTC Count` | int | 4 | Genutzte NTC-Kanäle (1…4) |
| `Balancer Cell Startvoltage [V]` | float | Pflicht | Balancing erst oberhalb |
| `Balancer Cell max Deltavoltage [V]` | float | Pflicht | Balancing ab dieser Differenz |
| `Balancer Line Resistance [Ohm]` | array[Cell Count + 1] | alle 0 | Gemessene Leitungswiderstände der Zellabgriffe C0…C<Cell Count> (0…1000 Ω); pro Pack verschieden; alle 0 = Korrektur aus |
| `Balancer Min Temperature [degC]` | float | 0.0 | Untere Balancer-Grenze |
| `Balancer Max Temperature [degC]` | float | 45.0 | Obere Balancer-Grenze |
| `Balancer Max Current [A]` | float | 20.0 | Balancing nur unterhalb |
| `Cell Mismatch Warning [V]` | float | 0.150 | Warnschwelle Zellspreizung |
| `Cell Mismatch Fault [V]` | float | 0.300 | Fehlerschwelle Zellspreizung |
| `Temperature Mismatch Warning [K]` | float | 10.0 | Warnschwelle Temperaturspreizung |
| `Temperature Warning High [degC]` | float | 50.0 | Warnung, wenn die wärmste Zelle darüber liegt |
| `Temperature Warning Low [degC]` | float | 0.0 | Warnung, wenn die kälteste Zelle darunter liegt |
| `Current Warning [% of limit]` | float | 90.0 | Warnung ab dieser Auslastung des dynamischen Stromlimits (50…100) |
| `Temperature CurrentTable [dC]` | array[≤10] | Pflicht | Aufsteigende Temperaturen |
| `Max Charge CurrentTable [A]` | array[≤10] | Pflicht | Ladegrenzen je Temperatur |
| `Max Discharge CurrentTable [A]` | array[≤10] | Pflicht | Entladegrenzen (negativ) |
| `SOC OCV-Table` | array[≤11] | Pflicht | Aufsteigende SOC-Werte 0…100 (nur Startwert) |
| `Voltage OCV-Table [V]` | array[≤11] | Pflicht | Zugehörige OCV-Spannungen |
| `SOC Full Cell Voltage [V]` | float | 3.45 | Mittlere Zellspannung für den vollen Ladeendpunkt (≤ Zell-OV-Schwelle) |
| `SOC Full Charge Current [A]` | float | 0,02 × Nennkapazität | Taperstrom, unterhalb dessen ein voller Ladezustand erkannt wird |
| `SOC Full Temperature Range [degC]` | array[2] | [5.0, 45.0] | Alle NTC-Werte müssen in diesem Fenster liegen |
| `SOC Full Hold Time [s]` | float | 60.0 | Kriterien müssen so lange ununterbrochen anliegen (1…86400) |

Arrays mit weniger als 10 bzw. 11 Elementen werden mit dem letzten Wert
aufgefüllt. Die Temperatur- und SOC-Tabellen müssen streng aufsteigend sein.
Für Lade- und Entladestrom ist jeweils der ungünstigere Tabellenwert aus
kältester und wärmster Sensortemperatur maßgeblich; liegt eine der beiden
Temperaturen außerhalb der Tabelle, wird der Strom dieser Richtung 0.

`Balancer Line Resistance [Ohm]` muss dagegen **genau `Cell Count + 1`**
Werte haben: Index 0 ist der unterste Abgriff (C0/BAT−), Index *i* der
Abgriff an der Plusklemme von Zelle *i*. Benachbarte Zellen teilen sich
einen Abgriff; deshalb beeinflusst der Balancerstrom einer Zelle auch die
Messung der Zelle darüber und darunter. Der Balancerwiderstand steht in
der `Hardware Configuration` und darf pro String unterschiedlich sein. Ein
Leitungswert darf höchstens das Zehnfache des Balancerwiderstands des
jeweiligen Packs betragen.

### `User Configuration`

Die Schlüssel entsprechen der PB7170-Konfiguration. **Alle** Schlüssel dieser
Tabelle sind Pflicht, sofern nicht `AFE Registers` verwendet wird; ein
fehlender Schlüssel führt zum Abbruch mit `Schluessel '…' fehlt`.

| Schlüssel | Register / Bedeutung |
|---|---|
| `Charger Detection` | MOS_CTRL[11] |
| `Load Detection` | MOS_CTRL[2] |
| `Precharge Mosfet` | Triggerquellen für PREMOS (Liste) |
| `Charge Mosfet` | Abschaltquellen für CHG (Liste) |
| `Discharge Mosfet` | Abschaltquellen für DSG (Liste) |
| `Alert` | Alarmquellen (`ALRT_EN0/1`) |
| `Cell Overvoltage Set/Clear [V]` | `[Set, Clear]` → THR_OVSET/OVCLR |
| `Cell Undervoltage Set/Clear [V]` | `[Set, Clear]` → THR_UVSET/UVCLR |
| `Cell Low Voltage Prohibit Charge [V]` | THR_3 |
| `Pack Under/Overvoltage [V]` | `[UV, OV]` → THR_VBLKL/H |
| `Max Cell Mismatch Voltage [V]` | THR_MSMTCH |
| `Cell Overvoltage/Undervoltage protection delay [cnt]` | DLY_OVUV |
| `Die Under/Overtemperature [degC]` | `[UV, OV]` → THR_TSL/TSH |
| `AUXIN Voltage Range [V]` | 4 Paare `[UV, OV]` |
| `Charge Overcurrent [A]` | THR_CD (mit Shunt) |
| `Discharge Overcurrent [A]` | THR_CD (mit Shunt) |
| `Short Circuit Current [A]` | THR_CD (mit Shunt) |
| `Charge and Discharge Detection and Protection` | PROT_AUTO (CD-Signal-Erkennung; `false` schaltet sie ab) |
| `Discharge overcurrent protection delay time [ms]` | PROT_CTRL |
| `Charge overcurrent protection delay time [ms]` | PROT_CTRL |
| `Discharge Short protection delay time [us]` | PROT_CTRL |
| `Shunt amplification fast current` | VADC_MSR (16/20/32/40) |
| `VADC Conversion Speed` | VADC_MSR |
| `CADC Period [ms]` | CADC_MSR (62.5, 125 oder 250) |
| `Scheduler` | SCHEDULE |

`Scheduler` enthält `Enable`, `Current Measurement Period`,
`AUXIN Measurement Period`, `Die Temperature Measurement Period`,
`VPDD Measurement Period` und `SCAN Period`.

`SCAN Period` ist die Zahl der 62,5-ms-Basisframes zwischen zwei
Zellspannungs-Scans. Für `bmsd` muss sie **4** sein (250 ms); die
Konfigurationsprüfung lehnt andere Werte ab, weil die Messsatz-Erkennung
(`block = SCH_CNT >> 2`) und die Zeitbasis des SOC auf diesem Raster
aufbauen. Die Messperioden der übrigen Größen beziehen sich auf Scans:
`1` bedeutet „bei jedem Scan“ (also ebenfalls 250 ms). Der Zyklus von
`bmsd` (`cycle_time_ms`) sollte höchstens 125 ms betragen; dann gibt es
pro Block zwei Zählerstände und der Grenzstand wird um eine Frame
verschoben.

Der Beispielkonfiguration setzt alle Messperioden auf `1`: Zellspannungen,
AUXIN/NTC, Die-Temperatur, VBLK und Fast-Strom werden damit gemeinsam alle
250 ms aktualisiert. Die CADC-Stromintegration läuft mit derselben Periode
(`CADC Period [ms] = 250`, höchste Auflösung), sodass alle Werte zeitlich
zusammenpassen.

**Achtung:** Die hardware-seitigen OV/UV-Verzögerungen des AFE
(`Cell Overvoltage/Undervoltage protection delay [cnt]`) zählen
*Messungen*, nicht Millisekunden. Bei 4 Basisframes pro Messsatz entspricht
eine Zählung 250 ms; 8 Zählungen ergeben 2 s.

Die Zell-OV/UV- und Pack-OV/UV-Schwellen gehen als `THR_OVSET/OVCLR`,
`THR_UVSET/UVCLR` und `THR_VBLKH/L` an den AFE; **er** bewertet sie und
meldet das Ergebnis über `ALRT_FLG0/1` und `ALRT_STAT0/1`. `bmsd` rechnet
diese Schwellen nicht nach (siehe `PROGRAMS.md`, Abschnitt Fehlerlogik).
Zur Anzeige und für das Lade-Derating werden die Werte zusätzlich in der
Laufzeitkonfiguration gespeichert (`cell_over_voltage_v`,
`cell_over_voltage_clear_v`, `cell_under_voltage_v`,
`cell_under_voltage_clear_v`, `pack_over_voltage_v`,
`pack_under_voltage_v`); der Clear-Wert muss unter dem OV-Set-Wert bzw.
über dem UV-Set-Wert liegen und begrenzt als Obergrenze das gestufte
Lade-Derating. Eine Software-Hysterese für Pack-OV/UV gibt es nicht; die
Temperaturfehler aus den NTC-Werten fallen mit 2 K zurück.

### `Hardware Configuration`

| Feld | Typ | Default | Bedeutung |
|---|---|---|---|
| `Max Current [A]` | float | Pflicht | Maximaler Ladestrom (auch Entladestrom) |
| `Balancer Resistor [Ohm]` | float | 0.0 | Widerstand des Balancerzweigs; darf pro String unterschiedlich sein; 0 = Korrektur aus |
| `Max Charge Current [A]` | float | wie `Max Current` | optionaler separater Ladestrom |
| `Max Discharge Current [A]` | float | wie `Max Current` | optionaler separater Entladestrom |
| `Max Current reduced [A]` | float | Pflicht | Grenze, wenn nur ein Pfad aktiv ist |
| `Reduced Charge Current [A]` | float | wie reduziert | optional |
| `Reduced Discharge Current [A]` | float | wie reduziert | optional |
| `Shunt Resistance` | float | Pflicht | Shunt in Ohm |
| `Precharge Resistor I2t` | float | Pflicht | Maximales I²t in A²·s |
| `Precharge Resistor I2t Decay` | float | Pflicht | Abbau pro Sekunde |
| `Precharge Timeout [s]` | float | 30.0 | Maximale Vorladedauer |
| `Precharge Delta Voltage [V]` | float | 1.0 | Abbruchkriterium |
| `NTC Polynom` | array[11] | Pflicht | Koeffizienten 10. Ordnung; intern als `double` gespeichert und ausgewertet (float32 wäre für den führenden Koeffizienten ~6e-45 denormal) |

Daraus berechnet der Builder:

```text
CADC-Faktor [A/LSB] = (250 / ((Periode/62.5) * 8000)) * 1e-3 / Shunt
VADC-Faktor [A/LSB] = 200e-6 / Verstärkung / Shunt
```

### `Calibration`

Optionale Gain-/Offset-Korrekturen. Fehlende Werte bleiben bei Identität.
Der Ablauf für die Strommessung ist in [CALIBRATION.md](CALIBRATION.md)
beschrieben; `bmscli calib` führt die Dreipunktmessung durch und gibt den
fertigen Block aus.

| Feld | Typ |
|---|---|
| `current_gain`, `current_offset` | float |
| `fast_current_gain`, `fast_current_offset` | float |
| `pack_voltage_gain`, `pack_voltage_offset` | float |
| `cell_sum_gain`, `cell_sum_offset` | float |
| `die_temp_gain`, `die_temp_offset` | float |
| `cell_gain[16]`, `cell_offset[16]` | array[float] |
| `ntc_gain[4]`, `ntc_offset[4]` | array[float] |

## `AFE Registers` (Rohmodus)

Statt der benannten `User Configuration` können Register direkt vorgegeben
werden:

```json
"AFE Registers": {
  "0x14": 0,
  "0x15": 404,
  "0x16": 4480
}
```

- Schlüssel: `0xNN` (hex) oder Dezimal; Adressen 0x0B…0x3D
- Werte: Ganzzahlen 0…65535; größere oder negative Werte werden abgelehnt
- Die Einträge werden aufsteigend sortiert und in dieser Reihenfolge
  geschrieben und verifiziert
- `Battery Configuration` und `Hardware Configuration` werden weiterhin für
  Skalierung, SOC und Vorladung benötigt

## Dateiformat

```text
+-------------------------------+-----------------------------+
| bms_file_header (20 Byte)     | Payload (Struktur aus C)    |
| magic, version, abi, size,crc |                             |
+-------------------------------+-----------------------------+
```

- Magic: `BSMG` (global), `BSMP` (Pack), `BMST` (Zustand)
- Version: `BMS_CONFIG_VERSION` (2; neu: Clear-Schwellen für Zell-OV/UV)
- ABI: `BMS_ABI_VERSION` (3)
- CRC32 über den Payload

`bmsd` prüft alle Felder und lehnt fremde oder beschädigte Dateien ab.

## Persistente Zustände

`packN_state.bin` enthält den SOC-Zustand pro String:

- `initialized`, `version` (`BMS_STATE_VERSION` = 2)
- `soc` in %, `throughput_ah`, `cycle_count` (alle `double`)
- `full_timer_s` (`double`), `full_synced` (Erkennung des vollen Ladeendpunkts)

Der SOC wird pro String geführt; Zellzustände werden nicht mehr gespeichert.
Die `double`-Felder verhindern, dass kleine Ströme bei hohem SOC
verschwinden und der Durchsatz nach einigen Tausend Ah einfriert. Ströme
unter 0,1 A werden nicht integriert; bei `power_state` `OFF`/`FAULT`
übergibt der Daemon 0 A. Dateien werden atomar geschrieben und von einem
Thread mit niedriger Priorität außerhalb des Echtzeitzyklus gesichert.
Beim Start werden unplausible Werte verworfen und der String neu
initialisiert; Dateien mit älterer `BMS_STATE_VERSION` werden ebenfalls
verworfen.
