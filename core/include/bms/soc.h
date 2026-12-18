#ifndef BMS_SOC_H
#define BMS_SOC_H

#include <stdint.h>

#include "bms/config.h"
#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * SOC-Schätzung pro Batteriepack (LiFePO4).
 *
 * - Primär: Coulomb-Zählung. Der vom AFE gemessene Strom wird über die Zeit
 *   integriert und mit der Nennkapazität in eine SOC-Änderung umgerechnet.
 * - Korrektur: Ein tatsächlich voller Ladezustand wird anhand von Spannung,
 *   Strom und Temperatur erkannt. Hält der Zustand eine Haltezeit lang an,
 *   wird der SOC auf 100 % neu synchronisiert. Damit werden Zählfehler und
 *   Kapazitätsdrift korrigiert.
 * - Nur zur Initialisierung ohne gespeicherten Zustand: Der SOC wird einmalig
 *   aus der OCV-Kennlinie geschätzt.
 *
 * Der SOC wird pro String geführt, nicht pro Zelle.
 * Vorzeichen: Strom > 0 lädt, Strom < 0 entlädt.
 */

/* Rückgabe von bms_soc_update(). */
enum {
    BMS_SOC_SYNC_NONE = 0,
    BMS_SOC_SYNC_FULL = 1 /* voller Ladeendpunkt erkannt, SOC = 100 % */
};

typedef struct {
    float nominal_capacity_ah;
    float ocv_soc[BMS_SOC_TABLE_SIZE];
    float ocv_voltage[BMS_SOC_TABLE_SIZE];
    float full_cell_voltage_v;
    float full_charge_current_a;
    float full_min_temp_c;
    float full_max_temp_c;
    float full_hold_s;
} bms_soc_model;

void bms_soc_model_init(bms_soc_model *model, const bms_pack_config *cfg);

/* Initialisiert den persistenten Zustand. Ohne gespeicherten Zustand wird der
 * SOC einmalig aus der mittleren Zellspannung (OCV-Kennlinie) geschätzt. */
void bms_soc_persist_init(bms_pack_persist *p, const bms_soc_model *model,
                          const float *cell_voltage, uint32_t cell_count);

/* Ein Zeitschritt für ein Pack. cell_voltage enthält cell_count gültige
 * Zellspannungen, temperature temp_count gültige NTC-Werte.
 * Rückgabe: BMS_SOC_SYNC_NONE oder BMS_SOC_SYNC_FULL. */
int bms_soc_update(bms_soc_model *model, bms_pack_persist *p, float current_a,
                   float dt_s, const float *cell_voltage, uint32_t cell_count,
                   const float *temperature, uint32_t temp_count);

/* Tabelleninterpolation (für Tests und Anzeige). */
float bms_soc_ocv_from_soc(const bms_soc_model *model, float soc);
float bms_soc_from_ocv(const bms_soc_model *model, float ocv);

double bms_soc_pack_soc(const bms_pack_persist *p);
float bms_soc_total_capacity_ah(const bms_soc_model *model);
float bms_soc_available_capacity_ah(const bms_soc_model *model,
                                    const bms_pack_persist *p);

#ifdef __cplusplus
}
#endif

#endif /* BMS_SOC_H */
