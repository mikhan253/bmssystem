# pv_batterysystem

Batteriemanagementsystem für **6 parallele LiFePO₄-Strings mit je 16 Zellen**.
Jeder String besitzt ein eigenes PB7170-HW-BMS, das über SPI mit einem
CS-Multiplexer adressiert wird. Die Software läuft auf einem **Luckfox Pico
(RV1103)** mit Buildroot; auf dem Entwicklungsrechner läuft derselbe Stack
vollständig **simuliert**.

## Inhalt

- [Überblick](#überblick)
- [Programme](#programme)
- [Programm-Dokumentation](docs/PROGRAMS.md)
- [Testplan](docs/TESTPLAN.md)
- [Kalibrierung der Strommessung](docs/CALIBRATION.md)
- [Schnellstart (Simulation)](#schnellstart-simulation)
- [Bauen](#bauen)
- [Konfiguration](#konfiguration)
- [Architektur](#architektur)
- [bmsd](#bmsd)
- [Webinterface und API](#webinterface-und-api)
- [bmsmonitord](#bmsmonitord)
- [bmscli](#bmscli)
- [bmsconfigbuilder](#bmsconfigbuilder)
- [Tests](#tests)
- [Deployment auf dem Luckfox](#deployment-auf-dem-luckfox)
- [Sicherheit](#sicherheit)
- [Unterschiede zur alten Implementierung](#unterschiede-zur-alten-implementierung)
- [Fehlerbehebung](#fehlerbehebung)
- [Verzeichnisstruktur](#verzeichnisstruktur)

## Überblick

| Eigenschaft | Umsetzung |
|---|---|
| Zellzahl | 6 Strings × 16 Zellen (max. 8 Strings im ABI) |
| AFE | PB7170 über SPI + GPIO-CS-Multiplexer |
| Busspannung | IIO-ADC (`in_voltage0_raw`) |
| Vorladung | Vorladewiderstand mit I²t-Überwachung und Spannungsvergleich |
| Datenverteilung | Shared Memory mit Seqlock + Futex-Doorbell, Befehlsmailbox |
| Webdaten | CBOR (libcbor), responsive Oberfläche ohne externe Assets |
| SOC | Coulomb-Zählung pro String + Neusynchronisation am vollen Ladeendpunkt |
| Persistenz | atomare Zustandsdateien, periodisch und beim Herunterfahren |
| Simulation | vollständiger PB7170- und Bus-Simulator im Daemon |

```mermaid
flowchart TB
    subgraph Hardware
        AFE1[PB7170 String 1..6]
        MUX[CS-Multiplexer / GPIO]
        ADC[IIO Busspannungs-ADC]
    end

    subgraph bmsd
        LOOP[Zyklus 125 ms<br/>timerfd + signalfd]
        AFE_FSM[AFE-Lifecycle<br/>PROBE, CONFIGURE, DIAGNOSE, RUN]
        PWR[Leistungs-FSM<br/>OFF, PRECHARGE, ON, FAULT]
        SOC[SOC Pack-Coulomb-Zählung]
        SHM[(Shared Memory<br/>PDO + Befehle)]
    end

    AFE1 --> LOOP
    MUX --> LOOP
    ADC --> LOOP
    LOOP --> AFE_FSM --> PWR
    LOOP --> SOC
    PWR --> SHM
    SOC --> SHM

    SHM -- Futex-Doorbell --> MON[bmsmonitord]
    SHM -- Futex-Doorbell --> WEB[bmswebd]
    SHM -- direkte Befehle --> CLI[bmscli]
    WEB -- JSON-Befehle --> SHM
    MON -- CBOR-Pub/Sub --> EXT[externe Abonnenten]
    MON -- JSON · QoS 0 · alle 10 s --> MQT[ MQTT-Broker ]
    WEB -- HTTP/CBOR --> BROWSER[Browser]
```

## Programme

| Programm | Aufgabe |
|---|---|
| `bmsd` | Daemon: AFE-Auslesung, Zustandsmaschinen, Vorladung, Fehler, SOC, Shared Memory, Persistenz |
| `bmswebd` | HTTP-Server, CBOR-API, statische Web-Oberfläche, Befehlsannahme |
| `bmsmonitord` | Plausibilitätsüberwachung, Anomalie-Logging, CBOR-Verteilung an Abonnenten, optionaler MQTT-Publisher |
| `bmscli` | Terminalanzeige aller Daten und Steuerung von `bmsd` |
| `bmsconfigbuilder` | erzeugt `global.bin` und `packN.bin` aus `config/bms.json` |

Alle Programme teilen sich die ABI-Definitionen in `core/include/bms`. Die
Versionierung erfolgt über `BMS_ABI_VERSION`; Shared Memory und Binärdateien
enthalten Magic, Version und CRC32.

Eine detaillierte Referenz mit Ablaufdiagrammen, Zustandsmaschinen,
Funktionsbeschreibungen und Variablentabellen steht in
[`docs/PROGRAMS.md`](docs/PROGRAMS.md).

## Schnellstart (Simulation)

Auf dem Entwicklungsrechner werden keine Hardware und kein libgpiod benötigt:

```sh
make            # Host-Build + Konfiguration
make test       # Unit- und Integrationstests
make sim        # bmsd + bmswebd + bmsmonitord mit simulierten Werten
```

Danach:

- Webinterface: <http://127.0.0.1:8080/>
- Terminalanzeige: `build/host/bin/bmscli -s /bmsd_sim status --watch`
- Logs: `build/sim/bmsd.log`, `build/sim/monitor.log`, `build/sim/bmswebd.log`
- Alle Strings einschalten:
  `build/host/bin/bmscli -s /bmsd_sim charge on --all` und
  `build/host/bin/bmscli -s /bmsd_sim discharge on --all`

Der Simulator modelliert Zellspannungen, Temperaturen, Innenwiderstand,
Bus-Kapazität, Vorladestrom, Lastprofil und Fehlerinjektion. Die
Vorladung durchläuft dabei wirklich die I²t- und Spannungslogik.

Eigenschaften des simulierten Systems:

- **Unterschiedliche Ströme je String**: die Strings werden als parallele
  Spannungsquellen mit gemeinsamer Busspannung gerechnet; Fertigungs- und
  Leitungstoleranzen des Innenwiderstands (`SIM_RESISTANCE_SPREAD`) sorgen
  dafür, dass nicht jeder String denselben Strom führt.
- **Dynamischer Summenstrom**: mit `--sim-profile` schwanken Last und
  PV-Ertrag um die mit `--sim-load` vorgegebene Mittellast (Sinusanteile
  plus gefiltertes Rauschen). Der Summenstrom ändert dabei regelmäßig das
  Vorzeichen (Laden/Entladen). Ohne `--sim-profile` bleibt die Last konstant.
- **Balancing ist aktiv**: die Strings starten nahe Vollladung; die Zelle
  mit der höchsten Spannung liegt über der Balancer-Startspannung (3,45 V)
  und wird im Webinterface dunkelgelb markiert. Die CV-Phase ist als
  Spannungsüberhöhung der letzten Prozent SOC nachgebildet, weil die
  Ruhe-OCV-Tabelle bei 3,40 V endet.

Mittellast und Profil ändern:

```sh
BMS_SIM_LOAD=50 make sim          # höhere Mittellast
build/host/bin/bmsd --simulate --sim-load 50 --sim-profile ...
```

### Simulationsfehler

```sh
build/host/bin/bmsd --simulate --sim-fault overtemp ...
build/host/bin/bmsd --simulate --sim-fault cell_uv ...
build/host/bin/bmsd --simulate --sim-fault cell_ov ...
build/host/bin/bmsd --simulate --sim-fault wirebreak ...
build/host/bin/bmsd --simulate --sim-fault wirebreak_top ...
build/host/bin/bmsd --simulate --sim-fault comm ...
build/host/bin/bmsd --simulate --sim-fault bus ...
build/host/bin/bmsd --simulate --sim-fault mux ...
```

## Bauen

### Abhängigkeiten (Host)

- `gcc`, `make`, `pkg-config`
- `json-c` (Konfigurationsbuilder)
- `libcbor` (Webdaten und Monitor-Verteilung)
- `libulfius` (HTTP-Server, inkl. `orcania`)
- `jansson` wird von ulfius benötigt, aber vom BMS-Code nicht direkt verwendet

Unter Arch Linux:

```sh
sudo pacman -S base-devel json-c libcbor ulfius
```

### Host

```sh
make
# Binaries: build/host/bin/   (mit Simulation, SIM=1)
# Konfiguration: build/config/
```

Statische Prüfung mit erweiterten Warnungen (`-Wunused-macros`,
`-Wlogical-op`, `-Wcast-qual`, `-Wduplicated-cond`, …) und `-Werror`:

```sh
make check
```

### Simulationsumfang wählen

Der Simulator (`core/src/sim.c`, `bmsd --simulate`, `--sim-load`,
`--sim-profile`, `--sim-fault`) und der Simulations-Unit-Test sind nicht Teil
des Produktivpfads. Sie werden über `SIM` ein-/ausgeschaltet:

| Aufruf | Ergebnis |
|---|---|
| `make` | Host mit Simulation (`SIM=1`) |
| `make SIM=0` | Host ohne Simulation → `build/host-nosim/bin/` |
| `make MODE=target …` | Ziel ohne Simulation (Default bei `MODE=target`) |
| `make MODE=target SIM=1 …` | Ziel inkl. Simulation |

Bei `SIM=0` enthält `libbmscore.a` kein `sim.o`, `bms_sim_*` wird nicht
kompiliert und `bmsd --simulate` bricht mit einer klaren Meldung ab. Beide
Varianten nutzen getrennte Build-Verzeichnisse (`build/host` bzw.
`build/host-nosim`), damit sich Objektdateien nicht vermischen.

`make test` und `make sim` bauen immer mit `SIM=1`, weil der
Integrationstest die Simulation benötigt.

### Zielsystem (Luckfox Pico / RV1103)

Zusätzlich wird **libgpiod** (v2) für SPI-CS und GPIO benötigt:

```sh
sudo pacman -S libgpiod     # nur für Hardware-/Ziel-Builds
```

Cross-Build mit der Buildroot-Toolchain:

```sh
make MODE=target \
  CROSS_COMPILE=/pfad/zur/toolchain/bin/arm-buildroot-linux-musleabihf- \
  PKG_CONFIG=/pfad/zum/buildroot/host/bin/pkg-config
# Binaries: build/target-nosim/bin/  (SIM=0 ist der Default für das Ziel)
```

Soll auch auf dem Ziel simuliert werden können (z. B. für einen
Abnahmetest ohne Hardware), `SIM=1` ergänzen; die Binaries landen dann in
`build/target/bin/`.

Falls `pkg-config` die Ziel-Pakete nicht findet, können die Variablen
`JSONC_CFLAGS`, `JSONC_LIBS`, `CBOR_CFLAGS`, `CBOR_LIBS`, `ULFIUS_CFLAGS`,
`ULFIUS_LIBS`, `GPIOD_CFLAGS` und `GPIOD_LIBS` direkt übergeben werden.

Der Host-Build erkennt `libgpiod` nicht und baut `bmsd` ohne Hardware-Backend.
`bmsd` startet dann nur mit `--simulate` (sofern `SIM=1`, der Host-Default);
ohne diese Option bzw. bei `SIM=0` erscheint eine klare Fehlermeldung.

## Konfiguration

Die menschliche Konfiguration liegt in [`config/bms.json`](config/bms.json).
Für die EVE MB31 (314 Ah) gibt es eine datenblattbasierte Vorlage in
[`config/bms_mb31.json`](config/bms_mb31.json); `bmsconfigbuilder` übersetzt
sie in Binärdateien:

```sh
build/host/bin/bmsconfigbuilder -i config/bms.json -o build/config
# oder über Make:
make config

# MB31-Vorlage verwenden:
make config CONFIG_JSON=config/bms_mb31.json
```

Erzeugt werden:

- `global.bin` – System-, Hardware- und Busparameter
- `pack0.bin` … `pack5.bin` – Batterie-, Schutz-, Vorlade-, AFE- und
  Kalibrierdaten je String

Jede Datei besitzt einen Kopf mit Magic, Version, ABI-Version, Payload-Größe
und CRC32. `bmsd` verweigert inkompatible oder beschädigte Dateien.

Wichtige Felder (vollständige Übersicht in [`docs/CONFIG.md`](docs/CONFIG.md)):

- `system.cycle_time_ms`: Zykluszeit, Standard 125 ms (halbe PB7170-CADC-Periode)
- `system.spi`: Gerät, Geschwindigkeit, Modus
- `system.gpio.cs_pins`: Adressleitungen des CS-Multiplexers
- `system.gpio.alert_chip` / `system.gpio.alert_pins`: GPIO-Chip und
  Offsets der ALERT-Eingänge (aktiv low, Reihenfolge = String 1…N)
- `system.bus_adc`: IIO-Pfad, Gain/Offset, gültiger Spannungsbereich
- `system.max_total_discharge_current_a`: Gesamtentladelimit aller Strings
  (0 = aus); bei Überschreitung werden alle Strings gesperrt
- `pack_defaults` + `packs`: gemeinsame Vorlage und Overrides je String
- `Hardware Configuration.Max Current [A]`: Dauerstrom pro String
- `Precharge Resistor I2t` / `I2t Decay`: Vorlade-Energiemodell
- `NTC Polynom`: 11 Koeffizienten (10. Ordnung)
- `AFE Registers`: optional rohe Registerwerte statt der benannten AFE-Felder

`pack_defaults` wird tief mit jedem Eintrag aus `packs` verschmolzen. Ein Pack
kann daher z. B. nur `{"name": "String 4", "afe_index": 3}` enthalten.

### Kalibrierung

Die Kalibrierung ist optional und standardmäßig identisch:

```json
"Calibration": {
  "current_gain": 1.0, "current_offset": 0.0,
  "fast_current_gain": 1.0, "fast_current_offset": 0.0,
  "pack_voltage_gain": 1.0, "pack_voltage_offset": 0.0,
  "cell_sum_gain": 1.0, "cell_sum_offset": 0.0,
  "die_temp_gain": 1.0, "die_temp_offset": 0.0,
  "cell_gain": [1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1],
  "cell_offset": [0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0],
  "ntc_gain": [1,1,1,1],
  "ntc_offset": [0,0,0,0]
}
```

## Architektur

### Shared Memory

Ein einziges, fest dimensioniertes Segment (`bms_shm`) enthält:

```text
+------------------------------------------------------+
| Header: Magic, ABI, Größe, Zyklus, Busspannung, ...  |
| PDO[8]: Messwerte, Zustände, Fehler, MOSFETs, SOC    |
| Cmd[8]: Freigaben, Sequenznummern, Quittungszähler    |
+------------------------------------------------------+
```

Der persistente SOC-Zustand bleibt ausschließlich im Daemon
(`daemon_ctx.persist`) und wird atomar auf Platte geschrieben; er wird nicht
über den Shared Memory verteilt, weil kein Leser ihn benötigt.

- **Seqlock**: `hdr.sync` ist ungerade, während `bmsd` schreibt. Leser kopieren
  nur bei gerader, unveränderter Sequenz. Dadurch gibt es keine zerrissenen
  Snapshots.
- **Futex-Doorbell**: Nach jedem veröffentlichten Zyklus erhöht `bmsd`
  `hdr.doorbell` und weckt Wartende. `bmswebd` und `bmsmonitord` schlafen
  dadurch ohne Polling und ohne den Daemon zu blockieren.
- **Befehlskanal**: Freigaben und Sequenznummer liegen pro String in einem
  64-Bit-Wort (`flags_seq`) und werden per Compare-and-Swap geschrieben.
  Mehrere Schreiber (CLI, Web) sind möglich, ohne dass Sequenz und
  Freigabe auseinanderfallen; `bmsd` liest nicht blockierend und bestätigt
  die verarbeiteten Sequenznummern. Quittungs- und Neustartwünsche sind
  eigene Zähler.
- **Unbekannter Strom**: `total_current_valid = 0` zeigt an, dass die
  Stromsumme unvollständig ist (mindestens ein String ohne gültige Messung).
  Das Gesamtentladelimit wird dann nicht bewertet, statt mit einer zu
  kleinen Summe zu rechnen.
- **Fixe Größe**: Clients erkennen eine neue Inode nach einem `bmsd`-Neustart
  und verbinden sich neu.

### Zeitverhalten

`bmsd` verwendet `timerfd` + `poll` + `signalfd`. Es gibt keine Semaphoren,
keine blockierenden Wartebedingungen und keine dynamischen Allokationen im
Zyklus. SPI-Zugriffe sind durch Retries und Zähler begrenzt. Bei
`SCHED_FIFO`-Priorität 20 (Standard) wird der Daemon bevorzugt; schlägt das
Setzen fehl (fehlende Rechte), läuft er normal weiter und protokolliert eine
Warnung.

Der AFE-Scheduler läuft mit 62,5 ms; ein SCAN alle vier Basisframes
aktualisiert Zellspannungen, AUXIN/NTC, Die-Temperatur, VBLK und
Fast-Strom gemeinsam alle 250 ms. Die CADC-Stromintegration läuft mit
derselben Periode (250 ms, höchste Auflösung), sodass alle Werte zeitlich
zusammenpassen. `bmsd` liest den Status in jedem Zyklus, den Messwertblock aber erst bei
einem neuen 250-ms-Block. Der Block ist `SCH_CNT >> 2`; die Konfiguration
muss dafür `SCAN Period = 4` haben (wird geprüft). Bei 125 ms Zyklus sieht
man pro Block zwei Zählerstände und liest erst eine Frame nach der
Blockgrenze, damit die Messregister sicher fertig geschrieben sind. Die
Integrationszeit ist `0,25 s × n`, wobei `n` die Blockdifferenz ist; sie
kommt damit aus dem Raster und nicht aus der Systemzeit. Der Block wird erst
nach erfolgreichem Lesen gebucht: Ein CRC-/Formatfehler beim Messblock führt
im nächsten Zyklus zum erneuten Lesen desselben Blocks; der alte Messsatz
bleibt so lange `valid = 0`. Dazwischen laufen
Zustandsmaschine und Zeitgeber mit `dt = 0` weiter, sodass Vorlade-Timeouts
und Hysteresen korrekt arbeiten.

### Speicherverhalten

Alle Prozesse allozieren ihren Speicher beim Start (Konfiguration, Shared
Memory, CBOR-Puffer, Simulator). Im laufenden Betrieb gibt es **keine
zyklischen `malloc`/`free`-Aufrufe**:

- `bmsd` kopiert Snapshots in feste Puffer; Zustandsdateien werden über einen
  Stackpuffer geschrieben (nur große Pack-Configs nutzen den Heap).
- `bmswebd` hält zwei feste CBOR-Puffer (8 KiB) und tauscht sie; pro Anfrage
  wird nichts alloziert (Ulfius kopiert den Body).
- `bmsmonitord` kodiert in einen wiederverwendeten Puffer.

Nur wenn ein Puffer wegen eines größeren Protokolls nicht mehr reicht, wird
einmalig `realloc` verwendet (mit Logeintrag).

## bmsd

### Start und Signale

```sh
bmsd -c /etc/bmsd --state-dir /var/lib/bmsd
```

- `SIGTERM`, `SIGINT`, `SIGQUIT`: kontrolliertes Herunterfahren
  (MOSFETs aus, Zustand veröffentlichen, Persistenz-Queue leeren)
- `SIGHUP`: Persistenz sofort einreihen und Queue leeren, Weiterbetrieb
- Doppelstart wird über eine Lock-Datei verhindert
- Logs gehen nach Syslog; mit `-v` zusätzlich auf `stderr`

Robustheitsverhalten im laufenden Betrieb:

- **Zyklus-Überläufe**: bleibt der Daemon länger als 1,5 s im Rückstand,
  sperrt er alle Ausgänge (`bms_afe_safe`) und setzt einen quittierbaren
  `SYSTEM_ERROR`. Ein einzelner später Zyklus, etwa durch einen kurz
  blockierten SPI-Zugriff, löst keine Abschaltung aus. Beim Herunterfahren
  spielt das keine Rolle – dort haben Safe-State und Persistenz Vorrang.
- **Kernel-Fehler an der Hardware**: schlägt das Setzen der CS-GPIOs, ein
  SPI-Transfer (`ioctl`) oder ein `pread()` auf die IIO-Busspannung fehl,
  wird sofort notabgeschaltet (alle Strings gesperrt, `SYSTEM_ERROR`) und
  `bmsd` beendet sich mit Exit-Code 1 — ohne die Gerätefiles kann es seine
  Aufgabe nicht erfüllen. Datenfehler (CRC) werden dagegen bis zu dreimal
  wiederholt und erst danach gezählt.
- **Persistenz**: Die Zustandsdateien werden über die Strings verteilt
  gesichert: pro Intervall höchstens ein String, geschrieben von einem
  eigenen Thread mit niedriger Priorität außerhalb des Echtzeitzyklus.
  Beim Herunterfahren und bei `SIGHUP` werden alle Strings eingereiht und
  die Queue vor dem Weiterlaufen bzw. Beenden geleert.
- **Busspannungs-ADC**: Bei einem Lesefehler wird die Datei geschlossen und im
  nächsten Zyklus neu geöffnet (z. B. nach Neu-Anlegen des IIO-Geräts).
- **Stehender AFE-Scheduler**: Ändert sich `SCH_CNT` mehr als 2 s nicht,
  liefert der AFE keine neuen Messwerte. Der String geht dann in den
  sicheren Zustand und setzt `AFE_STATE_ERROR` (quittierbar).

### AFE-Lifecycle (pro String)

```text
DISABLED -> PROBE -> CONFIGURE -> DIAGNOSE -> RUN
                                                 |
                                                 v
                                               FAULT
```

- **PROBE**: `TOP_STATUS[14:13] == 0b11` (Selbsttest abgeschlossen) prüfen
- **CONFIGURE**: User-Register schreiben und zurücklesen, Watchdog aktivieren
- **DIAGNOSE**: Kabelbruchtest mit Pull-up-/Pull-down-Messung, verteilt über
  mehrere Zyklen (der AFE liefert pro Zyklus nur einen Messwertsatz, deshalb
  wird nach jedem Umschalten 1 s gewartet). Ausgewertet wird nach AN2022-02
  der Bereich, in dem `Pull-down − Pull-up` unter `−diag_wire_break_delta`
  liegt (Standard 1000 LSB = 100 mV); zusätzlich gilt der oberste Abgriff
  als unterbrochen, wenn `VBLK − SUM > 100 mV` ist. Ein Befund führt zu
  `DIAG_ERROR`
- **RUN**: Status und Messwerte lesen, SOC, Fehler, Limits, MOSFETs,
  Balancing
- **FAULT**: sichere MOSFET-Ausgänge, keine Leistungsfreigabe; Quittierung
  startet den Lifecycle neu

Die Diagnose läuft pro String unabhängig; es gibt keine globale Sperre, da
jeder String einen eigenen AFE besitzt.

### AFE-Programmierung (geprüft gegen Datenblatt V1.8.0 und
`PB7170_STM32_V3.0`)

- **SPI**: CMD0 = `addr<<1` (+ Bit0 für Write), CMD1 = `addr[7] |
  (count-1)`, CRC8 über CMD0…letztes Datenbyte. Blocklesen bis 32 Register.
- **Messblock**: ein Lesevorgang ab `0x84` (CC0, VSUM, VBLK, CELL1–17,
  AUXIN1–4, TEMP, CURRENT). Einheiten: Zelle/AUXIN 100 µV, VSUM 1,6 mV,
  VBLK 2,5 mV, CADC 250 mV / (8000 · Periodenfaktor).
- **Zellrohwerte**: 16 Bit, Werte ≥ `0xE000` sind negativ. Negative
  Zellspannungen werden als 0 V (Unterspannung) gewertet.
- **Temperatur**: `T = (25437 − TEMP) / 59,17 − 64,5` (Datenblattformel).
- **Scheduler**: Basisframe 62,5 ms; `SCAN Period = 4` und alle
  Messperioden `= 1` → Zellspannungen, AUXIN, Die-Temperatur, VBLK und
  Fast-Strom werden gemeinsam alle 250 ms aktualisiert. Die
  CADC-Integration läuft mit derselben Periode (250 ms, höchste Auflösung).
- **Balancing**: `BLSW_CTRL` steht auf Fixed-Channel (Modus 2), 8/8-Duty
  und UV-Stopp; `BLSWEN` kommt aus der Software, `BLSW_CMD` wird mit 10 s
  (40 × 250 ms) geladen und bei Ablauf nachgeladen.
- **Schutz**: `PROT_AUTO.CD_SIG_CFG = 2`, `PROT_CTRL` mit TOCD[10:7],
  TSCD[6:3], TOCC[2:0]. Watchdog ist aktiv (2,75 s) und wird durch den
  zyklischen SPI-Verkehr gefüttert.
- **Diagnose**: Pull-up über `DIAG_SRC_CFG0` (C0–C15) plus `CFG2[3:2]`
  (C16/C17), Pull-down über `CFG1` plus `CFG2[1:0]`.

Abweichungen zum Herstellerbeispiel sind bewusst: Das Beispiel verwendet
`BLSW_CMD = 0x0FFF` (17 min) und eine abweichende Temperaturformel
(`25459`, `−60`); hier gilt das Datenblatt. Außerdem bleibt der
DRIVE-Ausgang aus (`ANA_CTRL[0] = 1`), weil er auf der Platine nicht
beschaltet ist, während das Beispiel ihn einschaltet.

### Lade-/Entlade-Zustandsmaschine

```text
OFF --Freigabe--> PRECHARGE --Delta erreicht--> ON
                    |                              |
                    |                              +-- Freigabe weg --> OFF
                    +-- I2t/Timeout --> FAULT <----+ harter Fehler/TOTAL_OC
```

- Vorladen ist immer erforderlich, außer die Busspannung liegt bereits
  innerhalb der Delta-Schwelle.
- Der I²t-Wert wird aus dem gemessenen Strom integriert
  (`I²·dt`) und außerhalb der Vorladung mit `Decay` abgebaut.
- Bei Überschreitung von `Precharge Resistor I2t` oder `Precharge Timeout`
  wird gelatcht und abgeschaltet.
- Eine ungültige Busspannung verhindert den Übergang nach ON; die
  Vorladung bleibt aktiv (Black-Start). Hält sie länger als das
  Vorlade-Timeout an, wird `BUS_VOLTAGE_INVALID` gelatcht.
- Lade- und Entladepfad können einzeln freigegeben werden. Sind beide aktiv,
  gelten die vollen Ströme; sonst die reduzierten Werte.
- Temperaturtabellen begrenzen Lade- und Entladestrom; maßgeblich ist je
  Richtung der ungünstigere Wert aus kältester und wärmster Sensortemperatur.
  Außerhalb des Tabellenbereichs wird der Strom auf 0 gesetzt.
- Ein Temperaturlimit von 0 A öffnet nur den Ladepfad; der Entladepfad bleibt
  frei. Die Freigabe erfolgt mit 2 K Hysterese. Der Software-Überstrom prüft
  jede Richtung nur bei geschlossenem zugehörigem FET und außerhalb von
  `OFF`/`FAULT`; nach einer Abschaltung löst der abklingende Mittelwert
  keinen zusätzlichen `SW_OC_*`-Fehler aus.
- Überschreitet die höchste Zellspannung `cell_over_voltage_clear_v`, wird
  der Ladestrom zwischen Clear- und Set-Schwelle linear reduziert
  (`DERATING_VOLTAGE`); erst an der Set-Schwelle wird der Ladepfad gesperrt.
- `system.max_total_discharge_current_a` begrenzt die gesamte Batterie, nicht
  den einzelnen String: Sechs Strings à 125 A können z. B. auf 300 A begrenzt
  werden. Überschreitet der Netto-Entladestrom der Strings mit geschlossenem
  Leistungspfad das Limit, werden sofort alle Strings gesperrt und
  `TOTAL_OC_DISCHARGE` auf allen Strings gelatcht. Die AFEs bleiben in `RUN`;
  freigegeben wird erst, wenn alle Strings quittiert sind (eine Teilquittung
  lässt die übrigen gesperrt). Ein String, der neu startet
  oder quittiert wird, veröffentlicht sein PDO als ungültig und zählt nicht
  mit einem eingefrorenen Strom.

### Fehler

Fehlerbits sind in `core/include/bms/common.h` über X-Makros definiert.
Es gibt 28 Fehler- und 13 Warnbits.

Harte Fehler werden **gelatcht** und bleiben bis zur Quittierung aktiv.
Dazu gehören u. a.:

- Hardware-Überstrom, Kurzschluss, Zellspreizung
- Kommunikations-, Zustands-, Konfigurations-, Diagnose- und Watchdogfehler
- Vorlade-Timeout, Vorlade-I²t, unplausible Messwerte
- Überschreitung des konfigurierten Gesamtentladestroms
  (`TOTAL_OC_DISCHARGE`, sperrt alle Strings)

Zell- und Pack-Über-/Unterspannung, Zellabgleich und Die-Temperatur
erkennt ausschließlich der AFE: Setz-/Clear-Schwellen, Pack-Hysterese
und Die-Temperaturgrenzen stehen in seinen Registern (`THR_OVSET/OVCLR`,
`THR_UVSET/UVCLR`, `THR_VBLKH/L`, `THR_MSMTCH`, `THR_DIOT/DIOTU`).
Die Software rechnet diese Grenzen bewusst nicht nach – eine zweite,
leicht abweichende Schwelle würde die AFE-Entscheidung nur überstimmen.
Der AFE verlässt einen Schutz-Zustand erst, wenn die Software die
Ereignis-Flags (`ALRT_FLG0/1`) und die Schutz-Zustandsbits in
`ALRT_STAT0` löscht und die MOS erneut freigibt; das
erledigt `bmsd` selbst für die selbstheilenden Ereignisse, sobald im
Live-Status `ALRT_STAT0/1` kein Schutzbit und kein Zell-/AUXIN-Alarm mehr
steht (`bms_ackable_alert_flags()`). Harte Flags und das Ladeverbot bei
Tiefentladung (`FLG_LV`) bleiben bis zur Quittung.
Damit sind Zell-/Pack-Über-/Unterspannung und der Software-Überstrom
**selbstheilend**: Sie verschwinden ohne Quittung, sobald der AFE die
Bedingung nicht mehr meldet. Über-/Unterspannung sperrt nur die jeweilige
Richtung; Temperaturfehler sperren beide Richtungen, sind aber nicht fatal.
Der Software-Überstrom bleibt nach dem Auslösen 10 s gesperrt.

Die ALERT-Leitung jedes Strings ist aktiv low. Liegt sie an, ohne dass ein
Alarmregister eine Ursache nennt, erscheint die Warnung `ALERT_LINE`
(falsche Zuordnung oder defekte Leitung); abgeschaltet wird weiterhin
anhand der Register, weil nur sie die Ursache benennen.

Warnungen (z. B. hohe Zellspreizung, Temperaturspreizung, SOC niedrig,
Balancing aktiv, Strom nahe Limit, abweichende Pack-/Zellsumme,
Spannungs-Derating) schalten nicht ab und erscheinen separat in Web/CLI.
Die Temperatur- und Stromwarngrenzen sind pro String konfigurierbar
(`Temperature Warning High/Low [degC]`, `Current Warning [% of limit]`); sie
arbeiten mit 2 K bzw. 5 Prozentpunkten Hysterese.

Eine Quittierung (`clear`) setzt die Latch-Bits zurück, löscht die AFE-Alarme
und startet den AFE-Lifecycle neu. Besteht die Ursache weiter, wird der Fehler
im nächsten Zyklus erneut gesetzt. Einen AFE-Reset (EMV, Brown-out) erkennt
`bmsd` am `RST`-Bit in `ALRT_STAT0` und konfiguriert den AFE neu. Harte
Verriegelungen (Überstrom, Kurzschluss, Watchdog, externe Auslösung und
`TOTAL_OC_DISCHARGE`) überleben den Reset und müssen weiterhin quittiert
werden.

### SOC

Der SOC wird pro String (Batteriepack) geführt, nicht pro Zelle. Eine
SOH-Schätzung gibt es nicht.

- **Primär: Coulomb-Zählung.** Der vom AFE gemessene Strom wird über die Zeit
  integriert und mit der Nennkapazität in eine SOC-Änderung umgerechnet.
  Gerechnet wird in `double`; Ströme unter 0,1 A werden als 0 integriert und
  bei ausgeschalteten Ausgängen (`OFF`/`FAULT`) übergibt der Daemon 0 A.
  So driften Sensor-Offset und Rundung nicht über Tage in den SOC und der
  Durchsatz friert auch nach mehreren Tausend Ah nicht ein.
- **Korrektur: voller Ladeendpunkt.** Ein tatsächlich voller Ladezustand wird
  anhand von Spannung, Strom und Temperatur erkannt: mittlere Zellspannung
  mindestens `SOC Full Cell Voltage [V]`, Ladestrom höchstens
  `SOC Full Charge Current [A]` (Taper), alle NTC-Werte im Fenster
  `SOC Full Temperature Range [degC]` und das Ganze für
  `SOC Full Hold Time [s]` ununterbrochen. Dann wird der SOC auf 100 %
  neu synchronisiert; damit werden Zählfehler und Kapazitätsdrift korrigiert.
  Pro Ladeabschnitt wird höchstens einmal synchronisiert.
- **Startwert**: Liegt noch kein gespeicherter Zustand vor, wird der SOC
  einmalig aus der mittleren Zellspannung über die OCV-Kennlinie geschätzt.
  Diese Schätzung ist nur der Ausgangspunkt bis zum nächsten vollen
  Ladeendpunkt.
- **Zyklen**: äquivalente Vollzyklen aus dem Durchsatz `|I|dt`.

Der Zustand (SOC, Durchsatz, Zyklen, Voll-Erkennung) wird in
`packN_state.bin` gespeichert und beim Start geladen.
Gespeichert wird atomar (Temp-Datei, `fsync`, `rename`, Verzeichnis-`fsync`).

### Balancing

Passives Balancing wird nur freigegeben, wenn:

- kein Fehler anliegt,
- die Zellen oberhalb `Balancer Cell Startvoltage` liegen,
- die Differenz zur niedrigsten Zelle größer als
  `Balancer Cell max Deltavoltage` ist,
- die Temperatur im konfigurierten Balancer-Bereich liegt,
- der Strom unter `Balancer Max Current [A]` liegt.

Die betroffenen Zellen werden über `BLSWEN` gesetzt; `BLSW_CMD` startet einen
10-s-Block. Der Status erscheint pro Zelle in der Web-Oberfläche.

Balancing und Zellmessung teilen sich die Leitungen. Der Balancerstrom einer
Zelle ist `I = U_mess / R_bal`; er verursacht an den beiden zugehörigen
Zellabgriffen einen Spannungsabfall. Weil benachbarte Zellen sich einen
Abgriff teilen, beeinflusst der Balancer einer Zelle auch die Messung der
Zelle darüber und darunter. Die Software rechnet deshalb für jede Zelle den
eigenen und die beiden Nachbarströme heraus, bevor Fehler, SOC und die
nächste Balancer-Entscheidung darauf zugreifen; die Zellsumme wird um die
Summe der Korrekturen ergänzt. Der Balancerwiderstand steht in der
`Hardware Configuration` und darf pro String unterschiedlich sein, die
Leitungswiderstände stehen pro Pack als Array mit `Cell Count + 1` Werten in
`Balancer Line Resistance [Ohm]` (Index 0 = C0/BAT−, Index *i* = Plusklemme
von Zelle *i*). Alle 0 = Korrektur aus (Testplan T5-08).

## Webinterface und API

Start:

```sh
bmswebd -c /etc/bmsd -r /usr/share/bmswebd -p 8080
```

Die Oberfläche ist vollständig lokal (kein CDN) und passt sich an helle/dunkle
Systemthemen an. Sie zeigt:

- Gesamtbatterie: kapazitätsgewichteter SOC, Busspannung,
  Summenstrom, Leistung, bipolare Stromauslastung (Balken von -100 %
  entladen über 0 bis +100 % laden), Auslastung des konfigurierten
  Gesamtentladelimits (aktueller Entladestrom / Limit mit Warnfarben),
  Fehleranzahl und ein Hinweis bei ausgelöster Gesamtbegrenzung
- pro String: Spannung, Strom, SOC, Zyklen, Kapazitäten, Ø-Temperatur
  (Mittel aus T1…T4), Zellspannungen mit Min/Max-Markierung (balancierende
  Zellen dunkelgelb), Temperaturen, Die-Temperatur,
  MOSFET-Zustände, Vorladung, Auslastung der Stromlimits in Prozent,
  Fehler/Warnungen, Balancing
- Steuerung: Laden/Entladen EIN/AUS je String, „Alles Ein/Aus“,
  „Fehler quittieren“ je String und global

### HTTP-Endpunkte

| Methode | Pfad | Inhalt |
|---|---|---|
| GET | `/api/v1/data` | Messwerte als `application/cbor`, `ETag` je Zyklus |
| POST | `/api/v1/command` | JSON-Befehl |
| GET | `/api/v1/info` | Status als JSON |
| GET | `/healthz` | `200 ok` oder `503 stale` |
| GET | `/` | Web-Oberfläche |

Befehl:

```json
{"action":"charge","enable":true,"pack":"all"}
{"action":"discharge","enable":false,"pack":3}
{"action":"clear","pack":"all"}
{"action":"restart","pack":2}
```

Antwort:

```json
{"ok":true,"affected":6}
```

Das CBOR-Schema ist in [`docs/API.md`](docs/API.md) dokumentiert.

`bmswebd` hält einen per Doorbell aktualisierten CBOR-Cache. HTTP-Anfragen
kodieren daher nicht erneut und liefern immer einen konsistenten Zyklus.
Der Cache liegt in zwei festen Puffern, die im Betrieb nur getauscht werden;
pro Zyklus und pro Anfrage findet kein `malloc` statt (Ulfius kopiert den
Response-Body). `ETag`/`If-None-Match` vermeiden unnötige Datenübertragung.

## bmsmonitord

`bmsmonitord` prüft jeden neuen Zyklus auf:

- Ausbleiben von Daten (`alive`, Zyklusalter)
- neue/verschwundene Fehler und Zustandswechsel (AFE, Leistung)
- unplausible Zellspannungen, Temperaturen, SOC-Werte
- Zell- und Temperaturspreizung
- Strom außerhalb der berechneten Grenzen
- Vbus/VBLK-Abweichung, SPI-Fehlerzuwachs, ungültige Busspannung

Meldungen werden dedupliziert und rate-limitiert nach Syslog geschrieben.
Mit `--stdout` erscheinen sie auf der Konsole, zusätzlich wird pro Zyklus eine
kompakte Zusammenfassung ausgegeben.

### Datenverteilung

`bmsmonitord` öffnet einen Unix-Datagram-Socket (Standard
`/run/bmsmonitord.sock`). Ein externer Prozess kann abonnieren:

```c
int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
bind(fd, eigene_adresse, ...);          // eigener Pfad oder abstrakt
sendto(fd, "S", 1, 0, monitor_adresse, ...);
// Danach: recvfrom() liefert pro Zyklus einen CBOR-Snapshot
sendto(fd, "U", 1, 0, monitor_adresse, ...);  // abbestellen
```

Damit lassen sich z. B. MQTT-Bridges oder Langzeitlogger anbinden, ohne dass
`bmsd` oder `bmswebd` davon abhängen.

### MQTT-Publisher

Optional kann `bmsmonitord` die Messwerte direkt per MQTT 3.1.1 (QoS 0)
publizieren. Die Snapshots werden bis zu `interval_s` (Standard 10 s) in
einem festen Puffer gesammelt und dann als eine JSON-Nachricht pro Zyklus an
den Broker gesendet. Die Verbindung bleibt offen; bei Verlust versucht
`bmsmonitord` alle `reconnect_s` Sekunden (Standard 5 s) eine
Wiederverbindung. Ist der Broker beim Senden nicht erreichbar, wird der
Puffer verworfen; es gibt keinen Retry für verworfene Daten.

Aktiviert wird der Publisher über `system.mqtt` in der Konfiguration (siehe
[`docs/MQTT.md`](docs/MQTT.md) für Schema, Topic und Verhalten):

```json
"mqtt": {
  "enabled": true,
  "host": "192.168.1.20",
  "port": 1883,
  "topic": "bms/measurements",
  "interval_s": 10,
  "reconnect_s": 5
}
```

## bmscli

```sh
bmscli status                     # alle Daten
bmscli status --watch             # fortlaufend
bmscli status --json              # JSONL für Skripte
bmscli listen                     # neue Zyklen als Kurzzeile
bmscli charge on --pack 2
bmscli discharge off --all
bmscli clear --all
bmscli restart --pack 4
bmscli calib --pack 1           # Strommessung dreipunkt-kalibrieren
```

Der Kalibrierablauf ist in [`docs/CALIBRATION.md`](docs/CALIBRATION.md)
beschrieben.

Optionen: `-s SHM`, `-c CONFIG_DIR`, `--json`, `--no-color`.
Befehle warten bis zu 2 s auf die Bestätigung durch `bmsd`.

Die Statusausgabe enthält je Pack die Auslastung der dynamischen
Stromlimits (`%L` = Laden, `%E` = Entladen):

```text
  ID  Name          AFE   Leistung        V         A    SOC    %L    %E Fehler
  1   String 1      RUN   ON         54.610     -1.39   99.4   0.0   1.1 -
...
  Grenzen    laden   125.0 A (  0.0 %)   entladen   -125.0 A (  1.1 %)
```

Die Prozentwerte beziehen sich auf `available_charge_current` bzw.
`available_discharge_current`; bei Stromfluss in die jeweils andere Richtung
sind es 0 %. Im JSON heißen die Felder `charge_util` und `discharge_util`
(`null`, wenn kein Limit vorliegt). Zusätzlich steht im Kopf das
Gesamtentladelimit mit aktuellem Entladestrom und Auslastung; im JSON sind
das `total_discharge_limit`, `total_discharge_current`,
`total_discharge_util` und `total_discharge_tripped`.

## bmsconfigbuilder

```sh
bmsconfigbuilder -i config/bms.json -o /etc/bmsd
bmsconfigbuilder -i config/bms.json --check     # nur prüfen
bmsconfigbuilder -i config/bms.json --dump      # wirksame Werte anzeigen
bmsconfigbuilder -i config/bms.json -o /etc/bmsd -v
```

Der Builder ist ein Host-Werkzeug und wird nicht auf dem Zielsystem benötigt.
Er validiert alle Werte, berechnet die CADC-/VADC-Faktoren aus Shunt und
Messperiode und übersetzt die benannten AFE-Felder in Registerwerte
(0x14…0x3D). Alternativ kann pro Pack `"AFE Registers"` mit Rohwerten
angegeben werden.

## Tests

```sh
make test
```

Enthalten sind:

- `test_util`: CRC8/CRC32, Interpolation, Clamps, atomare Dateien
- `test_config`: Defaults, Validierung, Roundtrip, CRC-/Versionsfehler
- `test_afe`: SPI-Framing, Konfigurationsverifikation, Messwertumrechnung,
  Diagnosevergleich
- `test_control`: Hardware-Fehlerabbildung, Fehlerbewertung, Stromlimits,
  I²t, Vorladezustände, harte und selbstheilende Fehler, Hysterese,
  Software-Überstrom, Balancing, Richtungssperren
- `test_soc`: OCV-Interpolation, Coulomb-Zählung, Zyklen, SOC-Clamping,
  `double`-Genauigkeit bei kleinen Strömen, Totzone, Durchsatz über
  20 000 Ah, Voll-Ladeendpunkt (Spannung, Taperstrom, Temperatur, Haltezeit)
- `test_ipc`: Shared Memory, Seqlock, Doorbell, Befehlsmailbox
- `test_command`: Befehlsparser und Ausführung
- `test_protocol`: CBOR-Kodierung inkl. Dekodierung mit libcbor
- `test_sim`: Simulator, Richtungslogik, Vorladung, Fehlerinjektion,
  Kabelbruchdiagnose
- `test_checks`: Anomalieerkennung des Monitors
- `test_json`: Konfigurationsparser, Overrides, Rohregister, Fehlerfälle
- `test_web_state`, `test_web_command`: CBOR-Cache und Web-Befehlsparser
- `tests/web/ui.test.mjs`: Web-Dashboard (`index.html`, `cbor.js`, `app.js`)
  in jsdom

Die Unit-Tests laufen mit AddressSanitizer und UndefinedBehaviorSanitizer
und werden mit `-Werror` kompiliert. Der Integrationstest startet den
kompletten Stack simuliert, prüft MOSFET-Schaltung, Web-API, Monitor,
Quittierung und AFE-Neustart ohne Scheduler-Fehler sowie die Persistenz über
einen Neustart (inkl. geordnetem Herunterfahren des Persistenz-Threads). `bmsd` und `bmscli` werden dabei als Gesamtsystem getestet;
ihre Befehlsparser liegen in der Core-Bibliothek und sind zusätzlich
unit-getestet.

### Frontend-Tests (jsdom)

Das Dashboard wird ohne echten Browser getestet: jsdom lädt `index.html`,
führt `cbor.js` und `app.js` unverändert aus und prüft Rendering, ETag/304,
Kommandos, Fehlerfälle und Verbindungsverlust. Die Messwerte stammen aus
`tests/web/fixtures/*.cbor`, die von echten `bmsd`/`bmswebd`-Instanzen im
Simulationsmodus aufgezeichnet wurden. Einmalig nötig:

```sh
cd tests/web && npm install     # jsdom (nur Entwicklung, nicht im Target)
make test                        # führt die Frontend-Tests mit aus
make test-web                    # nur die Frontend-Tests
```

Fixtures neu aufzeichnen (nach Änderungen am CBOR-Format):

```sh
make && make config && sh tests/web/gen_fixtures.sh
```

Für die optische Kontrolle im Browser (die Sandbox erlaubt keinen
Headless-Browser, Chromium scheitert dort an `socket()`):

```sh
build/host/bin/bmswebd -p 8080 -s /bmsd_sim -r bmswebd/web
# danach http://127.0.0.1:8080 im Browser öffnen
```

## Deployment auf dem Luckfox

Beispielhafte Installation:

```sh
make MODE=target CROSS_COMPILE=... PKG_CONFIG=...
make install DESTDIR=/pfad/zum/rootfs PREFIX=/usr
```

Installiert werden:

- `/usr/bin/bmsd`, `bmswebd`, `bmsmonitord`, `bmscli` (und optional
  `bmsconfigbuilder`)
- `/etc/bmsd/global.bin`, `/etc/bmsd/pack0.bin` …
- `/usr/share/bmswebd/` (HTML, CSS, JS, cbor.js)

Benötigte Verzeichnisse zur Laufzeit:

```sh
install -d -m 0750 /var/lib/bmsd
```

`bmsd` legt das Verzeichnis bei Bedarf selbst an. Der Shared Memory heißt
standardmäßig `/bmsd_v1` (Datei `/dev/shm/bmsd_v1`, Modus 0660). Alle
Prozesse, die Befehle senden, benötigen Schreibrechte auf dieses Objekt.

Systemd-Beispiele liegen unter [`packaging/systemd/`](packaging/systemd/).
Für Buildroot mit BusyBox-Init können die `ExecStart`-Zeilen direkt in
`/etc/init.d/S*`-Skripte übernommen werden.

### Benötigte Bibliotheken auf dem Ziel

- `libcbor`
- `ulfius` (mit `orcania`; `jansson` nur, falls ulfius damit gebaut wurde)
- `json-c`
- `libgpiod` (v2)
- `libm`, `pthread`, `librt` (je nach Toolchain)

`bmsconfigbuilder` benötigt `json-c` nur auf dem Build-Host.

## Sicherheit

`bmswebd` besitzt **keine Authentifizierung**. Es ist für ein vertrauenswürdiges
lokales Netz gedacht. Wenn der Zugriff von außen möglich ist, sollte ein
Reverse-Proxy mit Authentifizierung und TLS davor stehen. Die API erlaubt das
Schalten von Leistungspfaden; sie darf nicht öffentlich erreichbar sein.

## Unterschiede zur alten Implementierung

Die frühere Implementierung ist nicht mehr Teil des Repositorys. Wesentliche
Verbesserungen:

- feste, versionierte ABI mit CRC32 und Größenprüfung
- korrekte Seqlock-/Futex-Synchronisation statt Semaphor und `sync`-Flag
- lockfreier Befehlskanal mit Bestätigung
- getrennte AFE- und Leistungs-Zustandsmaschinen
- Vorlade-I²t wird auch außerhalb der Vorladung abgebaut
- SOC pro String über Coulomb-Zählung mit Neusynchronisation am erkannten
  vollen Ladeendpunkt (statt H∞-Beobachter pro Zelle)
- Simulation als vollwertiger AFE/Bus-Ersatz
- CBOR-API mit ETag und moderner, dependency-freier Oberfläche
- Monitor mit echter Plausibilitätsprüfung und Pub/Sub
- `config/bms.json` mit `pack_defaults` und Overrides statt mehrerer
  `packN.json`-Dateien
- Out-of-tree-Builds, Dependency-Tracking und sanitisierte Unit-Tests

## Fehlerbehebung

| Symptom | Ursache / Lösung |
|---|---|
| `bmsd: Hardware-Modus nicht gebaut` | Host-Build ohne libgpiod; mit `--simulate` starten oder `MODE=target` mit installiertem libgpiod bauen |
| `bmsd laeuft bereits` | Lock-Datei `<state-dir>/bmsd.lock`; laufenden Prozess beenden |
| Webseite zeigt „Keine Verbindung“ | `bmsd` läuft nicht oder anderer `--shm`-Name; `/healthz` prüfen |
| CBOR-API liefert 503 | Daten älter als 10 s oder `bmsd` nicht erreichbar |
| Kein Übergang nach ON | Busspannung ungültig (ADC-Pfad/Config) oder `precharge_delta_voltage` zu klein |
| `SCHED_FIFO ... nicht gesetzt` | fehlende `CAP_SYS_NICE`; Priorität mit `--priority 0` deaktivieren oder Rechte setzen |
| Monitor-Socket nicht anlegbar | `/run` nicht schreibbar; mit `-S /tmp/...` starten |
| Konfiguration „ABI passt nicht“ | `bmsconfigbuilder` und `bmsd` aus unterschiedlichen Ständen; nach einem ABI-Wechsel `make config` erneut ausführen (aktuell ABI 3) |

## Verzeichnisstruktur

```text
core/                 gemeinsame Bibliothek und ABI
  include/bms/        Header (common, config, ipc, afe, control, soc, sim, ...)
  src/                Implementierung
  tests/              Unit-Tests
bmsd/                 Daemon, Hardware-Backend, Simulation-Start
bmswebd/              HTTP-Server und Web-Oberfläche (web/)
bmsmonitord/          Überwachung und CBOR-Verteilung
bmscli/               Terminalwerkzeug
bmsconfigbuilder/     JSON → Binärkonfiguration
config/bms.json       Beispielkonfiguration für 6 Strings
docs/                 Konfigurations- und API-Referenz
mk/                   gemeinsame Makefile-Fragmente
scripts/run-sim.sh    kompletter Stack simuliert
tests/integration/    End-to-End-Test
tests/web/            Frontend-Tests (jsdom) und CBOR-Fixtures
packaging/systemd/    Beispiel-Units
datasheets/           PB7170-Datenblatt
```
