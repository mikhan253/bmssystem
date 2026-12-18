#include "bms/calib.h"

#include <math.h>

/* Kleinste akzeptierte Streuung der Rohwerte. Verhindert eine Kalibrierung
 * aus drei fast identischen Punkten (dann waere der Gain beliebig). */
#define BMS_CALIB_MIN_SPREAD 1e-3

static int points_valid(const bms_calib_point *points, size_t count)
{
    if (!points || count < BMS_CALIB_MIN_POINTS)
        return 0;
    for (size_t i = 0; i < count; i++) {
        if (!isfinite(points[i].raw) || !isfinite(points[i].ref))
            return 0;
    }
    return 1;
}

int bms_calib_points_ok(const bms_calib_point *points, size_t count)
{
    if (!points_valid(points, count))
        return BMS_ERR_ARG;

    double lo = points[0].raw;
    double hi = points[0].raw;
    for (size_t i = 1; i < count; i++) {
        if (points[i].raw < lo)
            lo = points[i].raw;
        if (points[i].raw > hi)
            hi = points[i].raw;
    }
    return (hi - lo) >= BMS_CALIB_MIN_SPREAD ? BMS_OK : BMS_ERR_RANGE;
}

int bms_calib_fit(const bms_calib_point *points, size_t count, double *gain,
                  double *offset, double *max_residual)
{
    int rc = bms_calib_points_ok(points, count);
    if (rc != BMS_OK)
        return rc;

    double sx = 0.0;
    double sy = 0.0;
    double sxx = 0.0;
    double sxy = 0.0;
    for (size_t i = 0; i < count; i++) {
        sx += points[i].raw;
        sy += points[i].ref;
        sxx += points[i].raw * points[i].raw;
        sxy += points[i].raw * points[i].ref;
    }

    double n = (double)count;
    double den = n * sxx - sx * sx;
    if (fabs(den) < 1e-12)
        return BMS_ERR_RANGE;

    double g = (n * sxy - sx * sy) / den;
    double o = (sy - g * sx) / n;
    if (!isfinite(g) || !isfinite(o) || fabs(g) < 1e-9)
        return BMS_ERR_RANGE;

    if (max_residual) {
        double worst = 0.0;
        for (size_t i = 0; i < count; i++) {
            double r = fabs(points[i].raw * g + o - points[i].ref);
            if (r > worst)
                worst = r;
        }
        *max_residual = worst;
    }
    if (gain)
        *gain = g;
    if (offset)
        *offset = o;
    return BMS_OK;
}
