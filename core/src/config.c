#include "bms/config.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/util.h"

static int set_error(char *err, size_t err_len, int code, const char *msg)
{
    if (err && err_len)
        snprintf(err, err_len, "%s", msg ? msg : "Fehler");
    return code;
}

/* MQTT-Topic fuer PUBLISH: nicht leer, keine Wildcards/Steuerzeichen. */
static int mqtt_topic_ok(const char *s)
{
    if (!s || !s[0])
        return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7F || *p == '+' || *p == '#')
            return 0;
    }
    return 1;
}

void bms_config_pack_calibration_identity(bms_pack_calibration *cal)
{
    if (!cal)
        return;
    memset(cal, 0, sizeof(*cal));
    cal->current_gain = 1.0f;
    cal->fast_current_gain = 1.0f;
    cal->pack_voltage_gain = 1.0f;
    cal->cell_sum_gain = 1.0f;
    cal->die_temp_gain = 1.0f;
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cal->cell_gain[i] = 1.0f;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        cal->ntc_gain[i] = 1.0f;
}

void bms_config_global_defaults(bms_global_config *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->pack_count = 6;
    cfg->cycle_time_ms = 125;
    cfg->persist_interval_s = 300;
    cfg->max_consecutive_spi_errors = 3;
    /* 1000 LSB zu 100 uV = 100 mV, wie in AN2022-02 empfohlen. */
    cfg->diag_wire_break_delta_lsb = 1000;

    cfg->bus_voltage_gain = 0.02f;
    cfg->bus_voltage_offset = 0.0f;
    cfg->bus_voltage_min = 5.0f;
    cfg->bus_voltage_max = 70.0f;
    cfg->measurement_sum_tolerance_v = 2.0f;
    cfg->max_total_discharge_current_a = 0.0f;

    cfg->spi_speed_hz = 1250000;
    cfg->spi_mode = 0;
    cfg->cs_pin_count = 3;
    cfg->cs_pins[0] = 24;
    cfg->cs_pins[1] = 25;
    cfg->cs_pins[2] = 26;
    /* ALERT ist erst mit der Stringanzahl sinnvoll belegt; die Vorgabe
     * bleibt aus, damit ein Host-Build ohne Hauptplatine laeuft. */
    cfg->alert_pin_count = 0;
    static const uint32_t alert_default[BMS_MAX_PACKS] = {8, 9, 12, 13,
                                                          14, 15, 16, 17};
    for (unsigned i = 0; i < BMS_MAX_PACKS; i++)
        cfg->alert_pins[i] = alert_default[i];

    bms_strlcpy(cfg->shm_name, "/bmsd_v1", sizeof(cfg->shm_name));
    bms_strlcpy(cfg->state_dir, "/var/lib/bmsd", sizeof(cfg->state_dir));
    bms_strlcpy(cfg->spi_device, "/dev/spidev0.0", sizeof(cfg->spi_device));
    bms_strlcpy(cfg->gpio_chip, "/dev/gpiochip1", sizeof(cfg->gpio_chip));
    bms_strlcpy(cfg->alert_chip, "/dev/gpiochip3",
                sizeof(cfg->alert_chip));
    bms_strlcpy(cfg->iio_path,
                "/sys/bus/iio/devices/iio:device0/in_voltage0_raw",
                sizeof(cfg->iio_path));
    bms_strlcpy(cfg->monitor_socket, "/run/bmsmonitord.sock",
                sizeof(cfg->monitor_socket));

    cfg->mqtt_enabled = 0;
    cfg->mqtt_port = 1883;
    cfg->mqtt_interval_s = 10;
    cfg->mqtt_timeout_ms = 1000;
    cfg->mqtt_reconnect_s = 5;
    cfg->mqtt_batch_rows = BMS_MQTT_MAX_ROWS;
    bms_strlcpy(cfg->mqtt_host, "127.0.0.1", sizeof(cfg->mqtt_host));
    bms_strlcpy(cfg->mqtt_client_id, "bmsmonitord",
                sizeof(cfg->mqtt_client_id));
    bms_strlcpy(cfg->mqtt_topic, "bms/measurements",
                sizeof(cfg->mqtt_topic));
    cfg->mqtt_user[0] = '\0';
    cfg->mqtt_password[0] = '\0';
}

void bms_config_pack_defaults(bms_pack_config *cfg)
{
    static const float temp[BMS_TEMP_TABLE_SIZE] = {-30.0f, -20.0f, -10.0f,
                                                    0.0f,   5.0f,   10.0f,
                                                    15.0f,  45.0f,  55.0f,
                                                    60.0f};
    static const float charge[BMS_TEMP_TABLE_SIZE] = {0.0f,   0.0f,   0.0f,
                                                      15.7f,  37.6f,  94.2f,
                                                      157.0f, 157.0f, 60.0f,
                                                      0.0f};
    static const float discharge[BMS_TEMP_TABLE_SIZE] = {
        0.0f, -50.0f, -157.0f, -157.0f, -157.0f, -157.0f,
        -157.0f, -157.0f, -80.0f, 0.0f
    };
    static const float soc[BMS_SOC_TABLE_SIZE] = {0.0f,  10.0f, 20.0f, 30.0f,
                                                  40.0f, 50.0f, 60.0f, 70.0f,
                                                  80.0f, 90.0f, 100.0f};
    static const float ocv[BMS_SOC_TABLE_SIZE] = {2.50f, 3.00f, 3.20f, 3.22f,
                                                  3.25f, 3.26f, 3.27f, 3.30f,
                                                  3.32f, 3.35f, 3.40f};

    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    bms_strlcpy(cfg->name, "String", sizeof(cfg->name));
    cfg->cell_count = BMS_CELLS_PER_PACK;
    cfg->ntc_count = BMS_NTC_PER_PACK;
    cfg->afe_index = 0;
    cfg->register_count = 0;

    cfg->nominal_capacity_ah = 314.0f;
    cfg->nominal_resistance_ohm = 0.18e-3f;
    cfg->balancer_start_voltage = 3.45f;
    cfg->balancer_diff_voltage = 0.010f;
    cfg->balancer_resistance_ohm = 0.0f;
    cfg->balance_min_temp_c = 0.0f;
    cfg->balance_max_temp_c = 45.0f;
    cfg->balance_max_current_a = 20.0f;

    cfg->max_charge_current_a = 125.0f;
    cfg->max_discharge_current_a = 125.0f;
    cfg->reduced_charge_current_a = 30.0f;
    cfg->reduced_discharge_current_a = 30.0f;

    cfg->cell_over_voltage_v = 3.648f;
    cfg->cell_over_voltage_clear_v = 3.548f;
    cfg->cell_under_voltage_v = 2.500f;
    cfg->cell_under_voltage_clear_v = 2.600f;
    cfg->pack_over_voltage_v = 56.8f;
    cfg->pack_under_voltage_v = 42.0f;
    cfg->cell_mismatch_warn_v = 0.150f;
    cfg->cell_mismatch_fault_v = 0.300f;
    cfg->temp_mismatch_warn_k = 10.0f;
    cfg->temp_warn_high_c = 50.0f;
    cfg->temp_warn_low_c = 0.0f;
    cfg->current_warn_percent = 90.0f;

    cfg->precharge_max_i2t = 10.0f;
    cfg->precharge_decay_per_s = 0.1f;
    cfg->precharge_timeout_s = 30.0f;
    cfg->precharge_delta_voltage_v = 1.0f;

    cfg->cadc_current_factor_a = 0.015625f;
    cfg->vadc_current_factor_a = 0.025f;

    memcpy(cfg->current_table_temp_c, temp, sizeof(temp));
    memcpy(cfg->current_table_charge_a, charge, sizeof(charge));
    memcpy(cfg->current_table_discharge_a, discharge, sizeof(discharge));
    memcpy(cfg->soc_ocv_soc, soc, sizeof(soc));
    memcpy(cfg->soc_ocv_voltage, ocv, sizeof(ocv));

    cfg->soc_full_cell_voltage_v = BMS_SOC_FULL_CELL_VOLTAGE_V;
    cfg->soc_full_charge_current_a =
        cfg->nominal_capacity_ah * BMS_SOC_FULL_CHARGE_CURRENT_RATIO;
    cfg->soc_full_min_temp_c = BMS_SOC_FULL_MIN_TEMP_C;
    cfg->soc_full_max_temp_c = BMS_SOC_FULL_MAX_TEMP_C;
    cfg->soc_full_hold_s = BMS_SOC_FULL_HOLD_S;

    /* Standard-NTC-Polynom (10. Ordnung, aus der alten Konfiguration).
     * Bewusst double: In float32 ist der führende Koeffizient denormal. */
    static const double ntc[BMS_NTC_POLY_SIZE] = {
        -6.419316075453663e-45, -6.977648919699077e-38,
        1.6311547264568302e-32, -1.6128696273998575e-27,
        8.861620590817755e-23,  -2.9704202387253455e-18,
        6.280911244114167e-14,  -8.401600847433741e-10,
        7.0101603206460145e-06, -0.03748737587436205,
        168.75362960839593
    };
    memcpy(cfg->ntc_polynomial, ntc, sizeof(ntc));
    bms_config_pack_calibration_identity(&cfg->calibration);
}

int bms_config_validate_global(const bms_global_config *cfg, char *err,
                               size_t err_len)
{
    if (!cfg)
        return set_error(err, err_len, BMS_ERR_ARG, "globale Konfiguration fehlt");
    if (cfg->pack_count == 0 || cfg->pack_count > BMS_MAX_PACKS)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "pack_count muss zwischen 1 und 8 liegen");
    if (cfg->cycle_time_ms < 20 || cfg->cycle_time_ms > 2000)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "cycle_time_ms muss zwischen 20 und 2000 liegen");
    if (cfg->max_consecutive_spi_errors == 0 ||
        cfg->max_consecutive_spi_errors > 100)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "max_consecutive_spi_errors ungueltig");
    if (!bms_float_valid(cfg->bus_voltage_gain, -1000.0f, 1000.0f) ||
        cfg->bus_voltage_gain == 0.0f)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "bus_voltage_gain ungueltig");
    if (!bms_float_valid(cfg->bus_voltage_min, -1000.0f, 1000.0f) ||
        !bms_float_valid(cfg->bus_voltage_max, -1000.0f, 1000.0f) ||
        cfg->bus_voltage_max <= cfg->bus_voltage_min)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "bus_voltage_min/max ungueltig");
    if (!bms_float_valid(cfg->max_total_discharge_current_a, 0.0f,
                         100000.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "max_total_discharge_current_a ungueltig");
    if (cfg->cs_pin_count > BMS_MAX_PACKS)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "cs_pin_count zu gross");
    if (cfg->spi_mode > 3)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "spi_mode muss 0..3 sein");
    if (cfg->spi_speed_hz < 10000 || cfg->spi_speed_hz > 50000000)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "spi_speed_hz ungueltig");

    if (!cfg->mqtt_host[0] || cfg->mqtt_port == 0 || cfg->mqtt_port > 65535)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT host/port ungueltig");
    if (strnlen(cfg->mqtt_host, sizeof(cfg->mqtt_host)) >=
            sizeof(cfg->mqtt_host) ||
        strnlen(cfg->mqtt_client_id, sizeof(cfg->mqtt_client_id)) >=
            sizeof(cfg->mqtt_client_id) ||
        strnlen(cfg->mqtt_topic, sizeof(cfg->mqtt_topic)) >=
            sizeof(cfg->mqtt_topic) ||
        strnlen(cfg->mqtt_user, sizeof(cfg->mqtt_user)) >=
            sizeof(cfg->mqtt_user) ||
        strnlen(cfg->mqtt_password, sizeof(cfg->mqtt_password)) >=
            sizeof(cfg->mqtt_password))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT-Textfeld nicht terminiert");
    if (!cfg->mqtt_client_id[0] || !mqtt_topic_ok(cfg->mqtt_topic))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT client_id/topic ungueltig");
    if (cfg->mqtt_password[0] && !cfg->mqtt_user[0])
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT password ohne user");
    if (cfg->mqtt_interval_s < 1 || cfg->mqtt_interval_s > 3600)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT interval_s ungueltig");
    if (cfg->mqtt_timeout_ms < 100 || cfg->mqtt_timeout_ms > 30000)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT timeout_ms ungueltig");
    if (cfg->mqtt_reconnect_s < 1 || cfg->mqtt_reconnect_s > 3600)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT reconnect_s ungueltig");
    if (cfg->mqtt_batch_rows < 16 || cfg->mqtt_batch_rows > BMS_MQTT_MAX_ROWS)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "MQTT batch_rows ungueltig");
    for (uint32_t i = 0; i < cfg->cs_pin_count; i++)
        if (cfg->cs_pins[i] > 4096)
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "cs_pin ungueltig");
    if (cfg->alert_pin_count > BMS_MAX_PACKS)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "alert_pin_count zu gross");
    if (cfg->alert_pin_count != 0 && cfg->alert_pin_count != cfg->pack_count)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "alert_pin_count muss 0 oder pack_count sein");
    if (cfg->alert_pin_count > 0 && !cfg->alert_chip[0])
        return set_error(err, err_len, BMS_ERR_RANGE, "alert_chip fehlt");
    for (uint32_t i = 0; i < cfg->alert_pin_count; i++)
        if (cfg->alert_pins[i] > 4096)
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "alert_pin ungueltig");
    if (!cfg->shm_name[0] || cfg->shm_name[0] != '/')
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "shm_name muss mit '/' beginnen");
    if (strchr(cfg->shm_name + 1, '/') != NULL)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "shm_name darf nur einen fuehrenden '/' haben");
    if (!cfg->state_dir[0])
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "state_dir fehlt");
    if (!cfg->iio_path[0])
        return set_error(err, err_len, BMS_ERR_RANGE, "iio_path fehlt");
    return BMS_OK;
}

int bms_config_validate_pack(const bms_pack_config *cfg, char *err,
                             size_t err_len)
{

    if (!cfg)
        return set_error(err, err_len, BMS_ERR_ARG, "Pack-Konfiguration fehlt");
    if (!cfg->name[0])
        return set_error(err, err_len, BMS_ERR_RANGE, "Pack-Name fehlt");
    if (cfg->cell_count < 1 || cfg->cell_count > BMS_CELLS_PER_PACK)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "cell_count muss zwischen 1 und 16 liegen");
    if (cfg->ntc_count < 1 || cfg->ntc_count > BMS_NTC_PER_PACK)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "ntc_count muss zwischen 1 und 4 liegen");
    if (cfg->afe_index >= BMS_MAX_PACKS)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "afe_index muss zwischen 0 und 7 liegen");
    if (cfg->register_count > BMS_MAX_REGISTERS)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "zu viele AFE-Register");
    for (uint32_t i = 0; i < cfg->register_count; i++) {
        uint8_t addr = cfg->registers[i].address;
        if (addr < 0x0B || addr > 0x3D)
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "AFE-Registeradresse ausserhalb 0x0B..0x3D");
    }

    /* Die Messsatz-Erkennung im Daemon basiert auf 4 Basisframes pro Satz
     * (SCH_CNT >> 2). Andere Scanperioden würden das 250-ms-Raster
     * verschieben. */
    if (bms_config_measurement_frames(cfg) != 4)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SCAN Period muss 4 Basisframes (250 ms) sein");

    if (!bms_float_valid(cfg->nominal_capacity_ah, 1.0f, 100000.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "nominal_capacity_ah ungueltig");
    if (!bms_float_valid(cfg->nominal_resistance_ohm, 0.0f, 10.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "nominal_resistance_ohm ungueltig");
    if (!bms_float_valid(cfg->balancer_start_voltage, 1.0f, 5.0f) ||
        !bms_float_valid(cfg->balancer_diff_voltage, 0.0f, 1.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Balancer-Parameter ungueltig");
    if (!bms_float_valid(cfg->balancer_resistance_ohm, 0.0f, 10000.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Balancer-Widerstand ungueltig");
    for (uint32_t i = 0; i < BMS_CELL_NODES; i++)
        if (!bms_float_valid(cfg->balancer_line_resistance_ohm[i], 0.0f,
                             1000.0f))
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "Balancer-Leitungswiderstand ungueltig");
    if (!bms_float_valid(cfg->balance_min_temp_c, -40.0f, 80.0f) ||
        !bms_float_valid(cfg->balance_max_temp_c, -40.0f, 80.0f) ||
        cfg->balance_max_temp_c <= cfg->balance_min_temp_c)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Balancer-Temperaturbereich ungueltig");
    if (!bms_float_valid(cfg->balance_max_current_a, 0.0f, 10000.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "balance_max_current_a ungueltig");

    if (!bms_float_valid(cfg->max_charge_current_a, 0.0f, 10000.0f) ||
        !bms_float_valid(cfg->max_discharge_current_a, 0.0f, 10000.0f) ||
        !bms_float_valid(cfg->reduced_charge_current_a, 0.0f, 10000.0f) ||
        !bms_float_valid(cfg->reduced_discharge_current_a, 0.0f, 10000.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Stromgrenzen ungueltig");
    if (cfg->reduced_charge_current_a > cfg->max_charge_current_a ||
        cfg->reduced_discharge_current_a > cfg->max_discharge_current_a)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "reduzierte Stromgrenze groesser als Maximum");

    if (!bms_float_valid(cfg->cell_over_voltage_v, 2.0f, 5.0f) ||
        !bms_float_valid(cfg->cell_over_voltage_clear_v, 2.0f, 5.0f) ||
        !bms_float_valid(cfg->cell_under_voltage_v, 1.0f, 4.0f) ||
        !bms_float_valid(cfg->cell_under_voltage_clear_v, 1.0f, 4.0f) ||
        cfg->cell_over_voltage_v <= cfg->cell_under_voltage_v ||
        cfg->cell_over_voltage_clear_v >= cfg->cell_over_voltage_v ||
        cfg->cell_under_voltage_clear_v <= cfg->cell_under_voltage_v)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Zellschwellen ungueltig");
    if (!bms_float_valid(cfg->pack_over_voltage_v, 5.0f, 1000.0f) ||
        !bms_float_valid(cfg->pack_under_voltage_v, 0.0f, 1000.0f) ||
        cfg->pack_over_voltage_v <= cfg->pack_under_voltage_v)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Packschwellen ungueltig");
    if (!bms_float_valid(cfg->cell_mismatch_warn_v, 0.0f, 2.0f) ||
        !bms_float_valid(cfg->cell_mismatch_fault_v, 0.0f, 2.0f) ||
        cfg->cell_mismatch_fault_v < cfg->cell_mismatch_warn_v)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Zell-Differenzschwellen ungueltig");
    if (!bms_float_valid(cfg->temp_mismatch_warn_k, 0.0f, 100.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "temp_mismatch_warn_k ungueltig");

    if (!bms_float_valid(cfg->temp_warn_high_c, -40.0f, 150.0f) ||
        !bms_float_valid(cfg->temp_warn_low_c, -40.0f, 150.0f) ||
        cfg->temp_warn_high_c <= cfg->temp_warn_low_c)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Temperatur-Warngrenzen ungueltig");
    if (!bms_float_valid(cfg->current_warn_percent, 50.0f, 100.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "current_warn_percent muss 50..100 sein");

    if (!bms_float_valid(cfg->precharge_max_i2t, 0.0001f, 1.0e9f) ||
        !bms_float_valid(cfg->precharge_decay_per_s, 0.0f, 1.0e6f) ||
        !bms_float_valid(cfg->precharge_timeout_s, 0.1f, 3600.0f) ||
        !bms_float_valid(cfg->precharge_delta_voltage_v, 0.01f, 100.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Vorladeparameter ungueltig");

    if (!bms_float_valid(cfg->cadc_current_factor_a, 1e-9f, 1000.0f) ||
        !bms_float_valid(cfg->vadc_current_factor_a, 1e-9f, 1000.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Strom-Skalen ungueltig");

    if (!bms_table_is_rising(cfg->current_table_temp_c,
                             BMS_TEMP_TABLE_SIZE))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "Temperaturtabelle nicht aufsteigend");
    for (unsigned i = 0; i < BMS_TEMP_TABLE_SIZE; i++) {
        if (!bms_float_valid(cfg->current_table_temp_c[i], -100.0f, 200.0f) ||
            !bms_float_valid(cfg->current_table_charge_a[i], 0.0f, 10000.0f) ||
            !bms_float_valid(cfg->current_table_discharge_a[i], -10000.0f, 0.0f))
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "Stromtabelle enthaelt ungueltige Werte");
    }

    if (!bms_table_is_rising(cfg->soc_ocv_soc, BMS_SOC_TABLE_SIZE) ||
        !bms_table_is_rising(cfg->soc_ocv_voltage, BMS_SOC_TABLE_SIZE))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SOC/OCV-Tabelle nicht aufsteigend");
    if (cfg->soc_ocv_soc[0] > 0.0f + 1e-6f ||
        cfg->soc_ocv_soc[BMS_SOC_TABLE_SIZE - 1] < 100.0f - 1e-3f)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SOC/OCV-Tabelle muss 0..100% abdecken");

    if (!bms_float_valid(cfg->soc_full_cell_voltage_v, 2.0f, 5.0f) ||
        cfg->soc_full_cell_voltage_v > cfg->cell_over_voltage_v)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SOC-Vollschwelle ungueltig");
    if (!bms_float_valid(cfg->soc_full_charge_current_a, 0.001f, 10000.0f) ||
        cfg->soc_full_charge_current_a > cfg->max_charge_current_a)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SOC-Taperstrom ungueltig");
    if (!bms_float_valid(cfg->soc_full_min_temp_c, -40.0f, 150.0f) ||
        !bms_float_valid(cfg->soc_full_max_temp_c, -40.0f, 150.0f) ||
        cfg->soc_full_max_temp_c <= cfg->soc_full_min_temp_c)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SOC-Volltemperaturbereich ungueltig");
    if (!bms_float_valid(cfg->soc_full_hold_s, 1.0f, 86400.0f))
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "SOC-Haltezeit ungueltig");

    for (unsigned i = 0; i < BMS_NTC_POLY_SIZE; i++) {
        if (!isfinite(cfg->ntc_polynomial[i]))
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "NTC-Polynom ungueltig");
    }

    const bms_pack_calibration *cal = &cfg->calibration;
    const float gains[] = {cal->current_gain, cal->fast_current_gain,
                           cal->pack_voltage_gain, cal->cell_sum_gain,
                           cal->die_temp_gain};
    for (size_t i = 0; i < sizeof(gains) / sizeof(gains[0]); i++) {
        if (!bms_float_valid(gains[i], 0.001f, 1000.0f))
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "Kalibrier-Gain ungueltig");
    }
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
        if (!bms_float_valid(cal->cell_gain[i], 0.001f, 1000.0f) ||
            !bms_float_valid(cal->cell_offset[i], -10.0f, 10.0f))
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "Zellkalibrierung ungueltig");
    }
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++) {
        if (!bms_float_valid(cal->ntc_gain[i], 0.001f, 1000.0f) ||
            !bms_float_valid(cal->ntc_offset[i], -1000.0f, 1000.0f))
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "NTC-Kalibrierung ungueltig");
    }
    return BMS_OK;
}

int bms_config_validate_balancing(const bms_pack_config *packs,
                                  uint32_t pack_count, char *err,
                                  size_t err_len)
{
    if (!packs || pack_count == 0)
        return set_error(err, err_len, BMS_ERR_ARG,
                         "Konfiguration fehlt");

    for (uint32_t i = 0; i < pack_count; i++) {
        if (packs[i].cell_count > BMS_CELLS_PER_PACK)
            continue;
        float rbal = packs[i].balancer_resistance_ohm;
        float max_line = 0.0f;
        for (uint32_t k = 0; k <= packs[i].cell_count; k++)
            if (packs[i].balancer_line_resistance_ohm[k] > max_line)
                max_line = packs[i].balancer_line_resistance_ohm[k];

        if (rbal <= 0.0f && max_line > 0.0f) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "Pack %u: Leitungswiderstand ohne Balancerwiderstand",
                     i + 1u);
            return set_error(err, err_len, BMS_ERR_RANGE, msg);
        }
        /* Mehr als das Zehnfache ist physikalisch unplausibel (dann faellt
         * fast die gesamte Zellspannung an der Leitung ab). */
        if (rbal > 0.0f && max_line > 10.0f * rbal) {
            char msg[96];
            snprintf(msg, sizeof(msg),
                     "Pack %u: Balancer-Leitungswiderstand zu gross",
                     i + 1u);
            return set_error(err, err_len, BMS_ERR_RANGE, msg);
        }
    }
    return BMS_OK;
}

int bms_config_write(const char *path, uint32_t magic,
                     const void *payload, size_t payload_size)
{
    bms_file_header hdr;
    uint8_t stack_buffer[4096];
    uint8_t *buffer = stack_buffer;
    int heap = 0;
    size_t total;
    int rc;

    if (!path || !payload || payload_size == 0)
        return BMS_ERR_ARG;

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = magic;
    hdr.version = BMS_CONFIG_VERSION;
    hdr.header_size = (uint16_t)sizeof(hdr);
    hdr.abi_version = BMS_ABI_VERSION;
    hdr.payload_size = (uint32_t)payload_size;
    hdr.crc32 = bms_crc32(payload, payload_size);

    total = sizeof(hdr) + payload_size;
    if (total > sizeof(stack_buffer)) {
        /* Große Nutzlasten (z. B. Pack-Konfiguration) auf dem Heap; der
         * Zustands-Schnappschuss des Daemons bleibt auf dem Stack. */
        buffer = malloc(total);
        if (!buffer)
            return BMS_ERR_NOMEM;
        heap = 1;
    }
    memcpy(buffer, &hdr, sizeof(hdr));
    memcpy(buffer + sizeof(hdr), payload, payload_size);

    rc = bms_write_file_atomic(path, buffer, total, 0644);
    if (heap)
        free(buffer);
    return rc;
}

int bms_config_read(const char *path, uint32_t magic, void *payload,
                    size_t payload_size, char *err, size_t err_len)
{
    bms_file_header hdr;
    uint8_t *buffer = NULL;
    size_t size = 0;
    int rc;

    if (!path || !payload || payload_size == 0)
        return BMS_ERR_ARG;

    rc = bms_read_file(path, &buffer, &size);
    if (rc != BMS_OK)
        return set_error(err, err_len, rc, "Datei nicht lesbar");
    if (size < sizeof(hdr) + payload_size) {
        free(buffer);
        return set_error(err, err_len, BMS_ERR_FORMAT,
                         "Datei zu klein");
    }
    memcpy(&hdr, buffer, sizeof(hdr));
    if (hdr.magic != magic) {
        free(buffer);
        return set_error(err, err_len, BMS_ERR_FORMAT,
                         "falscher Dateityp");
    }
    if (hdr.version != BMS_CONFIG_VERSION) {
        free(buffer);
        return set_error(err, err_len, BMS_ERR_VERSION,
                         "unbekannte Konfigurationsversion");
    }
    if (hdr.abi_version != BMS_ABI_VERSION ||
        hdr.payload_size != (uint32_t)payload_size ||
        hdr.header_size != sizeof(hdr)) {
        free(buffer);
        return set_error(err, err_len, BMS_ERR_VERSION,
                         "ABI passt nicht zum Programm");
    }
    if (bms_crc32(buffer + sizeof(hdr), payload_size) != hdr.crc32) {
        free(buffer);
        return set_error(err, err_len, BMS_ERR_CRC,
                         "Pruefsumme der Konfiguration falsch");
    }
    memcpy(payload, buffer + sizeof(hdr), payload_size);
    free(buffer);
    return BMS_OK;
}

static int pack_path(char *buf, size_t len, const char *dir, uint32_t index,
                     const char *suffix)
{
    int n = snprintf(buf, len, "%s/pack%u%s", dir, index, suffix);
    return (n < 0 || (size_t)n >= len) ? BMS_ERR_RANGE : BMS_OK;
}

int bms_config_read_global(const char *dir, bms_global_config *global,
                           char *err, size_t err_len)
{
    char path[BMS_PATH_MAX * 2];
    int n;

    if (!dir || !global)
        return BMS_ERR_ARG;
    n = snprintf(path, sizeof(path), "%s/global.bin", dir);
    if (n < 0 || (size_t)n >= sizeof(path))
        return set_error(err, err_len, BMS_ERR_RANGE, "Pfad zu lang");
    return bms_config_read(path, BMS_MAGIC_GLOBAL, global, sizeof(*global),
                           err, err_len);
}

int bms_config_load_dir(const char *dir, bms_global_config *global,
                        bms_pack_config *packs, uint32_t max_packs,
                        uint32_t *pack_count, char *err, size_t err_len)
{
    char path[BMS_PATH_MAX * 2];
    int n;

    if (!dir || !global || !packs || !pack_count)
        return BMS_ERR_ARG;

    n = snprintf(path, sizeof(path), "%s/global.bin", dir);
    if (n < 0 || (size_t)n >= sizeof(path))
        return set_error(err, err_len, BMS_ERR_RANGE, "Pfad zu lang");

    int rc = bms_config_read(path, BMS_MAGIC_GLOBAL, global, sizeof(*global),
                             err, err_len);
    if (rc != BMS_OK)
        return rc;
    rc = bms_config_validate_global(global, err, err_len);
    if (rc != BMS_OK)
        return rc;
    if (global->pack_count > max_packs)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "mehr Packs als vom Programm unterstuetzt");

    for (uint32_t i = 0; i < global->pack_count; i++) {
        rc = pack_path(path, sizeof(path), dir, i, ".bin");
        if (rc != BMS_OK)
            return set_error(err, err_len, rc, "Pfad zu lang");
        rc = bms_config_read(path, BMS_MAGIC_PACK, &packs[i],
                             sizeof(packs[i]), err, err_len);
        if (rc != BMS_OK)
            return rc;
        rc = bms_config_validate_pack(&packs[i], err, err_len);
        if (rc != BMS_OK)
            return rc;
        if (packs[i].afe_index >= BMS_MAX_PACKS)
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "afe_index ungueltig");
    }

    rc = bms_config_validate_balancing(packs, global->pack_count, err,
                                       err_len);
    if (rc != BMS_OK)
        return rc;

    /* CS-Multiplexer: jede Auswahl muss eindeutig adressierbar sein. Sonst
     * würden mehrere Strings stillschweigend denselben AFE lesen. */
    uint32_t choices = global->cs_pin_count == 0
                           ? 1u
                           : (1u << global->cs_pin_count);
    if (global->pack_count > choices)
        return set_error(err, err_len, BMS_ERR_RANGE,
                         "mehr Packs als CS-Adressen");
    for (uint32_t i = 0; i < global->pack_count; i++) {
        if (global->cs_pin_count > 0 && packs[i].afe_index >= choices)
            return set_error(err, err_len, BMS_ERR_RANGE,
                             "afe_index passt nicht zu cs_pins");
        for (uint32_t j = 0; j < i; j++)
            if (packs[j].afe_index == packs[i].afe_index)
                return set_error(err, err_len, BMS_ERR_RANGE,
                                 "afe_index doppelt vergeben");
    }
    *pack_count = global->pack_count;
    return (int)*pack_count;
}

int bms_state_read(const char *dir, uint32_t pack_index,
                   bms_pack_persist *persist, char *err, size_t err_len)
{
    char path[BMS_PATH_MAX * 2];
    int rc = pack_path(path, sizeof(path), dir, pack_index, "_state.bin");
    if (rc != BMS_OK)
        return rc;
    rc = bms_config_read(path, BMS_MAGIC_STATE, persist, sizeof(*persist), err,
                         err_len);
    if (rc != BMS_OK)
        return rc;
    if (persist->version != BMS_STATE_VERSION) {
        memset(persist, 0, sizeof(*persist));
        return set_error(err, err_len, BMS_ERR_VERSION,
                         "Zustandsversion unbekannt");
    }
    return BMS_OK;
}

int bms_state_write(const char *dir, uint32_t pack_index,
                    const bms_pack_persist *persist)
{
    char path[BMS_PATH_MAX * 2];
    bms_pack_persist copy;
    int rc;

    if (!persist)
        return BMS_ERR_ARG;
    copy = *persist;
    copy.version = BMS_STATE_VERSION;

    rc = pack_path(path, sizeof(path), dir, pack_index, "_state.bin");
    if (rc != BMS_OK)
        return rc;
    return bms_config_write(path, BMS_MAGIC_STATE, &copy, sizeof(copy));
}

uint32_t bms_config_measurement_frames(const bms_pack_config *cfg)
{
    /* SCAN Period in SCHEDULE (0x3A), Bits 3:1. Die JSON-Werte sind
     * 0, 1, 2, 4, 8, 16, 32 Basisframes; 0 bedeutet "jeder Frame". */
    static const uint32_t frames[] = {1, 1, 2, 4, 8, 16, 32};
    const uint32_t fallback = 4;

    if (!cfg)
        return fallback;
    for (uint32_t i = 0; i < cfg->register_count && i < BMS_MAX_REGISTERS;
         i++) {
        if (cfg->registers[i].address != 0x3A)
            continue;
        uint32_t index = ((uint32_t)cfg->registers[i].value >> 1) & 0x7u;
        if (index >= sizeof(frames) / sizeof(frames[0]))
            return fallback;
        return frames[index];
    }
    return fallback;
}

void bms_config_dump_pack(const bms_pack_config *cfg, FILE *out)
{
    if (!cfg || !out)
        return;
    fprintf(out, "Pack '%s' (afe_index=%u, cells=%u, ntc=%u)\n", cfg->name,
            cfg->afe_index, cfg->cell_count, cfg->ntc_count);
    fprintf(out, "  Kapazitaet: %.1f Ah  R0=%.4f mOhm\n",
            cfg->nominal_capacity_ah, cfg->nominal_resistance_ohm * 1000.0f);
    fprintf(out, "  SOC: Voll %.3f V/Zelle, Taper %.1f A, %.1f..%.1f degC, "
                 "Haltezeit %.0f s\n",
            cfg->soc_full_cell_voltage_v, cfg->soc_full_charge_current_a,
            cfg->soc_full_min_temp_c, cfg->soc_full_max_temp_c,
            cfg->soc_full_hold_s);
    fprintf(out, "  Strom: laden %.1f A / entladen %.1f A (reduziert %.1f/%.1f)\n",
            cfg->max_charge_current_a, cfg->max_discharge_current_a,
            cfg->reduced_charge_current_a, cfg->reduced_discharge_current_a);
    fprintf(out, "  Zellen: OV %.3f/%.3f V UV %.3f/%.3f V (Set/Clear)  "
                 "Delta warn/fault %.3f/%.3f V\n",
            cfg->cell_over_voltage_v, cfg->cell_over_voltage_clear_v,
            cfg->cell_under_voltage_v, cfg->cell_under_voltage_clear_v,
            cfg->cell_mismatch_warn_v, cfg->cell_mismatch_fault_v);
    fprintf(out, "  Balancing: Start %.3f V, Delta %.3f V, R_bal %.3f Ohm\n",
            cfg->balancer_start_voltage, cfg->balancer_diff_voltage,
            cfg->balancer_resistance_ohm);
    fprintf(out, "  Balancer-Leitungen [Ohm] (C0..C%u):", cfg->cell_count);
    for (uint32_t i = 0; i <= cfg->cell_count && i < BMS_CELL_NODES; i++)
        fprintf(out, " %.4f", cfg->balancer_line_resistance_ohm[i]);
    fprintf(out, "\n");
    fprintf(out, "  Warnungen: Temp %.1f..%.1f degC, Strom ab %.0f %% des Limits\n",
            cfg->temp_warn_low_c, cfg->temp_warn_high_c,
            cfg->current_warn_percent);
    fprintf(out, "  Vorladung: I2t max %.1f, decay %.2f/s, timeout %.1f s, delta %.2f V\n",
            cfg->precharge_max_i2t, cfg->precharge_decay_per_s,
            cfg->precharge_timeout_s, cfg->precharge_delta_voltage_v);
    fprintf(out, "  Faktoren: CADC %.8f A/LSB, VADC %.8f A/LSB\n",
            cfg->cadc_current_factor_a, cfg->vadc_current_factor_a);
    fprintf(out, "  AFE-Register: %u\n", cfg->register_count);
    for (uint32_t i = 0; i < cfg->register_count; i++)
        fprintf(out, "    0x%02X = 0x%04X\n", cfg->registers[i].address,
                cfg->registers[i].value);
}
