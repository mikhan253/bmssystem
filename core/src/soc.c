#include "bms/soc.h"

#include <math.h>
#include <string.h>

#include "bms/util.h"

/* Gültigkeitsbereich der Messwerte für den vollen Ladeendpunkt. */
#define SOC_CELL_VOLTAGE_MIN 0.5f
#define SOC_CELL_VOLTAGE_MAX 5.0f
#define SOC_TEMP_MIN_C -40.0f
#define SOC_TEMP_MAX_C 125.0f
#define SOC_CURRENT_MAX_A 2000.0f

/* Unterhalb dieser Stromschwelle wird nicht integriert. Der CADC-Offset
 * liegt bei etwa 0,1 A; ohne Totzone wuerde er den SOC ueber Tage driften
 * lassen. */
#define SOC_CURRENT_DEADBAND_A 0.1f

void bms_soc_model_init(bms_soc_model *model, const bms_pack_config *cfg)
{
    if (!model || !cfg)
        return;
    memset(model, 0, sizeof(*model));
    model->nominal_capacity_ah = cfg->nominal_capacity_ah;
    for (unsigned i = 0; i < BMS_SOC_TABLE_SIZE; i++) {
        model->ocv_soc[i] = cfg->soc_ocv_soc[i];
        model->ocv_voltage[i] = cfg->soc_ocv_voltage[i];
    }
    model->full_cell_voltage_v = cfg->soc_full_cell_voltage_v;
    model->full_charge_current_a = cfg->soc_full_charge_current_a;
    model->full_min_temp_c = cfg->soc_full_min_temp_c;
    model->full_max_temp_c = cfg->soc_full_max_temp_c;
    model->full_hold_s = cfg->soc_full_hold_s;
}

float bms_soc_ocv_from_soc(const bms_soc_model *model, float soc)
{
    if (!model)
        return 0.0f;
    return bms_interpolate(model->ocv_soc, model->ocv_voltage,
                           BMS_SOC_TABLE_SIZE, soc);
}

float bms_soc_from_ocv(const bms_soc_model *model, float ocv)
{
    if (!model)
        return 0.0f;
    /* Umkehrung: SOC als Funktion der Spannung. */
    return bms_interpolate(model->ocv_voltage, model->ocv_soc,
                           BMS_SOC_TABLE_SIZE, ocv);
}

void bms_soc_persist_init(bms_pack_persist *p, const bms_soc_model *model,
                          const float *cell_voltage, uint32_t cell_count)
{
    if (!p || !model)
        return;
    memset(p, 0, sizeof(*p));
    p->version = BMS_STATE_VERSION;

    if (cell_count > BMS_CELLS_PER_PACK)
        cell_count = BMS_CELLS_PER_PACK;

    /* Startwert aus der OCV-Kennlinie: nur ein Ausgangspunkt, bis der nächste
     * volle Ladeendpunkt den SOC neu synchronisiert. */
    float sum = 0.0f;
    uint32_t valid = 0;
    for (uint32_t i = 0; i < cell_count; i++) {
        if (cell_voltage &&
            bms_float_valid(cell_voltage[i], SOC_CELL_VOLTAGE_MIN,
                            SOC_CELL_VOLTAGE_MAX)) {
            sum += cell_voltage[i];
            valid++;
        }
    }
    float soc = valid > 0 ? bms_soc_from_ocv(model, sum / (float)valid) : 50.0f;
    p->soc = bms_clampd((double)soc, 0.0, 100.0);
    p->initialized = 1;
}

/* Prüft, ob die Messwerte einen tatsächlich vollen Ladezustand belegen:
 * Ladestrom im Taperbereich, mittlere Zellspannung auf Vollniveau und alle
 * Temperaturen im erlaubten Fenster. */
static int full_charge_criteria(const bms_soc_model *model, float current_a,
                                const float *cell_voltage, uint32_t cell_count,
                                const float *temperature, uint32_t temp_count)
{
    if (model->full_hold_s <= 0.0f)
        return 0;
    /* Es muss tatsächlich geladen werden; ohne Ladestrom lässt sich der
     * Ladeendpunkt nicht sicher erkennen. */
    if (!(current_a > 0.0f && current_a <= model->full_charge_current_a))
        return 0;
    if (!cell_voltage || cell_count == 0 || cell_count > BMS_CELLS_PER_PACK)
        return 0;

    float sum = 0.0f;
    for (uint32_t i = 0; i < cell_count; i++) {
        if (!bms_float_valid(cell_voltage[i], SOC_CELL_VOLTAGE_MIN,
                             SOC_CELL_VOLTAGE_MAX))
            return 0;
        sum += cell_voltage[i];
    }
    if (sum / (float)cell_count < model->full_cell_voltage_v)
        return 0;

    if (!temperature || temp_count == 0)
        return 0;
    if (temp_count > BMS_NTC_PER_PACK)
        temp_count = BMS_NTC_PER_PACK;
    for (uint32_t i = 0; i < temp_count; i++) {
        if (!bms_float_valid(temperature[i], SOC_TEMP_MIN_C, SOC_TEMP_MAX_C))
            return 0;
        if (temperature[i] < model->full_min_temp_c ||
            temperature[i] > model->full_max_temp_c)
            return 0;
    }
    return 1;
}

int bms_soc_update(bms_soc_model *model, bms_pack_persist *p, float current_a,
                   float dt_s, const float *cell_voltage, uint32_t cell_count,
                   const float *temperature, uint32_t temp_count)
{
    if (!model || !p || model->nominal_capacity_ah <= 0.0f || dt_s <= 0.0f)
        return BMS_SOC_SYNC_NONE;

    if (!p->initialized) {
        bms_soc_persist_init(p, model, cell_voltage, cell_count);
        return BMS_SOC_SYNC_NONE;
    }
    if (!bms_float_valid(current_a, -SOC_CURRENT_MAX_A, SOC_CURRENT_MAX_A))
        return BMS_SOC_SYNC_NONE;

    /* In double rechnen: float32 verliert bei SOC > 64 % bereits einen
     * Strom von 0,17 A voellig, und der Durchsatz friert nach wenigen
     * Vollzyklen ein. */
    double dt_h = (double)dt_s / 3600.0;
    double effective_a =
        fabs(current_a) < (double)SOC_CURRENT_DEADBAND_A ? 0.0 : (double)current_a;

    /* Primäre Schätzung: Coulomb-Zählung. */
    double delta_soc =
        effective_a * dt_h / (double)model->nominal_capacity_ah * 100.0;
    p->soc = bms_clampd(p->soc + delta_soc, 0.0, 100.0);

    p->throughput_ah += fabs(effective_a) * dt_h;
    p->cycle_count =
        p->throughput_ah / (2.0 * (double)model->nominal_capacity_ah);

    /* Korrektur: Neusynchronisation am vollen Ladeendpunkt. */
    if (!full_charge_criteria(model, current_a, cell_voltage, cell_count,
                              temperature, temp_count)) {
        p->full_timer_s = 0.0f;
        p->full_synced = 0;
        return BMS_SOC_SYNC_NONE;
    }

    /* Im laufenden Ladeabschnitt wird nur einmal synchronisiert; der Zähler
     * bleibt dann auf 0, bis die Kriterien wieder verlassen werden. */
    if (p->full_synced) {
        p->full_timer_s = 0.0f;
        return BMS_SOC_SYNC_NONE;
    }

    p->full_timer_s += (double)dt_s;
    if (p->full_timer_s < (double)model->full_hold_s)
        return BMS_SOC_SYNC_NONE;

    p->soc = 100.0f;
    p->full_timer_s = 0.0f;
    p->full_synced = 1;
    return BMS_SOC_SYNC_FULL;
}

double bms_soc_pack_soc(const bms_pack_persist *p)
{
    return p ? p->soc : 0.0;
}

float bms_soc_total_capacity_ah(const bms_soc_model *model)
{
    return model ? model->nominal_capacity_ah : 0.0f;
}

float bms_soc_available_capacity_ah(const bms_soc_model *model,
                                    const bms_pack_persist *p)
{
    return bms_soc_total_capacity_ah(model) * (bms_soc_pack_soc(p) / 100.0f);
}
