#ifndef BMS_CALIB_H
#define BMS_CALIB_H

#include <stddef.h>

#include "bms/common.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Dreipunkt-Kalibrierung der Strommessung (AN2022-06).
 *
 * Gemessen wird je Punkt der unkalibrierte Wert (bms_pack_pdo.current_raw
 * bzw. fast_current_raw) und der Referenzwert eines kalibrierten Messgeraets.
 * Die Ausgleichsgerade y = gain * x + offset wird anschliessend in die
 * Konfiguration uebernommen (Block "Calibration").
 */
typedef struct {
    double raw;
    double ref;
} bms_calib_point;

#define BMS_CALIB_MIN_POINTS 2
#define BMS_CALIB_RECOMMENDED_POINTS 3

/**
 * Lineare Regression y = gain * x + offset.
 *
 * Rueckgabe:
 *   BMS_OK        mindestens BMS_CALIB_MIN_POINTS gueltige Punkte
 *   BMS_ERR_ARG   ungueltige Parameter oder nicht-endliche Werte
 *   BMS_ERR_RANGE zu wenig Streuung in x (alle Punkte gleich)
 *
 * `max_residual` (optional) erhaelt den groessten Betragsfehler in y.
 */
int bms_calib_fit(const bms_calib_point *points, size_t count, double *gain,
                  double *offset, double *max_residual);

/**
 * Prueft die Messpunkte ohne die Koeffizienten zu berechnen. Nützlich, um
 * dem Bediener frühzeitig zu sagen, dass ein Punkt unbrauchbar ist.
 */
int bms_calib_points_ok(const bms_calib_point *points, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* BMS_CALIB_H */
