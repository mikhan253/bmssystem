#ifndef BMS_SIM_H
#define BMS_SIM_H

#include <stddef.h>
#include <stdint.h>

#include "bms/afe.h"
#include "bms/common.h"
#include "bms/config.h"

#if BMS_WITH_SIM

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bms_sim bms_sim;

typedef enum {
    BMS_SIM_FAULT_NONE = 0,
    BMS_SIM_FAULT_OVERTEMP,
    BMS_SIM_FAULT_CELL_UV,
    BMS_SIM_FAULT_CELL_OV,
    BMS_SIM_FAULT_WIREBREAK,
    BMS_SIM_FAULT_WIREBREAK_TOP,
    BMS_SIM_FAULT_COMM,
    BMS_SIM_FAULT_BUS_INVALID,
    /* CS-Umschaltung auf den zweiten String (Index 1) scheitert im
     * laufenden Betrieb (Details in sim.c). */
    BMS_SIM_FAULT_MUX
} bms_sim_fault;

/**
 * Erzeugt eine Simulation für `pack_count` Strings. Die Konfiguration wird
 * kopiert; der Aufrufer behält seine Daten.
 */
bms_sim *bms_sim_create(const bms_global_config *global,
                        const bms_pack_config *packs, uint32_t pack_count,
                        uint32_t seed, char *err, size_t err_len);
void bms_sim_destroy(bms_sim *sim);

/* Füllt eine Transportstruktur, die auf die Simulation zeigt. */
int bms_sim_transport(bms_sim *sim, bms_afe_transport *out);

/* Ein Simulationsschritt (vor dem AFE-Zyklus aufrufen). */
void bms_sim_step(bms_sim *sim, float dt_s);

/* Busspannung wie vom IIO-ADC. */
int bms_sim_bus_voltage(bms_sim *sim, float *voltage);

/* Dynamisches Last-/PV-Profil mit Rauschen ein-/ausschalten. Der
 * Summenstrom schwankt dann und wechselt das Vorzeichen. */
void bms_sim_set_profile(bms_sim *sim, int enabled);

/* Mittlere Netzbuslast in A (positiv = entladen). Im Profilbetrieb ist
 * dieser Wert der Mittelwert, um den Last und PV-Ertrag schwanken. */
void bms_sim_set_load(bms_sim *sim, float amps);

void bms_sim_set_fault(bms_sim *sim, bms_sim_fault fault);

float bms_sim_true_soc(const bms_sim *sim, uint32_t pack);
float bms_sim_pack_voltage(const bms_sim *sim, uint32_t pack);
float bms_sim_pack_current(const bms_sim *sim, uint32_t pack);
float bms_sim_bus(const bms_sim *sim);

#ifdef __cplusplus
}
#endif

#endif /* BMS_WITH_SIM */

#endif /* BMS_SIM_H */
