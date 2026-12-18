#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <json-c/json.h>

#include "bms/config.h"
#include "bms/util.h"
#include "bms_test.h"
#include "config_json.h"

#ifndef BMS_TEST_SOURCE_DIR
#define BMS_TEST_SOURCE_DIR "."
#endif

TEST(test_load_default_config)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/config/bms.json", BMS_TEST_SOURCE_DIR);
    bms_global_config global;
    bms_pack_config *packs = NULL;
    uint32_t count = 0;
    char err[256];
    int rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK_MSG(rc == BMS_OK, "%s", err);
    if (rc != BMS_OK)
        return;
    CHECK_INT(count, 6);
    CHECK_INT(global.pack_count, 6);
    CHECK_INT(global.cycle_time_ms, 125);
    CHECK_STREQ(global.shm_name, "/bmsd_v1");
    CHECK_INT(global.cs_pin_count, 3);
    CHECK_NEAR(global.bus_voltage_gain, 0.02f, 1e-6f);
    CHECK_NEAR(global.max_total_discharge_current_a, 300.0f, 1e-6f);
    /* Der führende NTC-Koeffizient muss als double erhalten bleiben; ein
     * float-Cast würde hier um ~6e-46 abweichen. */
    CHECK_NEAR(packs[0].ntc_polynomial[0], -6.419316075453663e-45, 1e-58);
    CHECK_NEAR(packs[0].ntc_polynomial[BMS_NTC_POLY_SIZE - 1],
               168.75362960839593, 1e-12);
    CHECK_INT(global.mqtt_enabled, 0);
    CHECK_STREQ(global.mqtt_host, "127.0.0.1");
    CHECK_INT(global.mqtt_port, 1883);
    CHECK_STREQ(global.mqtt_client_id, "bmsmonitord");
    CHECK_STREQ(global.mqtt_topic, "bms/measurements");
    CHECK_INT(global.mqtt_interval_s, 10);
    CHECK_INT(global.mqtt_timeout_ms, 1000);
    CHECK_INT(global.mqtt_reconnect_s, 5);
    CHECK_INT(global.mqtt_batch_rows, BMS_MQTT_MAX_ROWS);
    CHECK_INT(packs[0].afe_index, 0);
    CHECK_STREQ(packs[0].name, "String 1");
    CHECK_STREQ(packs[5].name, "String 6");
    CHECK_INT(packs[0].cell_count, 16);
    CHECK_INT(packs[0].register_count, 35);
    CHECK_NEAR(packs[0].cadc_current_factor_a, 0.015625f, 1e-7f);
    CHECK_NEAR(packs[0].vadc_current_factor_a, 0.025f, 1e-7f);
    CHECK_NEAR(packs[0].cell_over_voltage_v, 3.648f, 1e-5f);
    CHECK_NEAR(packs[0].precharge_max_i2t, 10.0f, 1e-5f);
    CHECK_NEAR(packs[0].temp_warn_high_c, 50.0f, 1e-5f);
    CHECK_NEAR(packs[0].temp_warn_low_c, 0.0f, 1e-5f);
    CHECK_NEAR(packs[0].current_warn_percent, 90.0f, 1e-5f);
    CHECK_NEAR(packs[0].balancer_resistance_ohm, 18.0f, 1e-6f);
    CHECK_NEAR(packs[0].balancer_line_resistance_ohm[0], 0.0f, 1e-6f);
    CHECK_NEAR(packs[0].balancer_line_resistance_ohm[BMS_CELLS_PER_PACK],
               0.0f, 1e-6f);
    CHECK_NEAR(packs[0].soc_full_cell_voltage_v, 3.45f, 1e-6f);
    CHECK_NEAR(packs[0].soc_full_charge_current_a, 6.28f, 1e-6f);
    CHECK_NEAR(packs[0].soc_full_min_temp_c, 5.0f, 1e-6f);
    CHECK_NEAR(packs[0].soc_full_max_temp_c, 45.0f, 1e-6f);
    CHECK_NEAR(packs[0].soc_full_hold_s, 60.0f, 1e-6f);
    CHECK_INT(bms_config_measurement_frames(&packs[0]), 4);

    /* Register 0x14 muss vorhanden und plausibel sein. */
    int found = 0;
    for (uint32_t i = 0; i < packs[0].register_count; i++)
        if (packs[0].registers[i].address == 0x14)
            found = 1;
    CHECK(found);

    /* Datenblatt-Audit: Bitpositionen und feste Werte. */
    uint16_t reg_2d = 0, reg_2e = 0, reg_0d = 0, reg_3a = 0, reg_3c = 0;
    uint16_t reg_2c = 0;
    for (uint32_t i = 0; i < packs[0].register_count; i++) {
        switch (packs[0].registers[i].address) {
        case 0x2C: reg_2c = packs[0].registers[i].value; break;
        case 0x2D: reg_2d = packs[0].registers[i].value; break;
        case 0x2E: reg_2e = packs[0].registers[i].value; break;
        case 0x0D: reg_0d = packs[0].registers[i].value; break;
        case 0x3A: reg_3a = packs[0].registers[i].value; break;
        case 0x3C: reg_3c = packs[0].registers[i].value; break;
        default: break;
        }
    }
    /* PROT_AUTO: CD_SIG_CFG=2, Schwelle 2 mV, Erkennung aktiv. */
    CHECK_INT(reg_2d, 0x0013);
    /* THR_CD: OCC/OCD 140 A -> 70 mV (Index 6), SCD 320 A -> 160 mV (7). */
    CHECK_INT(reg_2c, (6 << 10) | (7 << 5) | 6);
    /* PROT_CTRL: TOCD=320 ms (5) << 7, TSCD=4 us (1) << 3, TOCC=320 ms (5). */
    CHECK_INT(reg_2e, (5 << 7) | (1 << 3) | 5);
    /* BLSW_CTRL: Fixed-Channel-Balancing, 8/8-Duty, UV-Stopp. */
    CHECK_INT(reg_0d, 0x00BE);
    /* ANA_CTRL: DRIVE-Ausgang aus (nicht beschaltet). */
    CHECK_INT(reg_3c, 0x000F);
    /* SCHEDULE: SCAN alle 4 Basisframes (250 ms); alle Messgroessen folgen
     * dem Scan, werden also ebenfalls alle 250 ms aktualisiert. */
    CHECK_INT(reg_3a, 0x5507);
    free(packs);
}

TEST(test_mb31_config)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/config/bms_mb31.json",
             BMS_TEST_SOURCE_DIR);
    bms_global_config global;
    bms_pack_config *packs = NULL;
    uint32_t count = 0;
    char err[256];
    int rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK_MSG(rc == BMS_OK, "%s", err);
    if (rc != BMS_OK)
        return;
    CHECK_INT(count, 6);
    CHECK_NEAR(global.max_total_discharge_current_a, 300.0f, 1e-6f);
    CHECK_NEAR(packs[0].cell_over_voltage_v, 3.60f, 1e-5f);
    CHECK_NEAR(packs[0].cell_under_voltage_v, 2.50f, 1e-5f);
    CHECK_NEAR(packs[0].pack_over_voltage_v, 57.6f, 1e-5f);
    CHECK_NEAR(packs[0].pack_under_voltage_v, 40.0f, 1e-5f);
    CHECK_NEAR(packs[0].max_charge_current_a, 125.0f, 1e-5f);
    CHECK_NEAR(packs[0].temp_warn_high_c, 40.0f, 1e-5f);
    CHECK_NEAR(packs[0].temp_warn_low_c, 5.0f, 1e-5f);
    CHECK_NEAR(packs[0].current_warn_percent, 80.0f, 1e-5f);
    CHECK_NEAR(packs[0].balancer_resistance_ohm, 18.0f, 1e-6f);
    CHECK_NEAR(packs[0].balancer_line_resistance_ohm[0], 56.27e-3f, 1e-6f);
    CHECK_INT(bms_config_measurement_frames(&packs[0]), 4);
    CHECK_NEAR(packs[0].balancer_line_resistance_ohm[BMS_CELLS_PER_PACK],
               58.55e-3f, 1e-6f);
    /* Derating nach Datenblatt: 0,5C bis 55 degC, 0 A bei 60 degC. */
    CHECK_NEAR(packs[0].current_table_charge_a[8], 157.0f, 1e-5f);
    CHECK_NEAR(packs[0].current_table_charge_a[9], 0.0f, 1e-5f);

    uint16_t ovclr = 0, ovset = 0, uvclr = 0, uvset = 0;
    uint16_t vblkl = 0, vblkh = 0, delay = 0, thr_cd = 0;
    for (uint32_t i = 0; i < packs[0].register_count; i++) {
        switch (packs[0].registers[i].address) {
        case 0x1A: ovclr = packs[0].registers[i].value; break;
        case 0x1B: ovset = packs[0].registers[i].value; break;
        case 0x1C: uvclr = packs[0].registers[i].value; break;
        case 0x1D: uvset = packs[0].registers[i].value; break;
        case 0x1E: vblkl = packs[0].registers[i].value; break;
        case 0x1F: vblkh = packs[0].registers[i].value; break;
        case 0x21: delay = packs[0].registers[i].value; break;
        case 0x2C: thr_cd = packs[0].registers[i].value; break;
        default: break;
        }
    }
    /* 0,8 mV/LSB: 3,60 V = 4500, 3,50 V = 4375. */
    CHECK_INT(ovset, 4500);
    CHECK_INT(ovclr, 4375);
    CHECK_INT(uvset, 3125);
    CHECK_INT(uvclr, 3250);
    /* 40 mV/LSB: 40,0 V = 1000, 57,6 V = 1440. */
    CHECK_INT(vblkl, 1000);
    CHECK_INT(vblkh, 1440);
    /* Verzoegerung 4 Messungen -> Index 3 in beiden Feldern. */
    CHECK_INT(delay, (3 << 9) | (3 << 3));
    /* OCC/OCD 140 A -> 70 mV (Index 6), SCD 320 A -> 160 mV (Index 7). */
    CHECK_INT(thr_cd, (6 << 10) | (7 << 5) | 6);
    free(packs);
}

static char *write_modified_config(const char *input, const char *tmpdir)
{
    json_object *root = json_object_from_file(input);
    if (!root)
        return NULL;
    json_object *defaults = NULL;
    if (!json_object_object_get_ex(root, "pack_defaults", &defaults)) {
        json_object_put(root);
        return NULL;
    }
    json_object *raw = json_object_new_object();
    json_object_object_add(raw, "0x14", json_object_new_int(0x11));
    json_object_object_add(raw, "0x3D", json_object_new_int(0x0C));
    json_object_object_add(defaults, "AFE Registers", raw);
    char *path = malloc(512);
    if (path)
        snprintf(path, 512, "%s/modified.json", tmpdir);
    if (path && json_object_to_file(path, root) != 0) {
        free(path);
        path = NULL;
    }
    json_object_put(root);
    return path;
}

static char *write_raw_register_config(const char *input, const char *tmpdir,
                                      const char *addr, int value,
                                      const char *name)
{
    json_object *root = json_object_from_file(input);
    if (!root)
        return NULL;
    json_object *defaults = NULL;
    if (!json_object_object_get_ex(root, "pack_defaults", &defaults)) {
        json_object_put(root);
        return NULL;
    }
    json_object *raw = json_object_new_object();
    json_object_object_add(raw, addr, json_object_new_int(value));
    json_object_object_add(defaults, "AFE Registers", raw);
    char *path = malloc(512);
    if (path)
        snprintf(path, 512, "%s/%s.json", tmpdir, name);
    if (path && json_object_to_file(path, root) != 0) {
        free(path);
        path = NULL;
    }
    json_object_put(root);
    return path;
}

TEST(test_raw_register_value_range)
{
    char input[512];
    snprintf(input, sizeof(input), "%s/config/bms.json", BMS_TEST_SOURCE_DIR);
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;

    bms_global_config global;
    bms_pack_config *packs = NULL;
    uint32_t count = 0;
    char err[256];

    /* Groesster gueltiger Registerwert. */
    char *ok = write_raw_register_config(input, dir, "0x14", 0xFFFF, "ok");
    CHECK(ok != NULL);
    if (ok) {
        CHECK_INT(bms_json_load(ok, &global, &packs, &count, err, sizeof(err)),
                  BMS_OK);
        if (packs) {
            CHECK_INT(packs[0].registers[0].value, 0xFFFF);
            free(packs);
            packs = NULL;
        }
        unlink(ok);
        free(ok);
    }

    /* 0x10000 passt nicht in ein 16-Bit-Register und wird abgelehnt. */
    char *bad = write_raw_register_config(input, dir, "0x14", 0x10000, "bad");
    CHECK(bad != NULL);
    if (bad) {
        CHECK(bms_json_load(bad, &global, &packs, &count, err, sizeof(err)) !=
              BMS_OK);
        free(packs);
        unlink(bad);
        free(bad);
    }

    rmdir(dir);
    free(dir);
}

TEST(test_raw_registers_and_override)
{
    char input[512];
    snprintf(input, sizeof(input), "%s/config/bms.json", BMS_TEST_SOURCE_DIR);
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;
    char *path = write_modified_config(input, dir);
    CHECK(path != NULL);
    if (path) {
        /* Eine Pack-Überschreibung ändert nur den Namen und die Adresse. */
        json_object *root = json_object_from_file(path);
        json_object *packs = NULL;
        json_object_object_get_ex(root, "packs", &packs);
        json_object *first = json_object_array_get_idx(packs, 0);
        json_object_object_add(first, "name",
                               json_object_new_string("Custom"));
        json_object_to_file(path, root);
        json_object_put(root);

        bms_global_config global;
        bms_pack_config *result = NULL;
        uint32_t count = 0;
        char err[256];
        int rc = bms_json_load(path, &global, &result, &count, err,
                               sizeof(err));
        CHECK_MSG(rc == BMS_OK, "%s", err);
        if (rc == BMS_OK) {
            CHECK_INT(count, 6);
            CHECK_STREQ(result[0].name, "Custom");
            CHECK_INT(result[0].register_count, 2);
            CHECK_INT(result[0].registers[0].address, 0x14);
            CHECK_INT(result[0].registers[0].value, 0x11);
            CHECK_INT(result[0].registers[1].address, 0x3D);
            CHECK_INT(result[0].registers[1].value, 0x0C);
            free(result);
        }
        unlink(path);
        free(path);
    }
    rmdir(dir);
    free(dir);
}

TEST(test_invalid_configs)
{
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;
    char path[512];
    snprintf(path, sizeof(path), "%s/bad.json", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) {
        fputs("{\"system\":{\"cycle_time_ms\":250}}", f);
        fclose(f);
        bms_global_config global;
        bms_pack_config *packs = NULL;
        uint32_t count = 0;
        char err[256];
        CHECK_INT(bms_json_load(path, &global, &packs, &count, err,
                                sizeof(err)),
                  BMS_ERR_FORMAT);
        CHECK(packs == NULL);
    }

    /* Ungültige Kapazität muss von der Validierung erkannt werden. */
    snprintf(path, sizeof(path), "%s/bad2.json", dir);
    f = fopen(path, "w");
    if (f) {
        fputs("{\"packs\":[{\"Battery Configuration\":{}}]}", f);
        fclose(f);
        bms_global_config global;
        bms_pack_config *packs = NULL;
        uint32_t count = 0;
        char err[256];
        int rc = bms_json_load(path, &global, &packs, &count, err,
                               sizeof(err));
        CHECK(rc != BMS_OK);
        CHECK(packs == NULL);
    }

    unlink(path);
    rmdir(dir);
    free(dir);
}

TEST(test_balancing_resistance_validation)
{
    char input[512];
    snprintf(input, sizeof(input), "%s/config/bms.json", BMS_TEST_SOURCE_DIR);
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;

    json_object *root = json_object_from_file(input);
    json_object *defaults = NULL;
    json_object *batt = NULL;
    json_object *hw = NULL;
    CHECK(root != NULL);
    if (!root)
        return;
    CHECK(json_object_object_get_ex(root, "pack_defaults", &defaults));
    if (defaults) {
        CHECK(json_object_object_get_ex(defaults, "Battery Configuration",
                                        &batt));
        CHECK(json_object_object_get_ex(defaults, "Hardware Configuration",
                                        &hw));
    }
    if (!defaults || !batt || !hw) {
        json_object_put(root);
        return;
    }

    char path[512];
    snprintf(path, sizeof(path), "%s/balancing.json", dir);

    /* Gueltig: Balancerwiderstand in der Hardware Configuration + 17
     * Leitungswerte in der Battery Configuration. */
    json_object_object_add(hw, "Balancer Resistor [Ohm]",
                           json_object_new_double(33.0));
    json_object *lines = json_object_new_array();
    for (unsigned i = 0; i < BMS_CELL_NODES; i++)
        json_object_array_add(lines,
                              json_object_new_double(0.08 + 0.001 * i));
    json_object_object_add(batt, "Balancer Line Resistance [Ohm]", lines);
    json_object_to_file(path, root);

    bms_global_config global;
    bms_pack_config *packs = NULL;
    uint32_t count = 0;
    char err[256];
    int rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK_MSG(rc == BMS_OK, "%s", err);
    if (rc == BMS_OK) {
        CHECK_NEAR(packs[0].balancer_resistance_ohm, 33.0f, 1e-5f);
        CHECK_NEAR(packs[5].balancer_resistance_ohm, 33.0f, 1e-5f);
        CHECK_NEAR(packs[0].balancer_line_resistance_ohm[0], 0.08f, 1e-5f);
        CHECK_NEAR(packs[0].balancer_line_resistance_ohm[16], 0.096f, 1e-5f);
        free(packs);
        packs = NULL;
    }

    /* Falsche Laenge (eine Zelle zu wenig) -> Fehler. */
    json_object *short_lines = json_object_new_array();
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        json_object_array_add(short_lines, json_object_new_double(0.1));
    json_object_object_add(batt, "Balancer Line Resistance [Ohm]",
                           short_lines);
    json_object_to_file(path, root);
    rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK(rc != BMS_OK);
    CHECK(packs == NULL);

    /* Leitungswerte ohne Balancerwiderstand -> Fehler. */
    json_object_object_add(hw, "Balancer Resistor [Ohm]",
                           json_object_new_double(0.0));
    json_object *valid_lines = json_object_new_array();
    for (unsigned i = 0; i < BMS_CELL_NODES; i++)
        json_object_array_add(valid_lines, json_object_new_double(0.1));
    json_object_object_add(batt, "Balancer Line Resistance [Ohm]",
                           valid_lines);
    json_object_to_file(path, root);
    rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK(rc != BMS_OK);
    CHECK(packs == NULL);

    /* Leitungswiderstand groesser als das Zehnfache -> unplausibel. */
    json_object_object_add(hw, "Balancer Resistor [Ohm]",
                           json_object_new_double(1.0));
    json_object *big_lines = json_object_new_array();
    for (unsigned i = 0; i < BMS_CELL_NODES; i++)
        json_object_array_add(big_lines, json_object_new_double(15.0));
    json_object_object_add(batt, "Balancer Line Resistance [Ohm]", big_lines);
    json_object_to_file(path, root);
    rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK(rc != BMS_OK);
    CHECK(packs == NULL);

    /* Unterschiedlicher Balancerwiderstand pro Pack ist erlaubt. */
    json_object_object_add(hw, "Balancer Resistor [Ohm]",
                           json_object_new_double(33.0));
    json_object *line_ok = json_object_new_array();
    for (unsigned i = 0; i < BMS_CELL_NODES; i++)
        json_object_array_add(line_ok, json_object_new_double(0.1));
    json_object_object_add(batt, "Balancer Line Resistance [Ohm]", line_ok);
    json_object *pack_arr = NULL;
    CHECK(json_object_object_get_ex(root, "packs", &pack_arr));
    if (pack_arr && json_object_array_length(pack_arr) > 0) {
        json_object *first = json_object_array_get_idx(pack_arr, 0);
        json_object *first_hw = json_object_new_object();
        json_object_object_add(first_hw, "Balancer Resistor [Ohm]",
                               json_object_new_double(34.0));
        json_object_object_add(first, "Hardware Configuration", first_hw);
    }
    json_object_to_file(path, root);
    rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK_MSG(rc == BMS_OK, "%s", err);
    if (rc == BMS_OK) {
        CHECK_NEAR(packs[0].balancer_resistance_ohm, 34.0f, 1e-5f);
        CHECK_NEAR(packs[1].balancer_resistance_ohm, 33.0f, 1e-5f);
        free(packs);
        packs = NULL;
    }

    json_object_put(root);
    unlink(path);
    rmdir(dir);
    free(dir);
}

TEST(test_mqtt_config)
{
    char input[512];
    snprintf(input, sizeof(input), "%s/config/bms.json", BMS_TEST_SOURCE_DIR);
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;

    json_object *root = json_object_from_file(input);
    json_object *sys = NULL;
    json_object *mqtt = NULL;
    CHECK(root != NULL);
    if (!root)
        return;
    CHECK(json_object_object_get_ex(root, "system", &sys));
    if (sys)
        CHECK(json_object_object_get_ex(sys, "mqtt", &mqtt));
    if (!sys || !mqtt) {
        json_object_put(root);
        return;
    }

    json_object_object_add(mqtt, "enabled", json_object_new_boolean(1));
    json_object_object_add(mqtt, "host",
                           json_object_new_string("192.168.1.10"));
    json_object_object_add(mqtt, "port", json_object_new_int(1884));
    json_object_object_add(mqtt, "client_id",
                           json_object_new_string("bms-test"));
    json_object_object_add(mqtt, "topic",
                           json_object_new_string("bms/test"));
    json_object_object_add(mqtt, "user", json_object_new_string("user"));
    json_object_object_add(mqtt, "password",
                           json_object_new_string("secret"));
    json_object_object_add(mqtt, "interval_s", json_object_new_int(5));
    json_object_object_add(mqtt, "timeout_ms", json_object_new_int(1500));
    json_object_object_add(mqtt, "reconnect_s", json_object_new_int(2));
    json_object_object_add(mqtt, "batch_rows", json_object_new_int(128));

    char path[512];
    snprintf(path, sizeof(path), "%s/mqtt.json", dir);
    json_object_to_file(path, root);

    bms_global_config global;
    bms_pack_config *packs = NULL;
    uint32_t count = 0;
    char err[256];
    int rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK_MSG(rc == BMS_OK, "%s", err);
    if (rc == BMS_OK) {
        CHECK_INT(global.mqtt_enabled, 1);
        CHECK_STREQ(global.mqtt_host, "192.168.1.10");
        CHECK_INT(global.mqtt_port, 1884);
        CHECK_STREQ(global.mqtt_client_id, "bms-test");
        CHECK_STREQ(global.mqtt_topic, "bms/test");
        CHECK_STREQ(global.mqtt_user, "user");
        CHECK_STREQ(global.mqtt_password, "secret");
        CHECK_INT(global.mqtt_interval_s, 5);
        CHECK_INT(global.mqtt_timeout_ms, 1500);
        CHECK_INT(global.mqtt_reconnect_s, 2);
        CHECK_INT(global.mqtt_batch_rows, 128);
        free(packs);
        packs = NULL;
    }

    /* Wildcards sind in einem PUBLISH-Topic ungueltig. */
    json_object_object_add(mqtt, "topic", json_object_new_string("bms/#"));
    json_object_to_file(path, root);
    rc = bms_json_load(path, &global, &packs, &count, err, sizeof(err));
    CHECK(rc != BMS_OK);
    CHECK(packs == NULL);

    json_object_put(root);
    unlink(path);
    rmdir(dir);
    free(dir);
}

static void run_tests(void)
{
    RUN(test_load_default_config);
    RUN(test_mb31_config);
    RUN(test_raw_register_value_range);
    RUN(test_raw_registers_and_override);
    RUN(test_balancing_resistance_validation);
    RUN(test_mqtt_config);
    RUN(test_invalid_configs);
}

TEST_MAIN("configbuilder/json")
