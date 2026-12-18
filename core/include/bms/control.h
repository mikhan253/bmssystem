#ifndef BMS_CONTROL_H
#define BMS_CONTROL_H

#include <stdint.h>

#include "bms/afe.h"
#include "bms/config.h"
#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Laufzeitkontext eines Strings (nicht im Shared Memory). */
typedef struct {
    bms_afe_state afe_state;
    bms_power_state power_state;

    uint32_t latched_faults;
    uint32_t active_faults;
    uint32_t warnings;

    uint32_t desired_charge;
    uint32_t desired_discharge;
    uint32_t mos_bits;
    uint32_t mos_bits_written;
    uint32_t balancing_mask;
    uint32_t balance_mask_written;

    uint32_t diag_step;
    uint32_t diag_result;
    uint64_t diag_step_ms;
    uint32_t consecutive_spi_errors;
    uint32_t total_spi_errors;

    uint32_t last_sch_cnt;
    uint32_t sch_cnt_valid;
    uint64_t last_sch_change_ms;

    /* 250-ms-Raster: 5-Bit-SCH_CNT / 4 = Block 0..7. */
    uint32_t last_block;
    uint32_t block_valid;
    uint32_t block_settle_guard; /* Blockgrenze um eine Frame verschieben */
    uint32_t measurement_valid;

    uint32_t charge_limit_blocked;   /* Ladepfad wegen 0-A-Temperaturlimit offen */
    uint64_t sw_oc_block_until_ms;   /* Wiedereinschaltpause nach SW-OC */

    float precharge_i2t;
    uint64_t precharge_start_ms;
    uint64_t bus_invalid_since_ms;
} bms_pack_runtime;

typedef struct {
    uint32_t active;
    uint32_t latched;
    uint32_t warnings;
} bms_fault_state;

void bms_runtime_init(bms_pack_runtime *rt);
void bms_runtime_to_pdo(const bms_pack_runtime *rt, bms_pack_pdo *pdo);

/**
 * Blockweise Messsatz-Erkennung: block = sch_cnt >> 2 (0..7). Der 5-Bit-
 * Zähler läuft 0..31, 32 ist durch 4 teilbar; der Wrap passt daher zum
 * 250-ms-Raster.
 *
 * Rückgabe 1 = Messwerte lesen. *sets enthält die Anzahl der Messsätze seit
 * der letzten Buchung: 0 = erster Satz (nur Referenz), 1 = Normalfall,
 * >1 = Sätze fehlen. Der Aufruf bucht den Block NICHT: erst nach einem
 * erfolgreichen Lesen bucht bms_measurement_commit() den Block. Schlägt das
 * Lesen fehl, liefert der nächste Aufruf mit demselben sch_cnt erneut 1 und
 * derselbe Messblock wird wieder gelesen (kein verlorener Messsatz).
 */
int bms_measurement_step(bms_pack_runtime *rt, uint32_t sch_cnt,
                         uint32_t *sets);

/* Bucht den zu sch_cnt gehörenden Messblock nach erfolgreichem Lesen. */
void bms_measurement_commit(bms_pack_runtime *rt, uint32_t sch_cnt);

/* Hardware-Alarme des PB7170 in die BMS-Fehlerbits übersetzen. */
uint32_t bms_faults_from_hw(uint32_t alert_flags, uint32_t alert_state,
                            uint32_t alert_cells, uint32_t alert_aux,
                            uint32_t *warnings);

/**
 * Ermittelt, welche ALRT_FLG-Ereignisse der Daemon selbst loeschen darf
 * (Rueckgabe als Flags-Maske, FLG1 in den oberen 16 Bit). Der AFE verlaesst
 * einen Schutz-Zustand nur, wenn die Software die Flags loescht und die MOS
 * erneut freigibt; deshalb muss der Daemon selbstheilende Ereignisse
 * zuruecknehmen. Solange noch ein Live-Schutzbit (ALRT_STAT) oder ein
 * AUXIN-/Zellalarm ansteht, wird nichts geloescht, und harte Flags bleiben
 * grundsaetzlich bis zur Quittierung stehen.
 */
uint32_t bms_ackable_alert_flags(uint32_t alert_flags, uint32_t alert_state,
                                 uint32_t alert_cells, uint32_t alert_aux);

/**
 * Bewertet Messwerte und Hardwarestatus. `previous_latched` wird
 * beibehalten, neue sicherheitsrelevante Fehler werden hinzugefügt.
 */
void bms_evaluate_faults(const bms_pack_pdo *pdo,
                         const bms_pack_config *cfg,
                         const bms_global_config *global,
                         uint32_t previous_latched,
                         bms_fault_state *out);

/**
 * Aktualisiert den Vorlade-I2t-Integrator.
 * precharge_active: es fließt Strom über den Vorladewiderstand.
 */
void bms_update_i2t(bms_pack_runtime *rt, const bms_pack_config *cfg,
                    float current_a, float dt_s);

/**
 * Berechnet die verfügbaren Lade-/Entladeströme aus Temperatur und
 * MOSFET-Zustand. discharge_current ist negativ.
 */
void bms_compute_limits(const bms_pack_config *cfg, const bms_pack_pdo *pdo,
                        int charge_path_on, int discharge_path_on,
                        float *charge_out, float *discharge_out,
                        uint32_t *warnings);

/** Ermittelt die Zellen, die passiv entladen werden sollen. */
uint32_t bms_balancing_mask(const bms_pack_config *cfg, const bms_pack_pdo *pdo);

/**
 * Rechnet den Spannungsabfall der geteilten Mess-/Balancer-Leitungen heraus.
 * Der Balancerstrom einer Zelle ist I = U_mess / R_balancer; er verursacht
 * an den beiden zugehoerigen Zellabgriffen einen Spannungsabfall. Weil
 * benachbarte Zellen sich einen Abgriff teilen, beeinflusst der Balancer
 * einer Zelle auch die Messung der Zelle darueber und darunter.
 * line_resistance_ohm hat cell_count + 1 Werte (Abgriffe C0..C<cell_count>).
 * Rueckgabe: gesamte addierte Spannung (fuer die Zellsumme) oder 0, wenn
 * keine Korrektur aktiv ist.
 */
float bms_correct_balancing_cells(float *cells, uint32_t cell_count,
                                  uint32_t balancing_mask,
                                  float balancer_resistance_ohm,
                                  const float *line_resistance_ohm);

/**
 * Schritt der Lade-/Entlade-Zustandsmaschine. Aktualisiert
 * power_state, mos_bits und precharge_i2t.
 * Eine ungültige Busspannung verhindert den Übergang nach ON; die Vorladung
 * bleibt aktiv (Black-Start) und endet nach dem Vorlade-Timeout mit
 * BMS_FAULT_BUS_VOLTAGE_INVALID.
 * Ein Temperaturlimit von 0 A öffnet nur den Ladepfad; die Freigabe erfolgt
 * mit 2 K Hysterese.
 */
void bms_power_step(bms_pack_runtime *rt, bms_pack_pdo *pdo,
                    const bms_pack_config *cfg, const bms_global_config *global,
                    float bus_voltage, int bus_valid, uint64_t now_ms,
                    float dt_s);

/* Richtungsabhängige Sperren aus Fehlerbits. */
void bms_direction_blocks(uint32_t faults, int *charge_blocked,
                          int *discharge_blocked, int *fatal);

/**
 * Verarbeitet einen Messzyklus eines Strings vollständig in der richtigen
 * Reihenfolge: Fehlerbewertung, Stromlimits, Lade-/Entlade-FSM, Balancing.
 * Aktualisiert `rt` und `pdo`.
 *
 * Rückgabe 1 bedeutet: ein AFE-Lebenszyklusfehler ist aktiv, der Aufrufer
 * muss die Ausgänge sicher abschalten (bms_afe_safe). Sonst 0.
 */
int bms_pack_update(bms_pack_runtime *rt, bms_pack_pdo *pdo,
                    const bms_pack_config *cfg,
                    const bms_global_config *global,
                    float bus_voltage, int bus_valid, uint64_t now_ms,
                    float frame_dt);

/* Quittiert latchende Fehler und setzt die Leistungsstufe zurück. */
void bms_clear_faults(bms_pack_runtime *rt);

/* Prüft, ob ein Pack nach dem Start verbunden werden darf. */
int bms_bus_ready(const bms_global_config *global, float bus_voltage,
                  int bus_valid);

#ifdef __cplusplus
}
#endif

#endif /* BMS_CONTROL_H */
