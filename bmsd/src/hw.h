#ifndef BMSD_HW_H
#define BMSD_HW_H

#include <stddef.h>
#include <stdint.h>

#include "bms/afe.h"
#include "bms/config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bms_hw bms_hw;

/**
 * Öffnet SPI und CS-GPIO. Ohne BMS_WITH_GPIO (Host-Build) schlägt dies
 * fehl; dann muss die Simulation verwendet werden.
 */
int bms_hw_open(bms_hw **out, const bms_global_config *global,
                const bms_pack_config *packs, uint32_t pack_count, char *err,
                size_t err_len);
void bms_hw_close(bms_hw *hw);

void bms_hw_transport(bms_hw *hw, bms_afe_transport *out);

/**
 * Liest die ALERT-Rückmeldeleitungen (aktiv low). Bit i in mask ist gesetzt,
 * wenn String i einen Alarm meldet. Ohne konfigurierte Leitungen bleibt die
 * Maske 0.
 */
int bms_hw_alert_lines(bms_hw *hw, uint32_t *mask);

/**
 * Liest die Busspannung über IIO. Rückgabe 0 = gültig, sonst Fehler.
 */
int bms_hw_bus_voltage(bms_hw *hw, const bms_global_config *global,
                       float *voltage);

#ifdef __cplusplus
}
#endif

#endif /* BMSD_HW_H */
