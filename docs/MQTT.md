# MQTT-Publisher (`bmsmonitord`)

`bmsmonitord` kann die Messwerte zusätzlich zu Syslog und dem Unix-Socket per
MQTT an einen Broker pushen. Der Publisher ist im Normalbetrieb aus und wird
über die Konfiguration aktiviert.

## Datenfluss

```mermaid
flowchart LR
    D["bmsd"] -->|"Shared Memory · 125 ms"| M["bmsmonitord"]
    M --> C["CBOR-Abonnenten"]
    M --> B["Zeilenpuffer · max. 512"]
    B -->|"alle 10 s · MQTT 3.1.1 · QoS 0"| Q["MQTT-Broker"]
    Q --> S["Subscriber / Node-RED / Telegraf"]
```

`bmsmonitord` übernimmt jeden neuen Snapshot vollständig in einen festen
Puffer. Es wird **pro bmsd-Zyklus eine JSON-Nachricht** mit allen Packs
erzeugt. Alle `interval_s` Sekunden werden diese Nachrichten in einem Rutsch
publiziert. Die MQTT-Verbindung bleibt danach offen; bei Verlust versucht
`bmsmonitord` alle `reconnect_s` Sekunden eine Wiederverbindung.

## Konfiguration

In `system.mqtt` (siehe `docs/CONFIG.md`):

```json
"mqtt": {
  "enabled": true,
  "host": "192.168.1.20",
  "port": 1883,
  "client_id": "bmsmonitord",
  "topic": "bms/measurements",
  "user": "",
  "password": "",
  "interval_s": 10,
  "timeout_ms": 1000,
  "reconnect_s": 5,
  "batch_rows": 512
}
```

Nach einer Änderung:

```sh
make config CONFIG_JSON=config/bms_mb31.json
```

`bmsmonitord -c build/config ...` liest die Werte aus `global.bin`.

## Verhalten

- **QoS 0, Clean Session, kein Retain.** Keine Zustellbestätigung, kein
  Nachladen.
- **Persistente Verbindung:** Nach dem ersten erfolgreichen CONNECT bleibt
die Verbindung offen. Keepalive ist 60 s; nach 30 s ohne Publish sendet der
Monitor einen PINGREQ und prüft die Verbindung.
- **Wiederverbindung:** Bei einem Sende-/Ping-Fehler wird die Verbindung
  geschlossen und nach `reconnect_s` (Standard 5 s) erneut aufgebaut. Beim
  nächsten geplanten Senden wird sofort ein Versuch gemacht, unabhängig vom
  Reconnect-Intervall. Ein erfolgreicher Aufbau wird als
  `MQTT: verbunden mit …` geloggt.
- **Puffer:** `batch_rows` Messzeilen (eine Zeile = ein Pack eines Zyklus).
  Bei 6 Packs und 10 s bei 125 ms Zyklus sind das ca. 480 Zeilen.
- **Intervall:** `interval_s` (Standard 10 s). Wird der Puffer vorher voll,
  wird früher gesendet.
- **Fehler:** Ist der Broker beim Senden nicht erreichbar, wird der
  komplette Puffer verworfen. Während einer kurzen Unterbrechung sammelt der
  Monitor weiter; kommt die Verbindung vor dem nächsten Sendezeitpunkt
  zustande, werden diese Daten noch gesendet. Es gibt keinen Retry für
  bereits verworfene Daten.
- **Kein zyklisches `malloc`:** Zeilen- und JSON-Puffer werden beim Start
  einmalig angelegt.
- **Netzwerk:** Klartext-MQTT (Port 1883). TLS (Port 8883) wird nicht
  unterstützt. Zugangsdaten sind auf dem Netz sichtbar; den Broker möglichst
  im vertrauenswürdigen LAN betreiben. Die Namensauflösung läuft in einem
  Hilfsthread und ist auf `timeout_ms` begrenzt; bei Überschreitung wird
  `MQTT: Namensaufloesung für … abgebrochen` geloggt und die
  Monitor-Hauptschleife läuft weiter.

## JSON-Nachricht

Pro bmsd-Zyklus eine Nachricht, Topic aus der Konfiguration:

```json
{
  "ts": 1700000000123,
  "cycle": 4711,
  "bus": 52.1000,
  "bus_valid": 1,
  "packs": [
    {
      "id": 1,
      "voltage": 52.2000,
      "current": -3.5000,
      "cell_sum": 52.0000,
      "soc": 55.0000,
      "avail_charge": 125.0000,
      "avail_discharge": -125.0000,
      "power_state": 2,
      "afe_state": 3,
      "faults": 0,
      "warnings": 0,
      "mos": 3,
      "balancing": 32,
      "valid": 1,
      "cells": [3.2500, "... 16 Werte ..."],
      "temps": [22.0000, "... 4 Werte ..."]
    }
  ]
}
```

| Feld | Bedeutung |
|---|---|
| `ts` | Unix-Zeit in Millisekunden aus dem Shared-Memory-Header |
| `cycle` | Zykluszähler von `bmsd` |
| `bus`, `bus_valid` | Gesamtbusspannung und Gültigkeit |
| `id` | Pack-Nummer (1-basiert) |
| `voltage` | Packspannung VBLK |
| `current` | Stringstrom, positiv = laden |
| `cell_sum` | Zellsumme (korrigiert beim Balancing) |
| `soc` | SOC des Strings in Prozent |
| `avail_charge`, `avail_discharge` | dynamische Stromlimits |
| `power_state`, `afe_state` | Zustände aus `bmsd` |
| `faults`, `warnings` | Bitmasken |
| `mos` | tatsächlich gesetzte MOSFET-Bits |
| `balancing` | Zellen mit aktivem Balancer |
| `valid` | Messwerte gültig |
| `cells` | 16 Zellspannungen in Volt |
| `temps` | 4 NTC-Temperaturen in °C |

Nicht-endliche Messwerte werden als JSON `null` übertragen.

## Test

Unit-Test mit einem eingebauten Fake-Broker (CONNECT, PUBLISH, DISCONNECT,
Wiederverbindung nach einem Ausfall):

```sh
make -C bmsmonitord test
```

Manuell mit einem Broker auf dem Entwicklungsrechner:

```sh
mosquitto -v
mosquitto_sub -h 127.0.0.1 -t 'bms/measurements' -v
# in config/bms.json system.mqtt.enabled = true setzen, make config,
# bmsd und bmsmonitord starten
```

Der Test `test_unreachable_discards` prüft, dass bei geschlossenem Port der
Puffer verworfen wird und kein Retry stattfindet. `test_reconnect` startet
den Broker erst nach einem fehlgeschlagenen Versuch und prüft, dass die
Verbindung nach `reconnect_s` automatisch wieder aufgebaut wird.
