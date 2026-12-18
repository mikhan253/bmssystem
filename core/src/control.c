#include "bms/control.h"

#include <math.h>
#include <string.h>

#include "bms/util.h"

/* Temperatur-Hysterese: Sie gilt sowohl fuer die Warnschwellen als auch fuer
 * das Wiederfreigeben des Ladepfads nach einem 0-A-Limit. */
#define TEMPERATURE_HYSTERESIS_C 2.0f

/* Selbstheilende Fehler: Sie blockieren nur die betroffene Richtung und
 * verschwinden mit Hysterese, sobald die Ursache weg ist. Alles andere wird
 * gelatcht und bleibt bis zur Quittierung stehen. */
#define BMS_FAULT_SELF_HEALING_MASK                                      \
    (BMS_FAULT_CELL_OVER_VOLTAGE | BMS_FAULT_CELL_UNDER_VOLTAGE |        \
     BMS_FAULT_PACK_OVER_VOLTAGE | BMS_FAULT_PACK_UNDER_VOLTAGE |        \
     BMS_FAULT_PACK_OVER_TEMP | BMS_FAULT_PACK_UNDER_TEMP |              \
     BMS_FAULT_DIE_OVER_TEMP | BMS_FAULT_DIE_UNDER_TEMP |                \
     BMS_FAULT_HW_OVER_TEMP | BMS_FAULT_SW_OC_CHARGE |                   \
     BMS_FAULT_SW_OC_DISCHARGE)

/* Nach einem SW-Ueberstrom wird die Richtung fuer diese Zeit gesperrt.
 * Ohne diese Pause wuerde der String im Sekundenrhythmus wieder einschalten,
 * erneut ueberlastet und sofort wieder abschalten. */
#define SW_OC_RETRY_DELAY_MS 10000u

void bms_runtime_init(bms_pack_runtime *rt)
{
    if (!rt)
        return;
    memset(rt, 0, sizeof(*rt));
    rt->afe_state = BMS_AFE_PROBE;
    rt->power_state = BMS_POWER_OFF;
}

void bms_runtime_to_pdo(const bms_pack_runtime *rt, bms_pack_pdo *pdo)
{
    if (!rt || !pdo)
        return;
    pdo->afe_state = (uint32_t)rt->afe_state;
    pdo->power_state = (uint32_t)rt->power_state;
    pdo->faults = rt->active_faults;
    pdo->latched_faults = rt->latched_faults;
    pdo->warnings = rt->warnings;
    pdo->charge_requested = rt->desired_charge;
    pdo->discharge_requested = rt->desired_discharge;
    pdo->mosfet_status = rt->mos_bits;
    pdo->balancing_mask = rt->balancing_mask;
    pdo->spi_error_count = rt->total_spi_errors;
    pdo->spi_consecutive_errors = rt->consecutive_spi_errors;
    pdo->diag_result = rt->diag_result;
    pdo->precharge_i2t = rt->precharge_i2t;
}

uint32_t bms_faults_from_hw(uint32_t flags, uint32_t state, uint32_t cells,
                            uint32_t aux, uint32_t *warnings)
{
    uint32_t faults = 0;
    uint32_t warn = 0;

    if (flags & (1u << 0))   /* FLG_OCC */
        faults |= BMS_FAULT_HW_OC_CHARGE;
    if (flags & (1u << 1))   /* FLG_OCD */
        faults |= BMS_FAULT_HW_OC_DISCHARGE;
    if (flags & (1u << 2))   /* FLG_SCD */
        faults |= BMS_FAULT_HW_SHORT;
    /* Bit 3 = "Balancing durch Timer beendet" (FLG_BLSW_TO). Das ist ein
     * Abschlussereignis und kein Hinweis auf aktives Balancing. */
    if (flags & (1u << 7))   /* WDT overflow */
        faults |= BMS_FAULT_WATCHDOG;
    if (flags & (1u << 8))   /* External protection */
        faults |= BMS_FAULT_EXTERNAL_PROTECTION;
    if (flags & (1u << 9))   /* PVDD UV/OV */
        faults |= BMS_FAULT_CHIP_SUPPLY;
    if (flags & (1u << 10))  /* Cell UV */
        faults |= BMS_FAULT_CELL_UNDER_VOLTAGE;
    if (flags & (1u << 11))  /* Cell OV */
        faults |= BMS_FAULT_CELL_OVER_VOLTAGE;
    if (flags & (1u << 12))  /* FLG_LV: AFE verbietet das Laden */
        warn |= BMS_WARN_CHARGE_PROHIBIT_LV;
    if (flags & (1u << 13))  /* Thermal shutdown */
        faults |= BMS_FAULT_HW_OVER_TEMP;
    if (flags & (1u << 16))  /* SPI CRC */
        faults |= BMS_FAULT_COMM_ERROR;
    if (flags & (1u << 17))  /* Cell mismatch */
        faults |= BMS_FAULT_CELL_MISMATCH;
    if (flags & (1u << 22))  /* Die over temperature */
        faults |= BMS_FAULT_DIE_OVER_TEMP;
    if (flags & (1u << 23))  /* Die under temperature */
        faults |= BMS_FAULT_DIE_UNDER_TEMP;
    if (flags & (1u << 24))
        faults |= BMS_FAULT_PACK_UNDER_VOLTAGE;
    if (flags & (1u << 25))
        faults |= BMS_FAULT_PACK_OVER_VOLTAGE;
    if (flags & (1u << 28))
        faults |= BMS_FAULT_MEASUREMENT_INVALID;
    if (flags & (1u << 29))
        faults |= BMS_FAULT_MEASUREMENT_INVALID;

    if (state & (1u << 0))
        faults |= BMS_FAULT_HW_OC_CHARGE;
    if (state & (1u << 1))
        faults |= BMS_FAULT_HW_OC_DISCHARGE;
    if (state & (1u << 2))
        faults |= BMS_FAULT_HW_SHORT;
    if (state & (1u << 3))
        faults |= BMS_FAULT_CELL_UNDER_VOLTAGE;
    if (state & (1u << 4))
        faults |= BMS_FAULT_CELL_OVER_VOLTAGE;
    if (state & (1u << 5))
        faults |= BMS_FAULT_CHIP_SUPPLY;
    if (state & (1u << 14))
        faults |= BMS_FAULT_AFE_STATE_ERROR;
    if (state & (1u << 15))
        faults |= BMS_FAULT_AFE_STATE_ERROR;
    if (state & (1u << 16))
        faults |= BMS_FAULT_AFE_STATE_ERROR; /* VREF */
    if (state & (1u << 17))
        faults |= BMS_FAULT_AFE_STATE_ERROR; /* LVMUX */
    if (state & (1u << 18))
        faults |= BMS_FAULT_CHIP_SUPPLY;     /* AVDD */
    if (state & (1u << 19))
        faults |= BMS_FAULT_CHIP_SUPPLY;     /* DVDD */
    if (state & (1u << 20))
        faults |= BMS_FAULT_CELL_MISMATCH;
    if (state & (1u << 21))
        faults |= BMS_FAULT_DIE_UNDER_TEMP;
    if (state & (1u << 22))
        faults |= BMS_FAULT_DIE_OVER_TEMP;
    if (state & (1u << 23))
        faults |= BMS_FAULT_COMM_ERROR;
    if (state & (1u << 24))
        faults |= BMS_FAULT_AFE_STATE_ERROR; /* EEPROM CRC */
    if (state & (1u << 25))
        faults |= BMS_FAULT_PACK_UNDER_VOLTAGE;
    if (state & (1u << 26))
        faults |= BMS_FAULT_PACK_OVER_VOLTAGE;
    if (state & (1u << 31))
        faults |= BMS_FAULT_AFE_STATE_ERROR; /* clock abnormal */

    if (cells)
        faults |= BMS_FAULT_CELL_OVER_VOLTAGE | BMS_FAULT_CELL_UNDER_VOLTAGE;
    if (aux)
        faults |= BMS_FAULT_MEASUREMENT_INVALID;

    if (warnings)
        *warnings = warn;
    return faults;
}

uint32_t bms_ackable_alert_flags(uint32_t alert_flags, uint32_t alert_state,
                                 uint32_t alert_cells, uint32_t alert_aux)
{
    /* Der AFE haelt einen Schutz-Zustand, bis die Software das Ereignis-Flag
     * loescht (Datenblatt 10.8). Das Loeschen ist deshalb Teil der
     * Schutzlogik: selbstheilende Ereignisse (Zell-/Pack-Spannungen,
     * Die-Temperatur, Balancer-/Messablauf) werden zurueckgenommen, sobald
     * der AFE keine Schutzbedingung mehr meldet. Alles andere bleibt bis zur
     * Quittierung stehen - harte Flags sichern den Zustand gegen ein
     * versehentliches Wiederfreigeben ab. */
    const uint32_t state_prot =
        (uint32_t)PB7170_STAT0_PROT_MASK |
        ((uint32_t)PB7170_STAT1_PROT_MASK << 16);
    if ((alert_state & state_prot) != 0 || alert_cells != 0 || alert_aux != 0)
        return 0;

    const uint32_t ackable = (uint32_t)PB7170_FLG0_AUTO_ACK |
                             ((uint32_t)PB7170_FLG1_AUTO_ACK << 16);
    return alert_flags & ackable;
}

static int temp_table_index(const float *table, size_t count, float temp)
{
    if (temp < table[0] || temp > table[count - 1])
        return -1;
    int idx = 0;
    for (size_t i = 1; i < count; i++) {
        if (temp >= table[i])
            idx = (int)i;
        else
            break;
    }
    return idx;
}

static float safe_min_cell(const bms_pack_pdo *pdo, uint32_t count)
{
    return bms_min_array(pdo->cell_voltage, count);
}

static float safe_max_cell(const bms_pack_pdo *pdo, uint32_t count)
{
    return bms_max_array(pdo->cell_voltage, count);
}

void bms_evaluate_faults(const bms_pack_pdo *pdo,
                         const bms_pack_config *cfg,
                         const bms_global_config *global,
                         uint32_t previous_latched,
                         bms_fault_state *out)
{
    uint32_t hw, warn = 0;
    uint32_t active = 0;
    /* Selbstheilende Bits duerfen aus dem Vorzustand nicht kleben bleiben;
     * harte Bits werden dagegen bis zur Quittierung weitergefuehrt. */
    uint32_t latch = previous_latched & ~BMS_FAULT_SELF_HEALING_MASK;
    uint32_t cell_count = cfg ? cfg->cell_count : BMS_CELLS_PER_PACK;
    uint32_t ntc_count = cfg ? cfg->ntc_count : BMS_NTC_PER_PACK;

    if (!pdo || !cfg || !global || !out)
        return;
    if (cell_count > BMS_CELLS_PER_PACK)
        cell_count = BMS_CELLS_PER_PACK;
    if (ntc_count > BMS_NTC_PER_PACK)
        ntc_count = BMS_NTC_PER_PACK;

    hw = bms_faults_from_hw(pdo->hw_alert_flags, pdo->hw_alert_state,
                            pdo->hw_alert_cells, pdo->hw_alert_aux, &warn);

    /* ALRT_OVCELL und ALRT_UVCELL getrennt auswerten (OV = Bits 0..15,
     * UV = Bits 16..31). */
    if (pdo->hw_alert_cells) {
        hw &= ~(BMS_FAULT_CELL_OVER_VOLTAGE | BMS_FAULT_CELL_UNDER_VOLTAGE);
        if (pdo->hw_alert_cells & 0xFFFFu)
            hw |= BMS_FAULT_CELL_OVER_VOLTAGE;
        if (pdo->hw_alert_cells & 0xFFFF0000u)
            hw |= BMS_FAULT_CELL_UNDER_VOLTAGE;
    }

    /* Die ALERT-Leitung ist nur das Sammelsignal des AFE; alle Fehler kommen
     * aus den ALRT_*-Registern. Zieht die Leitung einen Alarm, waehrend diese
     * Register leer sind, passt die Alarm-Zuordnung in der Konfiguration
     * nicht oder die Leitung selbst ist defekt. */
    if (pdo->hw_alert_line && pdo->hw_alert_flags == 0u &&
        pdo->hw_alert_state == 0u && pdo->hw_alert_cells == 0u &&
        pdo->hw_alert_aux == 0u)
        warn |= BMS_WARN_ALERT_LINE;

    /* Harte Hardwarefehler werden gelatcht. active enthaelt die aktuellen
     * Hardwarebits in jedem Fall. */
    active |= hw;
    latch |= hw & ~BMS_FAULT_SELF_HEALING_MASK;

    /* Messwerte auf Plausibilität prüfen. */
    int measure_bad = 0;
    if (!bms_float_valid(pdo->pack_voltage, 1.0f, 100.0f) ||
        !bms_float_valid(pdo->cell_sum_voltage, 1.0f, 100.0f) ||
        !bms_float_valid(pdo->current, -2000.0f, 2000.0f))
        measure_bad = 1;
    for (uint32_t i = 0; i < cell_count; i++)
        if (!bms_float_valid(pdo->cell_voltage[i], BMS_CELL_VOLTAGE_MIN_V,
                             BMS_CELL_VOLTAGE_MAX_V))
            measure_bad = 1;
    for (uint32_t i = 0; i < ntc_count; i++)
        if (!bms_float_valid(pdo->ntc_temperature[i],
                             BMS_NTC_TEMPERATURE_MIN_C,
                             BMS_NTC_TEMPERATURE_MAX_C))
            measure_bad = 1;
    if (measure_bad) {
        active |= BMS_FAULT_MEASUREMENT_INVALID;
        latch |= BMS_FAULT_MEASUREMENT_INVALID;
    }

    /* Packspannung (VBLK) und Zellsumme (SUM) werden getrennt gemessen.
     * Eine Abweichung ist ein Messproblem, aber kein SPI-Fehler. */
    if (fabsf(pdo->pack_voltage - pdo->cell_sum_voltage) >
        global->measurement_sum_tolerance_v) {
        warn |= BMS_WARN_MEASUREMENT_SUM_MISMATCH;
    }

    float cell_min = safe_min_cell(pdo, cell_count);
    float cell_max = safe_max_cell(pdo, cell_count);
    float cell_delta = cell_max - cell_min;

    uint32_t prev = pdo->faults;
    /* Zell-OV/UV, Pack-OV/UV, Zellabgleich und Die-Temperatur bewertet der AFE
     * selbst: Die Schwellen stehen in seinen Registern (THR_OVSET/OVCLR,
     * THR_VBLKL/H, THR_MSMTCH, THR_DIOT/DIOTU), die Ausloesung zeigt er in
     * ALRT_STAT*. Eine zweite Bewertung derselben Groesse in Software mit
     * eigenen Schwellen und Hysteresen kann nur davon abweichen und ist
     * deshalb entfallen. Hier bleibt die Zellstreuung als Warnung, weil sie
     * fruehzeitig auf einen driftenden String hinweist. */
    if (cell_delta > cfg->cell_mismatch_warn_v)
        warn |= BMS_WARN_CELL_DELTA_HIGH;

    float temp_min = bms_min_array(pdo->ntc_temperature, ntc_count);
    float temp_max = bms_max_array(pdo->ntc_temperature, ntc_count);
    float temp_spread = temp_max - temp_min;

    if (temp_spread > cfg->temp_mismatch_warn_k)
        warn |= BMS_WARN_TEMP_DELTA_HIGH;

    /* Konfigurierbare Warngrenzen mit 2 K Hysterese, damit die Anzeige bei
     * einer Temperatur nahe der Schwelle nicht flattert. */
    {
        uint32_t prev_warn = pdo->warnings;
        float high = cfg->temp_warn_high_c;
        float low = cfg->temp_warn_low_c;
        if (temp_max >=
            ((prev_warn & BMS_WARN_PACK_TEMP_HIGH) ? high - TEMPERATURE_HYSTERESIS_C
                                                  : high))
            warn |= BMS_WARN_PACK_TEMP_HIGH;
        if (temp_min <=
            ((prev_warn & BMS_WARN_PACK_TEMP_LOW) ? low + TEMPERATURE_HYSTERESIS_C
                                                 : low))
            warn |= BMS_WARN_PACK_TEMP_LOW;
    }

    /* Temperaturen ebenfalls selbstheilend, mit 2 K Rueckfall. */
    float over_temp_limit = cfg->current_table_temp_c[BMS_TEMP_TABLE_SIZE - 1];
    float under_temp_limit = cfg->current_table_temp_c[0];
    if (prev & BMS_FAULT_PACK_OVER_TEMP)
        over_temp_limit -= TEMPERATURE_HYSTERESIS_C;
    if (prev & BMS_FAULT_PACK_UNDER_TEMP)
        under_temp_limit += TEMPERATURE_HYSTERESIS_C;
    if (temp_max > over_temp_limit) {
        active |= BMS_FAULT_PACK_OVER_TEMP;
        warn |= BMS_WARN_DERATING_TEMPERATURE;
    }
    if (temp_min < under_temp_limit) {
        active |= BMS_FAULT_PACK_UNDER_TEMP;
        warn |= BMS_WARN_DERATING_TEMPERATURE;
    }

    if (pdo->spi_consecutive_errors >= global->max_consecutive_spi_errors) {
        active |= BMS_FAULT_COMM_ERROR;
        latch |= BMS_FAULT_COMM_ERROR;
    } else if (pdo->spi_consecutive_errors > 0) {
        warn |= BMS_WARN_SPI_RETRY;
    }

    /* Software-Überstrom im Vergleich zum zuletzt berechneten Limit. Das
     * gilt auch bei einem Limit von 0 A: Dann ist jeder nennenswerte Strom
     * in dieser Richtung ein Fehler. Während der Vorladung fließt der Strom
     * über den Vorladewiderstand; dort greifen I²t und Hardware-Schutz.
     * Außerdem wird nur geprüft, solange der jeweilige Pfad geschlossen ist
     * und der String nicht in FAULT/OFF steht. Nach einer Abschaltung klingt
     * der gemessene Strom erst über einige 250-ms-Mittelwerte ab; ohne diese
     * Prüfung würde zusätzlich ein SW-OC ausgelöst und die eigentliche Ursache
     * verschleiern. */
    int precharging = pdo->power_state == BMS_POWER_PRECHARGE ||
                      (pdo->mosfet_status & BMS_MOS_PRE) != 0;
    int paths_live = pdo->power_state != BMS_POWER_OFF &&
                     pdo->power_state != BMS_POWER_FAULT;

    /* Software-Ueberstrom ist selbstheilend. Ein bereits aktiver Fehler
     * bleibt stehen, bis der Strom unter die halbe Toleranz zurueckgeht;
     * ausgeloest wird er nur, solange der jeweilige Pfad geschlossen ist.
     * Die Wiedereinschaltpause setzt bms_pack_update(). */
    float charge_limit = pdo->available_charge_current;
    if (charge_limit >= 0.0f) {
        float margin = fmaxf(2.0f, charge_limit * 0.05f);
        int was_active = (prev & BMS_FAULT_SW_OC_CHARGE) != 0u;
        float threshold = charge_limit + (was_active ? margin * 0.5f : margin);
        if (pdo->current > threshold &&
            (was_active ||
             (!precharging && paths_live &&
              (pdo->mosfet_status & BMS_MOS_CHG) != 0u)))
            active |= BMS_FAULT_SW_OC_CHARGE;
    }

    /* Betrag verwenden: Bei einem 0-A-Limit steht -0.0 A im PDO, und
     * -0.0 < 0.0 ist falsch. Auch dann muss ein Entladestrom > 2 A den
     * Fehler auslösen. */
    float discharge_limit = -pdo->available_discharge_current;
    if (discharge_limit >= 0.0f) {
        float margin = fmaxf(2.0f, discharge_limit * 0.05f);
        int was_active = (prev & BMS_FAULT_SW_OC_DISCHARGE) != 0u;
        float threshold = discharge_limit + (was_active ? margin * 0.5f : margin);
        if (pdo->current < -threshold &&
            (was_active ||
             (!precharging && paths_live &&
              (pdo->mosfet_status & BMS_MOS_DSG) != 0u)))
            active |= BMS_FAULT_SW_OC_DISCHARGE;
    }

    if (pdo->soc < 10.0f)
        warn |= BMS_WARN_SOC_LOW;

    out->active = active | latch;
    out->latched = latch;
    out->warnings = warn;
}

void bms_update_i2t(bms_pack_runtime *rt, const bms_pack_config *cfg,
                    float current_a, float dt_s)
{
    if (!rt || !cfg || dt_s <= 0.0f)
        return;
    if (rt->power_state == BMS_POWER_PRECHARGE) {
        rt->precharge_i2t += current_a * current_a * dt_s;
    } else if (rt->precharge_i2t > 0.0f) {
        rt->precharge_i2t -= cfg->precharge_decay_per_s * dt_s;
        if (rt->precharge_i2t < 0.0f)
            rt->precharge_i2t = 0.0f;
    }
}

/* Tabellenwert (Betrag) fuer eine Sensortemperatur. Ausserhalb des
 * Tabellenbereichs ist kein Strom erlaubt. */
static float table_current_limit(const bms_pack_config *cfg,
                                 const float *table, float temperature)
{
    int idx = temp_table_index(cfg->current_table_temp_c,
                               BMS_TEMP_TABLE_SIZE, temperature);
    if (idx < 0)
        return 0.0f;
    return fabsf(table[idx]);
}

/* Erlaubter Strom (Betrag) einer Richtung: Der kleinere Wert bei kaeltester
 * und waermster Sensortemperatur gilt. */
static float table_direction_limit(const bms_pack_config *cfg,
                                   const float *table, float temp_min,
                                   float temp_max)
{
    float at_min = table_current_limit(cfg, table, temp_min);
    float at_max = table_current_limit(cfg, table, temp_max);
    return fminf(at_min, at_max);
}

/* Temperaturbedingtes Ladestrom-Limit. release_margin_c > 0 verlangt beim
 * Wiederfreigeben nach einer 0-A-Sperre mehr Abstand zu beiden Tabellenenden
 * (kältester Sensor 2 K wärmer, wärmster Sensor 2 K kühler). */
static float charge_temperature_limit(const bms_pack_config *cfg,
                                      const bms_pack_pdo *pdo,
                                      float release_margin_c)
{
    uint32_t count = cfg->ntc_count;
    if (count > BMS_NTC_PER_PACK)
        count = BMS_NTC_PER_PACK;
    if (count == 0)
        return 0.0f;
    float temp_min =
        bms_min_array(pdo->ntc_temperature, count) - release_margin_c;
    float temp_max =
        bms_max_array(pdo->ntc_temperature, count) + release_margin_c;
    float at_min = table_current_limit(cfg, cfg->current_table_charge_a,
                                       temp_min);
    float at_max = table_current_limit(cfg, cfg->current_table_charge_a,
                                       temp_max);
    return fminf(at_min, at_max);
}

void bms_compute_limits(const bms_pack_config *cfg, const bms_pack_pdo *pdo,
                        int charge_path_on, int discharge_path_on,
                        float *charge_out, float *discharge_out,
                        uint32_t *warnings)
{
    float charge;
    float discharge;
    uint32_t warn = warnings ? *warnings : 0;
    uint32_t count = cfg->ntc_count;
    if (count > BMS_NTC_PER_PACK)
        count = BMS_NTC_PER_PACK;

    charge = (charge_path_on && discharge_path_on)
                 ? cfg->max_charge_current_a
                 : cfg->reduced_charge_current_a;
    discharge = (charge_path_on && discharge_path_on)
                    ? cfg->max_discharge_current_a
                    : cfg->reduced_discharge_current_a;

    float temp_min = bms_min_array(pdo->ntc_temperature, count);
    float temp_max = bms_max_array(pdo->ntc_temperature, count);

    /* Beide Richtungen werden vom kaeltesten *und* vom waermsten Sensor
     * begrenzt: Ein einzelner heisser NTC muss das Laden genauso bremsen wie
     * ein kalter das Entladen. Wuerde nur ein Extremwert betrachtet, bliebe
     * der Strom an der jeweils anderen Seite unbegrenzt. */
    float charge_table = charge_temperature_limit(cfg, pdo, 0.0f);
    if (charge > charge_table) {
        charge = charge_table;
        warn |= BMS_WARN_DERATING_TEMPERATURE;
    }

    float discharge_table = table_direction_limit(
        cfg, cfg->current_table_discharge_a, temp_min, temp_max);
    if (discharge > discharge_table) {
        discharge = discharge_table;
        warn |= BMS_WARN_DERATING_TEMPERATURE;
    }

    /* Gestufte Zellspannungsbegrenzung: Zwischen Clear- und Set-Schwelle
     * wird der Ladestrom linear auf 0 gefahren. Bei der Set-Schwelle sperrt
     * ohnehin der Zell-OV-Fehler den Ladepfad. */
    uint32_t cell_count = cfg->cell_count;
    if (cell_count > BMS_CELLS_PER_PACK)
        cell_count = BMS_CELLS_PER_PACK;
    float ov_span = cfg->cell_over_voltage_v - cfg->cell_over_voltage_clear_v;
    if (cell_count > 0u && ov_span > 0.0f) {
        float cell_max = bms_max_array(pdo->cell_voltage, cell_count);
        if (cell_max > cfg->cell_over_voltage_clear_v) {
            float ratio = bms_clampf(
                (cfg->cell_over_voltage_v - cell_max) / ov_span, 0.0f, 1.0f);
            charge *= ratio;
            warn |= BMS_WARN_DERATING_VOLTAGE;
        }
    }

    if (!charge_path_on)
        charge = 0.0f;
    if (!discharge_path_on)
        discharge = 0.0f;

    /* Strom nahe dem dynamischen Limit (5 Prozentpunkte Hysterese). */
    if (cfg->current_warn_percent > 0.0f) {
        float pct = cfg->current_warn_percent;
        if (pdo->warnings & BMS_WARN_CURRENT_NEAR_LIMIT)
            pct -= 5.0f;
        float factor = pct / 100.0f;
        if (pdo->current > 0.0f && charge > 0.0f &&
            pdo->current >= charge * factor)
            warn |= BMS_WARN_CURRENT_NEAR_LIMIT;
        if (pdo->current < 0.0f && discharge > 0.0f &&
            -pdo->current >= discharge * factor)
            warn |= BMS_WARN_CURRENT_NEAR_LIMIT;
    }

    if (charge_out)
        *charge_out = charge;
    if (discharge_out)
        *discharge_out = -discharge;
    if (warnings)
        *warnings = warn;
}

float bms_correct_balancing_cells(float *cells, uint32_t cell_count,
                                  uint32_t balancing_mask,
                                  float balancer_resistance_ohm,
                                  const float *line_resistance_ohm)
{
    if (!cells || !line_resistance_ohm || balancer_resistance_ohm <= 0.0f)
        return 0.0f;
    if (cell_count > BMS_CELLS_PER_PACK)
        cell_count = BMS_CELLS_PER_PACK;

    /* Balancerstrom aus dem gemessenen Wert. Der Balancerwiderstand liegt
     * ueber der gemessenen Zellspannung, daher I = U_mess / R_bal. */
    float current[BMS_CELLS_PER_PACK];
    float inv_rbal = 1.0f / balancer_resistance_ohm;
    for (uint32_t i = 0; i < cell_count; i++)
        current[i] = (balancing_mask & (1u << i)) ? cells[i] * inv_rbal : 0.0f;

    float added = 0.0f;
    for (uint32_t i = 0; i < cell_count; i++) {
        float measured = cells[i];
        /* Abgriff an der Plusklemme ist Knoten i+1, an der Minusklemme i. */
        float r_top = line_resistance_ohm[i + 1];
        float r_bottom = line_resistance_ohm[i];
        float corrected = measured + current[i] * (r_top + r_bottom);
        /* Der Balancer der Zelle darueber hebt den gemeinsamen Abgriff
         * i+1 an, der Balancer der Zelle darunter senkt den Abgriff i;
         * beides erhoeht den Messwert dieser Zelle und wird abgezogen. */
        if (i + 1 < cell_count)
            corrected -= current[i + 1] * r_top;
        if (i > 0)
            corrected -= current[i - 1] * r_bottom;
        cells[i] = corrected;
        added += corrected - measured;
    }
    return added;
}

uint32_t bms_balancing_mask(const bms_pack_config *cfg, const bms_pack_pdo *pdo)
{
    uint32_t mask = 0;
    uint32_t count = cfg->cell_count;
    if (count > BMS_CELLS_PER_PACK)
        count = BMS_CELLS_PER_PACK;
    if (pdo->faults || pdo->power_state == BMS_POWER_FAULT)
        return 0;
    if (fabsf(pdo->current) > cfg->balance_max_current_a)
        return 0;

    float temp_min = bms_min_array(pdo->ntc_temperature, cfg->ntc_count);
    float temp_max = bms_max_array(pdo->ntc_temperature, cfg->ntc_count);
    if (temp_min < cfg->balance_min_temp_c ||
        temp_max > cfg->balance_max_temp_c)
        return 0;

    float lowest = bms_min_array(pdo->cell_voltage, count);
    for (uint32_t i = 0; i < count; i++) {
        float v = pdo->cell_voltage[i];
        if (v >= cfg->balancer_start_voltage &&
            (v - lowest) > cfg->balancer_diff_voltage)
            mask |= (1u << i);
    }
    return mask;
}

void bms_direction_blocks(uint32_t faults, int *charge_blocked,
                          int *discharge_blocked, int *fatal)
{
    /* Richtungsfehler sperren genau eine Richtung. Temperaturfehler
     * sperren beide, weil weder Laden noch Entladen ausserhalb des
     * zulaessigen Temperaturfensters sicher ist. Alles, was in keine dieser
     * Gruppen faellt, ist ein harter Fehler und schaltet den String ab. */
    const uint32_t charge_mask = BMS_FAULT_HW_OC_CHARGE |
                                 BMS_FAULT_SW_OC_CHARGE |
                                 BMS_FAULT_CELL_OVER_VOLTAGE |
                                 BMS_FAULT_PACK_OVER_VOLTAGE;
    const uint32_t discharge_mask = BMS_FAULT_HW_OC_DISCHARGE |
                                    BMS_FAULT_SW_OC_DISCHARGE |
                                    BMS_FAULT_TOTAL_OC_DISCHARGE |
                                    BMS_FAULT_CELL_UNDER_VOLTAGE |
                                    BMS_FAULT_PACK_UNDER_VOLTAGE;
    const uint32_t temperature_mask =
        BMS_FAULT_PACK_OVER_TEMP | BMS_FAULT_PACK_UNDER_TEMP |
        BMS_FAULT_DIE_OVER_TEMP | BMS_FAULT_DIE_UNDER_TEMP |
        BMS_FAULT_HW_OVER_TEMP;
    const uint32_t fatal_bits =
        faults & ~(charge_mask | discharge_mask | temperature_mask);

    if (fatal)
        *fatal = fatal_bits != 0u;
    if (charge_blocked)
        *charge_blocked =
            fatal_bits != 0u || (faults & (charge_mask | temperature_mask));
    if (discharge_blocked)
        *discharge_blocked =
            fatal_bits != 0u || (faults & (discharge_mask | temperature_mask));
}

int bms_bus_ready(const bms_global_config *global, float bus_voltage,
                  int bus_valid)
{
    if (!global || !bus_valid)
        return 0;
    return bms_float_valid(bus_voltage, global->bus_voltage_min,
                           global->bus_voltage_max);
}

/* Schaltet beide Leistungspfade aus. Der Aufrufer entscheidet nur ueber
 * OFF oder FAULT; Balancing und Vorladezustand werden mit zurueckgesetzt.
 * Die PDO-Felder werden hier bereits gespiegelt, damit ein frueher Return
 * einen konsistenten Stand hinterlaesst. bms_runtime_to_pdo() am Ende von
 * bms_pack_update() schreibt denselben Stand noch einmal. */
static void power_outputs_off(bms_pack_runtime *rt, bms_pack_pdo *pdo,
                              bms_power_state state)
{
    rt->power_state = state;
    rt->mos_bits = 0;
    rt->balancing_mask = 0;
    rt->precharge_start_ms = 0;
    rt->bus_invalid_since_ms = 0;
    if (pdo) {
        pdo->power_state = (uint32_t)state;
        pdo->mosfet_status = 0;
    }
}

void bms_power_step(bms_pack_runtime *rt, bms_pack_pdo *pdo,
                    const bms_pack_config *cfg, const bms_global_config *global,
                    float bus_voltage, int bus_valid, uint64_t now_ms,
                    float dt_s)
{
    if (!rt || !pdo || !cfg)
        return;

    /* Einmal pro Zyklus: während der Vorladung integrieren, sonst abbauen. */
    bms_update_i2t(rt, cfg, pdo->current, dt_s);

    int charge_blocked, discharge_blocked, fatal;
    bms_direction_blocks(rt->active_faults, &charge_blocked,
                         &discharge_blocked, &fatal);

    /* Nur harte Fehler schalten den String in FAULT. Selbstheilende Fehler
     * (Zell-/Pack-Spannungen, Temperaturen, SW-OC) blockieren lediglich die
     * betroffene Richtung und fallen nach der Hysterese von selbst zurueck. */
    /* Das globale Entladelimit schaltet alle Strings ab und bleibt bis zur
     * Quittierung gesperrt. Es blockiert zwar nur die Entladerichtung, ein
     * Weiterladen waere nach einer Totalabschaltung aber nicht zulaessig. */
    if (fatal || (rt->active_faults & BMS_FAULT_TOTAL_OC_DISCHARGE)) {
        power_outputs_off(rt, pdo, BMS_POWER_FAULT);
        return;
    }

    /* FLG_LV (Low Voltage Prohibit Charge) sperrt nur den Ladepfad. Das
     * Entladen regeln die Zell-/Pack-Unterspannungsschwellen. */
    uint32_t afe_no_charge = pdo->hw_alert_flags & (uint32_t)PB7170_ALRT_FLG0_LV;

    /* Temperaturlimit 0 A sperrt nur den Ladepfad. Beim Wiederfreigeben
     * werden 2 K Abstand zu den Tabellengrenzen verlangt, damit der Pfad bei
     * einer Temperatur nahe der Grenze nicht flattert. */
    float charge_temp = charge_temperature_limit(
        cfg, pdo, rt->charge_limit_blocked ? TEMPERATURE_HYSTERESIS_C : 0.0f);
    if (charge_temp <= 0.0f || cfg->max_charge_current_a <= 0.0f)
        rt->charge_limit_blocked = 1;
    else
        rt->charge_limit_blocked = 0;

    uint32_t want_charge = rt->desired_charge && !charge_blocked &&
                           !afe_no_charge && !rt->charge_limit_blocked;
    uint32_t want_discharge = rt->desired_discharge && !discharge_blocked;

    if (!rt->desired_charge && !rt->desired_discharge) {
        power_outputs_off(rt, pdo, BMS_POWER_OFF);
        return;
    }

    /* Es besteht ein Wunsch, aber beide Pfade sind gesperrt (z. B. durch
     * Zell-OV beim Laden und FLG_LV). Die Ausgaenge bleiben aus, ohne den
     * String wegen eines selbstheilenden Fehlers in FAULT zu setzen. */
    if (!want_charge && !want_discharge) {
        power_outputs_off(rt, pdo, BMS_POWER_OFF);
        return;
    }

    /* Von OFF nach PRECHARGE oder direkt ON. */
    if (rt->power_state == BMS_POWER_OFF || rt->power_state == BMS_POWER_FAULT) {
        rt->precharge_start_ms = now_ms;
        rt->bus_invalid_since_ms = 0;
        if (bms_bus_ready(global, bus_voltage, bus_valid) &&
            fabsf(pdo->pack_voltage - bus_voltage) <=
                cfg->precharge_delta_voltage_v) {
            rt->power_state = BMS_POWER_ON;
        } else {
            rt->power_state = BMS_POWER_PRECHARGE;
        }
    }

    if (rt->power_state == BMS_POWER_PRECHARGE) {
        if (!bms_bus_ready(global, bus_voltage, bus_valid)) {
            if (rt->bus_invalid_since_ms == 0)
                rt->bus_invalid_since_ms = now_ms;
            else if (now_ms - rt->bus_invalid_since_ms >
                     (uint64_t)(cfg->precharge_timeout_s * 1000.0f)) {
                rt->latched_faults |= BMS_FAULT_BUS_VOLTAGE_INVALID;
                rt->active_faults |= BMS_FAULT_BUS_VOLTAGE_INVALID;
                power_outputs_off(rt, pdo, BMS_POWER_FAULT);
                return;
            }
        } else {
            rt->bus_invalid_since_ms = 0;
        }

        if (rt->precharge_i2t > cfg->precharge_max_i2t) {
            rt->latched_faults |= BMS_FAULT_PRECHARGE_I2T;
            rt->active_faults |= BMS_FAULT_PRECHARGE_I2T;
            power_outputs_off(rt, pdo, BMS_POWER_FAULT);
            return;
        }
        if (rt->precharge_start_ms &&
            now_ms - rt->precharge_start_ms >
                (uint64_t)(cfg->precharge_timeout_s * 1000.0f)) {
            rt->latched_faults |= BMS_FAULT_PRECHARGE_TIMEOUT;
            rt->active_faults |= BMS_FAULT_PRECHARGE_TIMEOUT;
            power_outputs_off(rt, pdo, BMS_POWER_FAULT);
            return;
        }

        if (bms_bus_ready(global, bus_voltage, bus_valid) &&
            fabsf(pdo->pack_voltage - bus_voltage) <=
                cfg->precharge_delta_voltage_v) {
            rt->power_state = BMS_POWER_ON;
        } else {
            rt->mos_bits = BMS_MOS_PRE;
            pdo->power_state = rt->power_state;
            pdo->mosfet_status = rt->mos_bits;
            return;
        }
    }

    if (rt->power_state == BMS_POWER_ON) {
        /* Beide Pfade gesperrt ist oben bereits abgefangen. */
        rt->mos_bits = (want_charge ? BMS_MOS_CHG : 0u) |
                       (want_discharge ? BMS_MOS_DSG : 0u);
    }

    pdo->power_state = (uint32_t)rt->power_state;
    pdo->mosfet_status = rt->mos_bits;
}

void bms_clear_faults(bms_pack_runtime *rt)
{
    if (!rt)
        return;
    rt->latched_faults = 0;
    rt->active_faults = 0;
    rt->diag_result = 0;
    rt->precharge_i2t = 0.0f;
    rt->charge_limit_blocked = 0;
    rt->sw_oc_block_until_ms = 0;
    /* Auch die Messsatz-/Scheduler-Erkennung zurücksetzen: Zwischen
     * Quittierung und dem ersten RUN liegen Probe, Konfiguration und
     * Diagnose (>2 s). Der alte Zeitstempel würde sonst sofort einen
     * Scheduler-Stillstand vortäuschen. */
    rt->sch_cnt_valid = 0;
    rt->last_sch_cnt = 0;
    rt->last_sch_change_ms = 0;
    rt->block_valid = 0;
    rt->last_block = 0;
    rt->measurement_valid = 0;
    rt->power_state = BMS_POWER_OFF;
    rt->mos_bits = 0;
    rt->mos_bits_written = 0xFFFFFFFFu;
    rt->balance_mask_written = 0xFFFFFFFFu;
    rt->precharge_start_ms = 0;
}

int bms_measurement_step(bms_pack_runtime *rt, uint32_t sch_cnt,
                         uint32_t *sets)
{
    if (sets)
        *sets = 0;
    if (!rt)
        return 0;

    /* Bei kurzem Poll-Takt erst eine Basisframe nach der Blockgrenze lesen:
     * dann sind die Messregister sicher fertig geschrieben. Bei 125 ms sieht
     * man pro Block zwei Stände (4k und 4k+2); 4k wird übersprungen. Bei
     * langsamem Takt gibt es keinen zweiten Stand im Block, dann wird direkt
     * an der Grenze gelesen. */
    if (rt->block_settle_guard && (sch_cnt & 0x3u) == 0u)
        return 0;

    uint32_t block = (sch_cnt >> 2) & 0x7u;
    if (!rt->block_valid)
        return 1; /* erster Satz: nur Referenz, *sets bleibt 0 */
    if (block == rt->last_block)
        return 0;

    uint32_t n = (block - rt->last_block) & 0x7u;
    if (sets)
        *sets = n;
    return 1;
}

void bms_measurement_commit(bms_pack_runtime *rt, uint32_t sch_cnt)
{
    if (!rt)
        return;
    /* Erst der erfolgreiche Lesevorgang macht den Block zur neuen Referenz.
     * Bei einem Kommunikationsfehler bleibt last_block stehen, damit der
     * nächste Zyklus denselben Block erneut liest. */
    rt->last_block = (sch_cnt >> 2) & 0x7u;
    rt->block_valid = 1;
}

int bms_pack_update(bms_pack_runtime *rt, bms_pack_pdo *pdo,
                    const bms_pack_config *cfg,
                    const bms_global_config *global, float bus_voltage,
                    int bus_valid, uint64_t now_ms, float frame_dt)
{
    static const uint32_t lifecycle_mask =
        BMS_FAULT_COMM_ERROR | BMS_FAULT_AFE_STATE_ERROR |
        BMS_FAULT_CONFIG_ERROR | BMS_FAULT_DIAG_ERROR | BMS_FAULT_WATCHDOG |
        BMS_FAULT_CHIP_SUPPLY;

    if (!rt || !pdo || !cfg || !global)
        return 0;

    bms_fault_state fs;
    bms_evaluate_faults(pdo, cfg, global, rt->latched_faults, &fs);

    /* Nach einem SW-Ueberstrom die betroffene Richtung fuer einige Sekunden
     * sperren. Ohne diese Pause wuerde der String im Abstand eines
     * Messzyklus erneut einschalten und sofort wieder ausloesen. */
    const uint32_t sw_oc_mask =
        BMS_FAULT_SW_OC_CHARGE | BMS_FAULT_SW_OC_DISCHARGE;
    if (fs.active & sw_oc_mask) {
        rt->sw_oc_block_until_ms = now_ms + SW_OC_RETRY_DELAY_MS;
    } else if (rt->sw_oc_block_until_ms > now_ms) {
        fs.active |= rt->active_faults & sw_oc_mask;
    }

    rt->latched_faults = fs.latched;
    rt->active_faults = fs.active;
    rt->warnings = fs.warnings;
    pdo->faults = fs.active;
    pdo->latched_faults = fs.latched;
    pdo->warnings = fs.warnings;

    /* AFE-interne, nicht selbstheilende Fehler -> Lifecycle-Fehler.
     * Den Zustandswechsel protokolliert der Aufrufer (er kennt das Log). */
    if (rt->active_faults & lifecycle_mask) {
        rt->mos_bits = 0;
        rt->power_state = BMS_POWER_FAULT;
        rt->mos_bits_written = 0xFFFFFFFFu;
        rt->balancing_mask = 0;
        rt->balance_mask_written = 0xFFFFFFFFu;
        bms_runtime_to_pdo(rt, pdo);
        return 1;
    }

    float charge_limit = 0.0f;
    float discharge_limit = 0.0f;

    /* Erst die Leistungsstufe schalten, dann die Limits berechnen: so gilt im
     * naechsten Zyklus bereits das Limit des neuen MOS-Zustands und der
     * erste Stromzyklus nach dem Einschalten kann nicht mit dem reduzierten
     * Limit (30 A) verglichen werden. */
    bms_power_step(rt, pdo, cfg, global, bus_voltage, bus_valid, now_ms,
                   frame_dt);

    uint32_t warnings = rt->warnings;
    bms_compute_limits(cfg, pdo, (rt->mos_bits & BMS_MOS_CHG) != 0,
                       (rt->mos_bits & BMS_MOS_DSG) != 0, &charge_limit,
                       &discharge_limit, &warnings);
    pdo->available_charge_current = charge_limit;
    pdo->available_discharge_current = discharge_limit;

    uint32_t mask = bms_balancing_mask(cfg, pdo);
    if (mask)
        warnings |= BMS_WARN_BALANCING_ACTIVE;
    rt->warnings = warnings;
    pdo->warnings = warnings;
    rt->balancing_mask = mask;
    pdo->balancing_mask = mask;

    bms_runtime_to_pdo(rt, pdo);
    return 0;
}
