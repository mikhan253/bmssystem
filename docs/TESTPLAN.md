# Testplan: Software-/Hardware-Inbetriebnahme

Dieser Plan führt von der reinen Softwareprüfung bis zum Ladeversuch am
realen 6×16s-MB31-System. Ziel ist der Nachweis, dass

1. **alle AFE-Funktionen** (Messung, Schutz, MOSFETs, Balancing, Diagnose,
   Watchdog, Scheduler) auf der Zielhardware arbeiten und
2. **keine Zelle überladen wird** – weder durch eine fehlerhafte Messung noch
   durch einen fehlerhaften Ladepfad oder eine fehlerhafte Konfiguration.

Zugehörige Konfiguration: `config/bms_mb31.json` (Werte aus
`datasheets/EVE-314Ah-CB31-LiFePO4-Cell-Datasheet.pdf`, Rev. A).

---

## 1. Sicherheitsregeln

Diese Regeln gelten für **alle** Tests mit Zellen oder Zellensimulatoren.

1. **Zwei-Personen-Regel** für alle Ladeversuche (T8) und alle Arbeiten an
   einem unter Spannung stehenden String.
2. **Unabhängiger Überladeschutz** vor dem Ladegerät: Das Ladegerät muss eine
   eigene OVP haben, eingestellt auf höchstens `16 × 3,70 V = 59,2 V`, und
   eine Strombegrenzung. Diese OVP ersetzt **nicht** die BMS-Prüfung, sondern
   ist die Rückfallebene.
3. **Sicherung** in Reihe zur Batterie (passend zum erwarteten Kurzschluss-
   strom) und ein **Not-Aus** (Trennschalter/Contactor), der ohne Werkzeug
   erreichbar ist.
4. **Abort-Kriterien** – Versuch sofort beenden, wenn:
   - eine Zelle 3,65 V überschreitet (bei regulären Ladetests),
   - eine Zelle 3,80 V erreicht (absolute Zellgrenze, jeder Test),
   - eine Zelle unter 2,0 V fällt,
   - eine Temperatur 60 °C (Zelle) bzw. 80 °C (MOS/AFE) überschreitet,
   - Rauch, Geruch, Verfärbung oder ungewöhnliche Geräusche auftreten,
   - der Strom nicht innerhalb von 500 ms nach einer Schutzauslösung auf
     < 1 A fällt.
5. **Nie unbeaufsichtigt laden.** Datenlogger mitlaufen lassen.
6. Zellmessleitungen nur bei spannungsfreiem AFE stecken/trennen; Reihenfolge:
   zuerst GND/unterste Zelle, dann aufsteigend. Falsche Reihenfolge kann den
   AFE zerstören.
7. Vor dem Verbinden der Leistungskabel die Buskapazität vorladen (macht im
   Betrieb der PREMOS-Pfad; beim ersten Mal von Hand über einen Widerstand).
8. Bei Simulatoren: Spannungsquellen strombegrenzt betreiben und niemals
   mehrere isolierte Kanäle durch die Messleitungen kurzschließen.

---

## 2. Prüfmittel

| Gerät | Anforderung / Zweck |
|---|---|
| Digitalmultimeter | 5½–6½ Stellen, kalibriert; Zellspannungen (±1 mV) |
| Isoliertes Labornetzteil | 0–60 V, einstellbare Strombegrenzung, eigene OVP |
| Elektronische Last | 0–60 V, 0–200 A, dynamische Last für OCC/OCD-Tests |
| Zellensimulator | 16 isolierte Kanäle, 2,0–4,0 V, ≥ 1 A je Kanal (für Balancing) |
| Ersatz: Widerstandskette | 16 gleiche Widerstände an isolierter 54-V-Quelle; nur für Kommunikations-/Spannungstests |
| NTC-Simulator / Widerstandsdekade | 0–100 °C in 5-K-Schritten |
| Stromzange oder kalibrierter Shunt | Strommessung bis 200 A |
| Oszilloskop + Differenztastkopf | MOS-Ansteuerung, SPI, SCP-Delay |
| IR-Thermometer / Thermoelement | Zell-, MOS- und AFE-Temperatur |
| Datenlogger / PC | `bmscli --json`, Web-UI oder CBOR-Abonnent, 1–4 Hz |
| Prüfprotokoll | Abschnitt 15 |

---

## 3. Teststufen im Überblick

| Stufe | Inhalt | Hardware | Dauer |
|---|---|---|---|
| T0 | Software und Simulation auf dem Host | keine | 1–2 h |
| T1 | Hardware-Bring-up, SPI/CS/IIO, Watchdog | Zellensimulator | 2–4 h |
| T2 | Messkanäle und Kalibrierung | Zellensimulator, Last | 3–4 h |
| T3 | Schutzfunktionen (OV/UV/OC/SC/… ) | Zellensimulator, Last | 4–6 h |
| T4 | MOSFETs, Vorladung, Buslogik | Zellensimulator + Bus | 2–3 h |
| T5 | Balancing | Zellensimulator | 1–2 h |
| T6 | Kabelbruchdiagnose | Zellensimulator | 2 h |
| T7 | Systemtest mit 6 Strings | Zellensimulator | 2–3 h |
| T8 | Ladeversuch / Überladeschutz | **echte MB31-Zellen** | 1 Tag |
| T9 | Dauerlauf | echte Zellen | 72 h |

Jede Stufe wird erst begonnen, wenn die vorherige vollständig bestanden ist.
T8 ist ohne bestandene T1–T7 **nicht** zulässig.

---

## 4. Konfiguration erzeugen und prüfen

> Build-Hinweis: T0 und T1–T7 auf dem Host benötigen den Simulator, also
> `make` bzw. `make SIM=1` (Host-Default). Der Zielbuild für den Luckfox ist
> standardmäßig `SIM=0`; wer auf dem Ziel ohne Hardware testen will, baut mit
> `make MODE=target SIM=1`. Die Binärpfade sind dann `build/host/bin` bzw.
> `build/target/bin` (sonst `…-nosim/bin`).

```sh
make WERROR=1
make config CONFIG_JSON=config/bms_mb31.json
build/host/bin/bmsconfigbuilder -i config/bms_mb31.json -o build/config_mb31 --check --dump
```

Das `--dump` muss je String die folgenden Registerwerte zeigen (Sollwerte für
die MB31-Konfiguration):

| Register | Wert | Bedeutung |
|---|---|---|
| `0x0D` | `0x00BE` | Balancing: Fixed Channel, 8/8-Duty, UV-Stopp |
| `0x14` | `0x0FBC` | PREMOS-Quellen inkl. OV/UV/OCD/SCD/OCC/LV |
| `0x15` | `0x037B` | CHG-/DSG-Abschaltquellen |
| `0x16` | `0x1E07` | Alarmfreigaben 0 |
| `0x17` | `0x33C3` | Alarmfreigaben 1 (SPI, MIS, HT/LT, BUV/BOV, AUX) |
| `0x1A` | `0x1117` | Zell-OV **clear 3,500 V** (0,8 mV/LSB) |
| `0x1B` | `0x1194` | Zell-OV **set 3,600 V** |
| `0x1C` | `0x0CB2` | Zell-UV clear 2,600 V |
| `0x1D` | `0x0C35` | Zell-UV set 2,500 V |
| `0x1E` | `0x03E8` | Pack-UV 40,0 V (40 mV/LSB) |
| `0x1F` | `0x05A0` | Pack-OV 57,6 V |
| `0x20` | `0x012C` | Zelldifferenz 0,48 V (1,6 mV/LSB) |
| `0x21` | `0x0618` | OV/UV-Verzögerung 4 Messungen (1 s) |
| `0x22` | `0x0444` | Die-Temp. 70 °C |
| `0x23` | `0x056C` | Die-Temp. −10 °C |
| `0x24/26/28/2A` | `0x0AFD` | AUXIN OV 4,5 V (gerundet auf 1,6 mV/LSB) |
| `0x25/27/29/2B` | `0x0271` | AUXIN UV 1,0 V |
| `0x2C` | `0x18E6` | OCC/OCD 140 A, SCD 320 A (0,5 mΩ) |
| `0x2D` | `0x0013` | PROT_AUTO: CD-Erkennung, 2 mV |
| `0x2E` | `0x028D` | TOCD 320 ms, TSCD 4 µs, TOCC 320 ms |
| `0x33` | `0x00E0` | Ladeverbot unter 1,9968 V |
| `0x36` | `0xFFFF` | 16 Zellen aktiv |
| `0x37` | `0x000F` | AUXIN1–4 aktiv, Zelle 17 aus |
| `0x38` | `0x0002` | VADC 16×, 4096 |
| `0x39` | `0x001B` | CADC 250 ms, OPTCK 6 |
| `0x3A` | `0x5507` | Scan alle 4 Frames (250 ms), alle Größen je Scan |
| `0x3B` | `0x0010` | Wake-up per Interrupt, kein Schedule-Auto-Sleep (AFE bleibt wach) |
| `0x3C` | `0x000F` | PVDD-Warnungen an, DRIVE aus |
| `0x3D` | `0x006C` | GPIO-Konfiguration |

Abweichungen sind nur zulässig, wenn sie im Prüfprotokoll begründet werden.

**Warum 3,60 V statt 3,65 V?** Das Datenblatt nennt 3,65 V als
Ladeschlussspannung und 3,8 V als absolute Grenze. Die Konfiguration setzt
die OV-Schwelle auf 3,60 V, damit Messfehler, Kalibrierabweichungen und das
Überschwingen des Ladegeräts nicht zu einer Zellspannung über 3,65 V führen.
Die absolute Grenze von 3,8 V darf in keinem Test erreicht werden. Wer die
volle Kapazität benötigt, kann auf 3,65/3,55 V gehen – dann sind die
Messtoleranzen aus T2 zwingend einzuhalten.

---

## 5. T0 – Software und Simulation (Host)

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T0-01 | Build und Unit-Tests | `make WERROR=1 && make test` | alle Tests grün, keine Warnungen |
| T0-02 | Simulationsstack | `make sim`, `bmscli -s /bmsd_sim status` | 6 Strings RUN, plausible Werte |
| T0-03 | Fehlerbilder | `--sim-fault overtemp/cell_uv/cell_ov/wirebreak/comm/bus/mux` | jeweils passender Fehler, sicherer Zustand; `comm` und `mux` lösen die Notabschaltung aus (alle Strings `SYSTEM_ERROR`, MOS aus), bmsd endet mit Exit-Code 1 |
| T0-04 | Befehle | `bmscli charge/discharge/clear/restart` einzeln und `--all` | ACK, MOS-Zustand ändert sich, Fehler wird quittiert |
| T0-05 | Persistenz | bmsd beenden und neu starten | SOC und Zyklen bleiben erhalten |
| T0-06 | Web/API | `bmswebd`, `GET /api/v1/data`, Befehle, `/healthz` | CBOR gültig, 304 bei unverändertem ETag, Befehle wirken |
| T0-07 | Monitor | `bmsmonitord --stdout`, Abonnent | Ereignisse erscheinen, CBOR-Abonnement empfängt Zyklen |
| T0-08 | Konfiguration | `--check --dump` (Abschnitt 4) | Werte wie in der Tabelle, keine Fehler |
| T0-09 | SOC-Plausibilität | Simulationsprofil 30 min laufen lassen; zusätzlich 0,17 A bei 64 % SOC und 0,05 A bei 50 % SOC prüfen | SOC folgt der Coulomb-Zählung, Zyklen plausibel; 0,17 A werden als `double` noch aufgelöst, 0,05 A liegen in der Totzone und ändern den SOC nicht; Neusynchronisation am vollen Ladeendpunkt durch `test_soc` abgedeckt |
| T0-10 | Gesamtentladelimit | Testkonfiguration mit `max_total_discharge_current_a = 5` und `bmsd --simulate --sim-load 20`; danach Entladen freigeben | alle Strings latchen `TOTAL_OC_DISCHARGE`, MOS aus, Log „Gesamtentladestrom … ueberschreitet Limit“; nach `clear --all` wieder freigebbar |
| T0-11 | Quittieren/Neustart | Nach einem gelatchten Fehler `clear --all`, danach `restart --all` | alle Strings erreichen nach der ≥2 s dauernden Diagnose wieder `AFE RUN`; kein `Scheduler steht`/`AFE_STATE_ERROR` durch den alten Zeitstempel |
| T0-12 | Gesamtlimit bei String-Neustart | Konfiguration mit `max_total_discharge_current_a = 50`, `bmsd --simulate --sim-load 48`, alle Strings RUN/ON; danach `bmscli restart --pack 1` | kein `TOTAL_OC_DISCHARGE`, `total_discharge_tripped = false`, alle Strings erreichen wieder RUN/ON; der neu startende String zählt nicht mit eingefrorenem Strom (Integrationstest `test_sim_stack.sh`) |
| T0-13 | SW-OC nach Abschaltung | String in `FAULT` mit offenen FETs, während der 250-ms-Mittelwert noch einen Strom > Limit zeigt | kein zusätzliches `SW_OC_CHARGE`/`SW_OC_DISCHARGE`; SW-OC wird nur bei geschlossenem `CHG`/`DSG` und `power_state` nicht `OFF`/`FAULT` geprüft |
| T0-14 | Selbstheilende Fehler | im Simulator Zell-OV oberhalb der Set-Schwelle auslösen (3,648 V in `bms.json`, 3,60 V in `bms_mb31.json`), Spannung unter die Clear-Schwelle senken; danach UV und Temperatur | OV verschwindet ohne `clear` erst unter der Clear-Schwelle (3,548 V bzw. 3,50 V); der Daemon quittiert die AFE-Flags selbst, sobald kein Fehler mehr aktiv ist, und gibt CHG wieder frei; nur CHG war gesperrt, DSG blieb offen; UV sperrt nur DSG; Temperatur sperrt beide und heilt nach 2 K Abstand |
| T0-15 | Persistenz-Thread | `bmsd --simulate` mit kurzem `persist_interval_s`, danach `SIGHUP` und `SIGTERM` | Sicherung läuft ohne Zyklus-Überlauf; nach `SIGTERM` sind alle `packN_state.bin` vorhanden, Exit-Code 0, Log „Signal 15: fahre herunter“ |
| T0-16 | AFE-Reset und ALERT-Leitung | im Simulator/Labor `ALRT_STAT0.RST` setzen; ALERT-Eingang im Betrieb beobachten | `RUN` loggt „AFE meldet Reset“, löscht das Bit und durchläuft erneut PROBE→CONFIGURE→DIAGNOSE; ALERT low ohne gesetztes Alarmregister erzeugt nur die Warnung `ALERT_LINE`, `bmscli status` zeigt `ALERT low (Alarm)` |
| T0-17 | Parallele Befehle | zwei Clients setzen dasselbe Freigabefeld gegenläufig (CLI + Web/Skript), bevor ein Zyklus verarbeitet | beide Sequenzen werden vergeben und bestätigt; der Endzustand entspricht dem Vorgang mit der höchsten Sequenz; Freigabe und Sequenz können nicht gemischt werden (Unit-Tests `test_parallel_commands`, `test_command_serialization`) |
| T0-18 | Strom unbekannt | String mit `--sim-fault comm` in FAULT, ein anderer entlädt über dem Gesamtlimit | solange ein Strom unbekannt ist, kein `TOTAL_OC_DISCHARGE`; `total_current_valid = false`, Warnung „Gesamtstrom unbekannt“ höchstens 1/min; nach Wiederkehr der Kommunikation greift das Limit (Unit-Test `test_total_discharge_unknown_current`) |
| T0-19 | FAULT-Konsistenz | Kommunikationsfehler bis zur Schwelle `max_consecutive_spi_errors` | im selben Zyklus sind `afe_state`, `power_state`, `faults`, `latched_faults`, MOS und SPI-Zähler im PDO identisch zur Runtime; `mosfet_status = 0`, `valid = false` (Unit-Test `test_fault_entry_consistent`) |
| T0-20 | Messblock-Wiederholung | CRC-Fehler beim Lesen des Messblocks injizieren | derselbe Block wird im nächsten Zyklus erneut gelesen, kein Messsatz geht verloren; nach einem Lesefehler bleibt `valid = false`, der alte Wert wird nicht als frisch veröffentlicht (Unit-Tests `test_measurement_block_retry`, `test_stale_sample_not_republished`) |

---

## 6. T1 – Hardware-Bring-up ohne Zellen

Aufbau: 6 AFEs an Zellensimulatoren, Bus-ADC an Labornetzteil, Last noch
nicht angeschlossen.

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T1-01 | Sicht-/Isolationsprüfung | Platine prüfen, Widerstand der Versorgung gegen GND messen | keine Kurzschlüsse, Polarität korrekt |
| T1-02 | Ruhestrom | AFE-Versorgung mit Labornetzteil, `bmsd` gestoppt | im Measure-Mode ca. 150 µA je AFE (Datenblatt); keine Erwärmung |
| T1-03 | SPI und Selbsttest | `bmsd -c build/config -v` | 6× „PB7170 erkannt (TOP_STATUS=…, PWR_STATE=3)“, danach CONFIGURE/DIAGNOSE/RUN |
| T1-04 | CS-Multiplexer | an String *n* eine Zellspannung ändern | nur Pack *n* ändert sich; keine Buskonflikte |
| T1-05 | Register schreiben/lesen | Log auf „Konfiguration“ prüfen; `bmscli status` (Rohstatus) | Verify erfolgreich, keine SPI-Fehler |
| T1-06 | Watchdog | `kill -STOP <bmsd>`, MOS-Zustand/Strom messen, dann `-CONT` | AFE schaltet nach ca. 2,75 s die MOS ab; nach Fortsetzen Fehlerbild sichtbar |
| T1-07 | Reset-Erkennung | einen AFE kurz stromlos machen | `AFE_STATE_ERROR`/FAULT, nach Quittung Neukonfiguration |
| T1-08 | SPI-Fehler | MISO trennen (Datenfehler) bzw. SCLK/Transfer unterbrechen (Kernel-Fehler) | Datenfehler: bis zu 3 Wiederholungen je Transfer, danach Fehlerzähler/COMM_ERROR + FAULT; Kernel-Fehler: sofortige Notabschaltung, bmsd endet mit Exit-Code 1 |
| T1-09 | Busspannungs-ADC | 5/12/48/60/70/75 V an den Busklemmen (Teiler) anlegen | Anzeige entspricht Gain/Offset; < 5 V und > 70 V = ungültig |
| T1-10 | Shutdown | `SIGTERM` an bmsd | MOS aus, Zustände gespeichert, `alive=0` |
| T1-11 | CS-Umschaltung fehlgeschlagen | eine CS-Adressleitung im Betrieb unterbrechen | sofortige Notabschaltung: alle Strings gesperrt und mit `SYSTEM_ERROR` gemeldet, Log „CS-Multiplexer nicht umschaltbar“, bmsd endet mit Exit-Code 1; kein Messwert und kein MOS-/Balancing-Befehl landet bei einem anderen String |

---

## 7. T2 – Messkanäle und Kalibrierung

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T2-01 | Zellspannungen | alle 16 Kanäle auf 2,80 / 3,00 / 3,30 / 3,60 V; DMM je Kanal | Abweichung ≤ ±5 mV, keine Ausreißer, Reihenfolge korrekt |
| T2-02 | VBLK und SUM | Simulator auf 16 × 3,30 V | `voltage` und `cell_sum` ≈ 52,8 V, Differenz ≤ 0,2 %, innerhalb `measurement_sum_tolerance_v` |
| T2-03 | CADC-Strom | Last +50 A und −50 A (kalibriert) | Vorzeichen korrekt (laden +), Abweichung ≤ 1 % oder ≤ 1 A |
| T2-04 | Fast-Strom | dieselben Ströme | Vorzeichen und Betrag ≤ 2 %; bei 0 A wird 0 angezeigt |
| T2-05 | NTC | Widerstandsdekade auf −15 / 0 / 7 / 25 / 45 °C; zusätzlich Kälteserie −5 / −10 °C | Abweichung ≤ 1 K je Kanal, insbesondere im Bereich 0–15 °C der Ladestrom-Tabelle (double-Polynom, kein float32-Denormal-Effekt) |
| T2-06 | Die-Temperatur | 30 min bei Raumtemperatur stehen lassen | ±3 K zur Umgebung |
| T2-07 | Kalibrierung Spannung | Gain/Offset aus T2-01/T2-05 berechnen und im Abschnitt `Calibration` eintragen, Config neu bauen | nach Wiederholung ≤ ±2 mV bzw. ≤ 0,5 K |
| T2-08 | Scheduler | Zellwert ändern, Zeitstempel im Log | neue Werte im 250-ms-Raster, `SCH_CNT` steigt |
| T2-09 | Datenalter | bmsd anhalten | Web/CLI zeigen „veraltet“/503 nach 5–10 s |
| T2-10 | Stromkalibrierung CADC/VADC | `bmscli calib --pack N` dreimal mit Referenzmessgerät fahren (0 A, ±0,5 × Nennstrom), JSON-Block in `Calibration` übernehmen, `make config`, `bmsd` neu starten | Gain ≈ 1 ± 5 %, Offset ≤ 1 A, max. Abweichung ≤ 1 % vom Nennstrom; Vorzeichen bleiben korrekt |
| T2-11 | Kalibrierkontrolle | nach T2-10 bei ±25 %, ±50 % und ±100 % des Nennstroms BMS gegen Referenz vergleichen | Abweichung ≤ 1 % (CADC) bzw. ≤ 2 % (VADC), auch nach Vorzeichenwechsel |

---

## 8. T3 – Schutzfunktionen (AFE und Software)

Alle Tests mit Zellensimulator und strombegrenzter Quelle, damit keine echte
Zelle überladen wird.

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T3-01 | **Zell-OV** | eine simulierte Zelle von 3,55 V in 10-mV-Schritten auf 3,65 V erhöhen; DMM und BMS vergleichen; danach auf 3,50 V senken | Auslösung bei 3,648 V (AFE-Schwelle ± Toleranz), `CELL_OVER_VOLTAGE`, CHG-MOS öffnet, DSG bleibt offen; Fehler ist selbstheilend: unter 3,548 V quittiert der Daemon die AFE-Flags selbst und gibt CHG ohne `clear` wieder frei |
| T3-02 | Zell-UV | eine Zelle auf 2,50 V absenken, danach auf 2,65 V anheben | `CELL_UNDER_VOLTAGE`, DSG öffnet, CHG bleibt ggf. erlaubt; Freigabe über 2,60 V (AFE-Clear-Schwelle) ohne Quittung |
| T3-03 | Pack-OV/UV | Simulator auf 57,6 V bzw. 40,0 V | Pack-OV sperrt nur CHG, Pack-UV nur DSG; Auswertung über `THR_VBLKH/L` des AFE, kein `FAULT` |
| T3-04 | OCC/OCD | am echten String eine elektronische Last bzw. eine strombegrenzte Hochstromquelle über den Shunt anschließen und auf 140 A rampen; Sicherung verwenden | AFE-Flag und Softwarefehler bei ca. 140 A, MOS aus; Auslösung innerhalb der konfigurierten 320 ms |
| T3-05 | Kurzschluss (SCD) | Strompuls über einen kalibrierten Shunt/Pulsgenerator (kein Kurzschluss an echten Zellen); Oszilloskop an CHG/DSG | Abschaltung ≤ 4 µs nach Schwellwert; alternativ Register/Flag prüfen, wenn keine Pulsquelle verfügbar ist |
| T3-06 | Ladeverbot `FLG_LV` | Zellspannung unter `Cell Low Voltage Prohibit Charge` (1,9968 V) bringen, Ladewunsch setzen | CHG bleibt aus, DSG bleibt freigegeben, Warnung `CHARGE_PROHIBIT_LV` in CLI/Web sichtbar, **kein** `PACK_UNDER_VOLTAGE` |
| T3-07 | Die-Temperatur | AFE kontrolliert erwärmen (Heißluft, langsam) | Alarm bei 70 °C, Abschaltung, Abkühlung → kein Reset nötig |
| T3-08 | AUXIN OV/UV | NTC-Simulator außerhalb 1,0–4,5 V | AUX-Alarm, Messwert ungültig |
| T3-09 | Zelldifferenz | eine Zelle 0,30 V / 0,50 V über den anderen | Warnung ab 0,15 V (Software), Fehler `CELL_MISMATCH` erst mit dem AFE-Flag bei 0,48 V |
| T3-10 | Quittung | Fehler erzeugen, `bmscli clear --pack N` | Fehler gelöscht, Lifecycle läuft neu (PROBE→…→RUN) |
| T3-11 | Neustart | `bmscli restart --pack N` | AFE wird neu konfiguriert, Diagnose läuft erneut |
| T3-12 | Falschauslösung | alle Zellen 3,55 V bzw. 3,59 V, Balancing aktiv | **kein** OV-Fehler; ab 3,548 V wird der Ladestrom reduziert, erst > 3,648 V löst er aus |
| T3-13 | Watchdog | siehe T1-06 | MOS aus nach ca. 2,75 s |
| T3-14 | Temperatur-Warngrenzen | NTC-Simulator auf 39/40/41 °C, dann 38/37 °C; analog 6/5/4 °C | `PACK_TEMP_HIGH` ab 40 °C, bleibt bis 38 °C (Hysterese), darunter aus; `PACK_TEMP_LOW` bei 5 °C, bleibt bis 7 °C |
| T3-15 | Strom-Warngrenze | Last auf 75/80/85 % des dynamischen Limits | `CURRENT_NEAR_LIMIT` ab 80 %, bleibt bis 75 %; **keine** Abschaltung (nur Warnung) |

**Besonders zu dokumentieren:** tatsächliche Auslösespannung je String
(DMM), Zeit von Schwellwertüberschreitung bis Strom < 1 A, und ob der Fehler
selbstheilend ausklingt oder gelatcht bleibt.

---

## 9. T4 – MOSFETs, Vorladung und Buslogik

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T4-01 | Vorladung | Bus mit Kondensatorbank, `charge on` | erst PREMOS, dann CHG/DSG; Spannung steigt langsam |
| T4-02 | I²t-Grenze | Vorladung künstlich verlängern (kleiner Widerstand/große Kapazität) | Abschaltung bei `precharge_max_i2t`, Fehler `PRECHARGE_I2T` |
| T4-03 | Timeout | Vorladung blockieren | Abschaltung nach 30 s, `PRECHARGE_TIMEOUT` |
| T4-04 | Delta-Kriterium | Bus knapp unter/über Packspannung | Umschaltung erst bei ≤ 1,0 V Differenz |
| T4-05 | Bus ungültig | Bus-ADC auf 0 V / > 70 V | keine Freigabe, Warnung, nach 30 s Fehler |
| T4-06 | Einzelrichtungen | `charge off` bei laufender Entladung | nur CHG öffnet, DSG bleibt an |
| T4-07 | Body-Diode | CHG aus, Ladestrom anlegen | Strom ≤ 1 A (Rückwärtspfad gesperrt) |
| T4-08 | Alles aus | `bmscli charge off --all`, `discharge off --all` | alle MOS aus, keine Leistung |
| T4-09 | Shutdown | SIGTERM/SIGINT/SIGQUIT | MOS aus, Zustand gespeichert, kein Fehler beim Neustart |
| T4-10 | Zyklus-Überlauf | optional: bmsd künstlich blockieren | nach 3 Überläufen alle Ausgänge aus, `SYSTEM_ERROR` |

---

## 10. T5 – Balancing

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T5-01 | Auswahl | eine Zelle 30 mV über den anderen, ≥ 3,45 V | nur diese Zelle in `balancing_mask`/`BLSWEN` |
| T5-02 | Balance-Strom | Strom durch den Balance-Widerstand messen | entspricht Auslegung (Datenblatt max. 100 mA intern), keine Erwärmung über Grenzwert |
| T5-03 | UV-Stopp | balancierende Zelle auf 2,8 V absenken | AFE stoppt das Balancing |
| T5-04 | Temperatur | Zelle > 45 °C bzw. < 0 °C | Software deaktiviert Balancing |
| T5-05 | Stromsperre | Stringstrom > 20 A | Balancing aus |
| T5-06 | Timer | 10 s warten | `BLSW_CMD` wird nachgeladen, Balancing läuft weiter |
| T5-07 | Untergrenze | alle Zellen 3,40 V | kein Balancing |
| T5-08 | Spannungskorrektur | Balancerwiderstand `R_bal` bestimmen und den Leitungswiderstand jedes Zellabgriffs C0…C16 (Leitung + Messwiderstand R4/R7/R8/R11) pro Pack messen. `Balancer Resistor [Ohm]` in der `Hardware Configuration` sowie das Array `Balancer Line Resistance [Ohm]` (Cell Count + 1 Werte) eintragen, Config neu bauen. Eine Zelle balancieren und BMS-Anzeige mit DMM an dieser Zelle sowie an den beiden Nachbarzellen vergleichen | Alle drei Zellen zeigen während des Balancings dieselbe Spannung wie das DMM (±2 mV); nach dem Stoppen kein Sprung. Stimmt ein Wert nicht, den zugehörigen Abgriff nachjustieren |

---

## 11. T6 – Kabelbruchdiagnose

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T6-01 | Referenz | alles korrekt verbunden, `bmscli restart --pack N` | „Diagnose erfolgreich“, `diag_result = 0`; Dauer je Pack ca. 2 s (zweimal 1 s Settle) |
| T6-02 | Einzelfehler | nacheinander jede der 16 Messleitungen trennen | genau das betroffene Bit in `diag_result`, `DIAG_ERROR`, String bleibt in FAULT |
| T6-03 | Bereichslogik | bei jedem Trennen prüfen | nur die Zelle des gebrochenen Abgriffs wird gemeldet; die positive Gegenzelle (Endbedingung nach AN2022-02) **nicht** |
| T6-04 | Oberster Abgriff | Leitung C16 (Zelle 16 Plus) trennen | Bit 15 in `diag_result`; zusätzlich greift die Bedingung `VBLK − SUM > 100 mV` |
| T6-05 | Wiederanlauf | Leitung wieder anschließen, `clear` | Diagnose OK, RUN |
| T6-06 | Grenzfall | Leitung mit 100 Ω in Reihe (schlechter Kontakt) | wird erkannt, wenn die Differenz > 100 mV ist (`wire_break_delta = 1000`) |
| T6-07 | Fehlalarm | Diagnose 20-mal bei intakter Verkabelung wiederholen, auch unter Last | nie ein Befund; `VBLK − SUM` bleibt unter 100 mV |
| T6-08 | Schwelle | `wire_break_delta` auf 500 setzen, Config neu bauen | Grenzfall aus T6-06 wird früher erkannt, T6-07 bleibt fehlerfrei |
| T6-09 | CRC beim Pull-down | CRC-Fehler beim Lesen der Pull-down-Werte injizieren | Diagnose bleibt in Schritt 2, die Pull-down-Konfiguration bleibt aktiv und wird nicht vorzeitig gelöscht; der nächste Zyklus liest erneut, erst zwei gültige Messungen führen zu Schritt 3 (Unit-Test `test_diag_retry_after_crc`) |

---

## 12. T7 – Systemtest mit 6 Strings

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T7-01 | Summenwerte | alle Strings bestromen | `total_current`, `total_soc`, `pack_voltage` plausibel, Stromaufteilung dokumentiert |
| T7-02 | Web-UI | Browser oder `curl` | Gesamt- und Packansicht, MOSFET-Schalter, Fehler löschen, Auslastungsbalken |
| T7-03 | ETag | zweimal abrufen | zweiter Abruf 304 |
| T7-04 | Monitor | Abonnent registrieren, 10 Zyklen | 10 CBOR-Datagramme, keine Verluste |
| T7-05 | Persistenz | 6 Strings, Neustart | SOC je String erhalten |
| T7-06 | Einzelfehler | einen String OV/UV auslösen | nur dieser String sperrt die betroffene Richtung, die anderen laufen weiter, Gesamtanzeige zeigt „Packs mit Fehler: 1“; kein `FAULT` aller Strings |
| T7-07 | Bus/Precharge | alle Strings auf denselben Bus | Vorladung koordiniert, kein Überschwingen |
| T7-08 | Netzwerkverlust | Web/Monitor trennen | bmsd läuft unbeeinflusst weiter |
| T7-09 | Gesamtentladelimit | 300 A konfigurieren, Last über 300 A; Web-UI und `bmscli status` beobachten | Auslastungsbalken steigt bis 100 %, ab 90 % Warnung; bei Überschreitung alle Strings `TOTAL_OC_DISCHARGE` und MOS aus; nach Lastreduktion und `clear --all` wieder frei |

---

## 13. T8 – Ladeversuch und Überladeschutz (kritisch)

**Nur nach bestandenen T1–T7 und mit echten MB31-Zellen.** Akkus vorher auf
ca. 50–70 % SOC bringen. Ladegerät: eigene OVP ≤ 59,2 V, Strombegrenzung
z. B. 0,1C gesamt. Alle 96 Zellen mit 1 Hz loggen.

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T8-01 | Messkette unter Last | vor dem Laden DMM vs. BMS an allen Zellen | ≤ ±5 mV; bei Ladestrom zusätzlich CADC vs. Zange ≤ 1 % |
| T8-02 | Normale Ladung | CC-Phase mit 0,1C, dann CV | kein Fehler, Zellspreizung bleibt < 100 mV, Balancing arbeitet |
| T8-03 | Ladeschluss | CV bis zum BMS-Stopp | **keine Zelle > 3,65 V**; Maximum dokumentieren; CHG öffnet bei 3,60 V |
| T8-04 | Ladestopp | `bmscli charge off --all` während des Ladens | Strom innerhalb 200 ms < 1 A |
| T8-05 | Einzelzelle vorne | eine Zelle künstlich 40 mV höher (Simulator oder gezielte Vorladung) | Balancing startet, OV verhindert Überladung dieser Zelle |
| T8-06 | **Falsch überladen – Software** | Zellensimulator: eine Zelle über 3,60 V ziehen, CHG aktiv; danach auf 3,55 V senken | CHG öffnet, Strom → 0; `CELL_OVER_VOLTAGE` ist selbstheilend und verschwindet unter der Clear-Schwelle, ohne dass die übrigen Pfade abgeschaltet werden. `bmsd` nimmt das AFE-Flag automatisch zurück, sobald der Live-Status (`ALRT_STAT0/1`, OV-/UV-Zellregister) keinen Alarm mehr meldet |
| T8-06b | **Falsch entladen – Software** | eine Zelle unter 2,50 V absenken, DSG aktiv; danach auf 2,65 V anheben | DSG öffnet, CHG bleibt frei; Freigabe über 2,60 V ohne Quittung |
| T8-07 | **Falsch überladen – AFE** | Software pausieren (`SIGSTOP`) und Zelle über 3,60 V ziehen | AFE öffnet CHG selbstständig (Hardwareweg), zusätzlich Watchdog nach 2,75 s |
| T8-08 | **Falsch überladen – Ladegerät** | Ladegerät auf 60 V stellen, Strom auf 5 A begrenzen, Pack bei hohem SOC | BMS stoppt bei 57,6 V/3,60 V; **keine Zelle > 3,65 V**; Ladegerät-OVP bleibt ungenutzt |
| T8-09 | Ladestrom-Unterbrechung | Sicherung/Stecker trennen | kein Fehler, Neustart sauber |
| T8-10 | Temperatur-Derating | NTC-Simulator auf 5/0/60 °C | Ladestrom sinkt gemäß Tabelle (37,7/15,7/0 A), keine Ladung bei 60 °C |
| T8-11 | Kommunikationsverlust | Netzwerk/Web trennen, bmsd läuft weiter | Laden unbeeinflusst; nur Anzeige fehlt |
| T8-12 | Neustart im Fehlerfall | harten Fehler (z. B. `COMM_ERROR`) auslösen, bmsd neu starten | harter Fehler bleibt bis zur Quittung; ein OV/UV-Fehler heilt dagegen nach dem Neustart aus, sobald die Spannung wieder im Fenster liegt |
| T8-13 | Ladung mit allen 6 Strings | vollständiger Ladevorgang | alle 96 Zellen ≤ 3,65 V, Spreizung dokumentiert, keine Fehlauslösung |
| T8-14 | Derating bei gemischten Sensoren | ein NTC auf 57 °C, Rest 25 °C; danach ein NTC auf −15 °C, Rest 25 °C | Ladestrom 125 A bzw. 0 A, Entladestrom 125 A bzw. 125 A; `DERATING_TEMPERATURE` gesetzt. Die Tabellenwerte (157 A) werden durch `Max Current` (125 A) begrenzt; die Tabelle ist eine Stufenfunktion ohne Interpolation |
| T8-15 | Ladepfad bei 0-A-Limit | NTC auf −15 °C, Laden und Entladen freigeben; danach Ladestrom aufzwingen | CHG bleibt aus, DSG bleibt EIN, `available_charge_current` = 0, kein Fehler; solange CHG offen ist, löst das SW-OC-Gating nicht aus |
| T8-16 | Entladepfad bei 0-A-Limit | NTC auf 60 °C, Laden und Entladen freigeben; danach Entladestrom aufzwingen | DSG bleibt aus, `available_discharge_current` = −0.0 A, kein Fehler; solange DSG offen ist, löst das SW-OC-Gating nicht aus |

**Abnahmekriterien für T8:**

- Keine Zelle überschreitet im Normalbetrieb 3,60 V (Messwert BMS und DMM).
- Keine Zelle erreicht 3,65 V; die absolute Grenze 3,80 V wird nie erreicht.
- Nach jeder OV-Auslösung fließt innerhalb von 200 ms weniger als 1 A.
- Nach einer OV-Auslösung fällt die Zellspannung unter die Clear-Schwelle
  3,548 V; der Fehler verschwindet dann ohne `clear` (selbstheilend). Erst
  wenn die Überspannung anhält, bleibt er aktiv.
- Der Test wird wiederholt, wenn eine Zelle außerhalb der Toleranz liegt oder
  die Auslösung nicht eindeutig einem String zugeordnet werden kann.

---

## 14. T9 – Dauerlauf

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T9-01 | 72-h-Dauerlauf | System mit Profil laden/entladen, 1 Hz loggen | keine unerwarteten Fehler, keine Watchdog-Resets |
| T9-02 | Speicher/CPU | `ps`/`top` über 72 h | RSS konstant, CPU-Last stabil, kein Wachstum |
| T9-03 | SPI-Qualität | Fehlerzähler prüfen | 0 dauerhafte Fehler; gelegentliche Retries dokumentiert |
| T9-04 | SOC-Drift | Anfangs-/End-SOC mit Coulombsumme vergleichen | Drift < 3 % über den Test |
| T9-05 | Persistenz | täglich Neustart | SOC bleibt plausibel |

---

## 15. Abnahmekriterien (Gesamtsystem)

1. Alle Tests aus T0–T7 bestanden und protokolliert.
2. T8 bestanden, inklusive der drei Fehlerfälle (Software, AFE, Ladegerät).
3. Kein Test hat eine Zelle über 3,65 V gebracht (außer dem bewusst
   begrenzten Fehlerfall T8-08, der ≤ 3,65 V bleiben muss).
4. Alle AFE-Funktionen aus der Matrix (Abschnitt 16) sind nachgewiesen.
5. Konfiguration und erzeugte Register stimmen mit Abschnitt 4 überein.
6. Die Messunsicherheit ist dokumentiert und die Kalibrierung eingetragen.

---

## 16. AFE-Funktionsabdeckung

| AFE-Funktion | Nachweis |
|---|---|
| Power-On-Selbsttest, `PWR_STATE` | T1-03 |
| SPI-Framing, CRC8, Blocklesen | T1-03, T1-08, T0-01 |
| CS-Multiplexer / Adressierung | T1-04, T1-11 |
| Register schreiben und zurücklesen | T1-05, Abschnitt 4 |
| Zellspannungen 1–16 (100 µV) | T2-01 |
| `SUM` und `VBLK` (1,6/2,5 mV) | T2-02 |
| CADC-Strom (250 ms) | T2-03 |
| Fast-Strom (VADC) | T2-04 |
| AUXIN1–4 / NTC | T2-05 |
| Die-Temperatur | T2-06 |
| Scheduler, `SCH_CNT`, 250-ms-Raster | T2-08 |
| Zell-OV/UV-Alarme und CHG/DSG-Abschaltung | T3-01, T3-02 |
| Pack-OV/UV | T3-03 |
| OCC/OCD | T3-04 |
| SCD (Kurzschluss) | T3-05 |
| Ladeverbot bei Tiefentladung | T3-06 |
| Die-Temperatur-Alarm | T3-07 |
| AUXIN-Alarme | T3-08 |
| Zelldifferenz-Alarm | T3-09 |
| Watchdog | T1-06, T3-13 |
| Reset-Erkennung | T1-07 |
| `MOS_TRIG` (PRE/CHG/DSG) | T4-01, T4-06, T4-08 |
| Balancing (`BLSWEN`, `BLSW_CMD`, Modus) | T5-01 … T5-07 |
| Kabelbruchdiagnose (Pull-up/Pull-down) | T6-01 … T6-05 |
| Alarm-/Statusregister | T3-01 … T3-09, `bmscli status` |
| SPI-CRC-Alarm | T1-08 |
| Sleep/Wake | optional, derzeit nicht aktiviert (`SLEEP_CTRL = 0x0010`) |

---

## 17. T10 – MQTT-Publisher

| ID | Ziel | Vorgehen | Erwartung |
|---|---|---|---|
| T10-01 | Aktivierung | `system.mqtt.enabled = true`, Broker erreichbar, `bmsmonitord -c build/config -v` starten | Log „MQTT-Publisher aktiv …“; `mosquitto_sub -t bms/measurements -v` empfängt Nachrichten |
| T10-02 | Datenvollständigkeit | einen Zyklus mitschneiden | JSON enthält `ts`, `cycle`, `bus`, pro Pack `id`, `voltage`, `current`, `soc`, 16 `cells` und 4 `temps` |
| T10-03 | Paketrate | 10 s mitschneiden | ca. 80 Nachrichten (bei 125 ms Zyklus), jede mit allen 6 Packs |
| T10-04 | Broker weg | Broker stoppen, 30 s warten, Broker wieder starten | Warnung max. 1×/min; nach `reconnect_s` erscheint „MQTT: verbunden …“, Publish läuft wieder; bereits verworfene Batches werden nicht nachgeliefert |
| T10-05 | Zugangsdaten | falsches `user`/`password` | CONNACK-Fehler, Puffer verworfen, keine Nachrichten |
| T10-06 | Puffergrenze | `batch_rows` klein (z. B. 32) | früherer Versand, keine Speicherfehler, keine Duplikate |
| T10-07 | Balancing-Korrektur | Balancing aktiv, Zellen über MQTT und Web vergleichen | identische (korrigierte) Werte |
| T10-08 | Verbindungsabbruch | Broker-Verbindung im Betrieb trennen, 20 s warten | spätestens beim nächsten Publish/PING wird der Verlust erkannt; nach `reconnect_s` steht die Verbindung wieder, Log „MQTT: verbunden …“ |
| T10-09 | Namensauflösung hängt | unauflösbaren Broker-Host mit kurzem `timeout_ms` konfigurieren | nach dem Timeout Log „MQTT: Namensaufloesung für … abgebrochen“; `bmsmonitord` und die übrigen Abonnenten laufen weiter, kein Hänger der Hauptschleife |

QoS 0: Es gibt keine Zustellbestätigung. Bei Verbindungs- oder Sendefehlern
wird der Puffer verworfen; das ist beabsichtigt und kein Testfehler.

---

## 18. Prüfprotokoll (Vorlage)

```text
Datum:            Prüfer:
System/Serien-Nr.:            Softwarestand (git):
Konfiguration:    config/bms_mb31.json   Checksumme:
Umgebung:         Temperatur:        Luftfeuchte:

Test-ID | bestanden (j/n) | Messwert/Ist | Bemerkung
--------|----------------|--------------|------------------------------
T1-03   |                |              |
T2-01   | Kanal 1..16:   |              |
T3-01   | Auslösung bei: |              |
T8-03   | max. Zelle:    |              |
...

Abweichungen/Beobachtungen:

Unterschrift:
```

---

## 19. Kurzcheck vor jedem Ladeversuch

- [ ] Konfiguration entspricht Abschnitt 4 (`--dump` verglichen)
- [ ] Alle 6 Strings in `RUN`, Diagnose erfolgreich
- [ ] Keine Fehler/Warnungen außer ggf. `BALANCING_ACTIVE`
- [ ] Zellspannungen aller 96 Zellen mit DMM stichprobenartig geprüft
- [ ] Ladegerät-OVP ≤ 59,2 V und Strombegrenzung eingestellt
- [ ] Not-Aus erreichbar, Sicherung gesteckt
- [ ] Datenlogger läuft und zeichnet alle Zellen auf
- [ ] Zweite Person anwesend
- [ ] Abort-Kriterien bekannt
