# Kalibrierung der Strommessung

Die Strommessung des PB7170 hat zwei Pfade:

| Pfad | Register | Verwendung | Konfigurationsfeld |
|---|---|---|---|
| CADC | `CC0` (0x84) | langsame, hochgenaue Messung (Periode einstellbar: 62,5/125/250 ms) | `Calibration.current_gain/offset` |
| VADC | `CURRENT` (0x9F) | schnelle Messung für Schutzfunktionen | `Calibration.fast_current_gain/offset` |

Beide Pfade werden getrennt kalibriert. Die Kalibrierung korrigiert nur den
festen Gain-/Offset-Fehler der Platine (Shunt-Toleranz, Verstärker,
Bauteiltoleranzen), nicht die Physik des Shunts.

Grundlage: AN2022-06 „PB7170 板级校正和测量“ (Platine-Kalibrierung und
Messung). Die Note empfiehlt drei Punkte: je einen bei etwa +100 mV, 0 mV und
−100 mV Spannungsabfall am Shunt.

## 1. Voraussetzungen

- `bmsd` läuft mit der Zielkonfiguration, alle Strings sind verbunden und im
  Zustand `RUN`.
- Die MOSFETs sind freigegeben (`bmscli discharge on --all` bzw.
  `charge on --all`), damit überhaupt Strom fließt.
- Ein kalibriertes Referenzmessgerät (Zangenamperemeter oder Shunt-Messgerät)
  mit einer Auflösung von mindestens 0,1 A.
- Eine einstellbare Last- bzw. Ladequelle, mit der sich mindestens zwei
  deutlich verschiedene Ströme (*Empfehlung*: etwa ±0,5 × Nennstrom) sicher
  anfahren lassen.
- Die Kalibrierung wird **pro String** durchgeführt, weil jeder String einen
  eigenen Shunt und eigene Verstärkung hat.

> Sicherheit: Während der Kalibrierung laufen die normalen Schutzfunktionen
> (OV, UV, OC) weiter. Die Ströme trotzdem langsam und innerhalb der
> Datenblattgrenzen anfahren.

## 2. Ablauf

### 2.1 Drei Punkte anfahren

Für jeden Punkt:

1. Strom auf den gewünschten Wert einstellen und mindestens 10 s warten,
   damit sich die Regelung und der RC-Filter des AFE einschwingen.
2. Den tatsächlichen Strom am Referenzmessgerät ablesen.
3. In `bmscli calib` den abgelesenen Wert eingeben. Das Werkzeug mittelt
   anschließend mehrere AFE-Zyklen (`--samples`, Standard 20).

Empfohlene Punkte:

| Punkt | Strom | Zweck |
|---|---|---|
| 1 | 0 A (MOSFETs aus oder Last 0) | Offset |
| 2 | ca. +0,5 × Nennstrom (Laden) | Gain positiv |
| 3 | ca. −0,5 × Nennstrom (Entladen) | Gain negativ, Vorzeichenprüfung |

Zwei Punkte genügen mathematisch; drei Punkte decken Nichtlinearitäten auf
und liefern eine Kontrollgröße (maximale Abweichung).

### 2.2 Werkzeug starten

```sh
bmscli calib --pack 1 --samples 20 --interval 100
```

- `--pack N` – String 1…6 (Standard 1)
- `--samples N` – Anzahl gemittelter Zyklen pro Punkt
- `--interval MS` – Abstand zwischen den Abtastungen

Das Werkzeug fragt nacheinander die Referenzwerte ab. Eine leere Eingabe
bedeutet 0 A, `q` beendet die Messreihe (mindestens zwei Punkte nötig).

Ausgabe (Beispiel):

```text
=== Stromkalibrierung Pack 1 (String 1) ===
...
  Punkt 1: Referenz 0.000 A, messe 20 Werte ... CADC 0.012 A, VADC 0.031 A
  Punkt 2: Referenz 62.500 A, messe 20 Werte ... CADC 62.841 A, VADC 62.905 A
  Punkt 3: Referenz -62.500 A, messe 20 Werte ... CADC -62.377 A, VADC -62.318 A

CADC: gain=0.998253 offset=-0.1584 A (max. Abweichung 0.146 A)
VADC: gain=0.998214 offset=-0.2057 A (max. Abweichung 0.175 A)
```

### 2.3 Ergebnis übernehmen

Das Werkzeug gibt einen fertigen JSON-Block aus. Er gehört in die
Pack-Definition des jeweiligen Strings in `config/bms.json` bzw.
`config/bms_mb31.json` (Index in `packs[]` ist `pack − 1`):

```json
"packs": [
  {
    "name": "String 1",
    "afe_index": 0,
    "Calibration": {
      "current_gain": 0.998253,
      "current_offset": -0.158400,
      "fast_current_gain": 0.998214,
      "fast_current_offset": -0.205700
    }
  }
]
```

Danach:

```sh
make config          # erzeugt build/config/pack0.bin neu
bmsd neu starten     # bmsd liest die Binärkonfiguration beim Start
```

Die Kalibrierwerte stecken in der Pack-Konfiguration (`packN.bin`) und werden
von `bmsd` beim Start geladen. Ein Neustart von `bmswebd`/`bmsmonitord` ist
nicht nötig.

## 3. Wie gerechnet wird

Der unkalibrierte Messwert `x` und der Referenzwert `y` werden über eine
Ausgleichsgerade verbunden:

```text
y = gain · x + offset
```

`bms_calib_fit()` (`core/src/calib.c`) berechnet die Koeffizienten mit der
Methode der kleinsten Quadrate:

```text
        n·Σ(x·y) − Σx·Σy
gain = ───────────────────
         n·Σ(x²) − (Σx)²

offset = (Σy − gain·Σx) / n
```

Die Regression lehnt Messreihen ab, deren Rohwerte weniger als 1 mA
auseinanderliegen (sonst wäre der Gain beliebig). Die maximale Abweichung
`max_residual` ist ein Maß für die Messqualität: bleibt sie im Bereich der
Referenzmessung (typisch < 1 % vom Nennstrom), ist die Kalibrierung
brauchbar. Deutlich größere Werte deuten auf eine veränderte Last während
der Mittelung hin.

`bmsd` wendet die Kalibrierung in `bms_afe_convert()` an:

```text
current      = current_raw · current_gain + current_offset
fast_current = fast_current_raw · fast_current_gain + fast_current_offset
```

`current_raw` und `fast_current_raw` stehen im PDO (Shared Memory) zur
Verfügung, damit die Rohwerte auch nachträglich geprüft werden können.
`bmscli status` zeigt nur den kalibrierten `fast_current`; die Rohwerte
stehen dort nicht.

## 4. Kontrolle

Nach dem Neustart:

```sh
bmscli status
```

- Bei bekanntem Strom muss der angezeigte Wert innerhalb der
  Referenzmessgenauigkeit liegen.
- Vorzeichen prüfen: Laden positiv, Entladen negativ. Ein **negativer**
  Gain bedeutet, dass der Shunt verkehrt gepolt angeschlossen ist; die
  Kalibrierung korrigiert das Vorzeichen rechnerisch, die Verkabelung sollte
  trotzdem geprüft werden.
- Ein Sprung zwischen `current` und `fast_current` von mehr als einigen
  Prozent deutet auf einen der beiden fehlerhaft kalibrierten Pfade hin.

Die zugehörigen Prüfschritte im Testplan sind T2-10 und T2-11.

## 5. Spannungsmessungen

Für `pack_voltage`, `cell_sum_voltage` und die Zellspannungen gibt es
dieselben Gain-/Offset-Felder. Sie werden mit einem kalibrierten Multimeter
an zwei Punkten abgeglichen:

1. `bmscli status` zeigt `pack_voltage` und die Zellspannungen.
2. Bei zwei möglichst weit auseinanderliegenden Spannungen jeweils den
   Istwert (*Ist*) und den Sollwert (*Soll*) notieren.
3. `gain = (Soll₂ − Soll₁) / (Ist₂ − Ist₁)` und
   `offset = Soll₁ − gain · Ist₁` in `Calibration` eintragen (für Zellen als
   Array).

Für die Zellspannungen ist der Aufwand pro Zelle hoch; in der Praxis genügt
oft ein gemeinsamer Faktor über alle Zellen (`cell_gain[16]` gleich belegen).
