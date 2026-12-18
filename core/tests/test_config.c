#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bms/common.h"
#include "bms/config.h"
#include "bms/util.h"
#include "bms_test.h"

TEST(test_defaults_valid)
{
    bms_global_config global;
    bms_pack_config pack;
    char err[256];
    bms_config_global_defaults(&global);
    bms_config_pack_defaults(&pack);
    CHECK_INT(bms_config_validate_global(&global, err, sizeof(err)), BMS_OK);
    CHECK_MSG(bms_config_validate_pack(&pack, err, sizeof(err)) == BMS_OK,
              "%s", err);
    /* Globales Entladelimit ist standardmaessig aus. */
    CHECK_NEAR(global.max_total_discharge_current_a, 0.0f, 1e-6f);
}

TEST(test_invalid_global_total_limit)
{
    bms_global_config global;
    char err[256];

    bms_config_global_defaults(&global);
    global.max_total_discharge_current_a = -1.0f;
    CHECK_INT(bms_config_validate_global(&global, err, sizeof(err)),
              BMS_ERR_RANGE);

    bms_config_global_defaults(&global);
    global.max_total_discharge_current_a = 100001.0f;
    CHECK_INT(bms_config_validate_global(&global, err, sizeof(err)),
              BMS_ERR_RANGE);

    bms_config_global_defaults(&global);
    global.max_total_discharge_current_a = 300.0f;
    CHECK_INT(bms_config_validate_global(&global, err, sizeof(err)), BMS_OK);
}

TEST(test_invalid_pack)
{
    bms_pack_config pack;
    char err[256];
    bms_config_pack_defaults(&pack);
    pack.nominal_capacity_ah = 0.0f;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    bms_config_pack_defaults(&pack);
    pack.cell_over_voltage_v = 2.0f;
    pack.cell_under_voltage_v = 3.0f;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Clear-Schwellen muessen innerhalb des Fensters zur Set-Schwelle
     * liegen, sonst waere die Hysterese wirkungslos oder verkehrt. */
    bms_config_pack_defaults(&pack);
    pack.cell_over_voltage_clear_v = pack.cell_over_voltage_v;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    bms_config_pack_defaults(&pack);
    pack.cell_under_voltage_clear_v = pack.cell_under_voltage_v;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    bms_config_pack_defaults(&pack);
    pack.current_table_temp_c[3] = pack.current_table_temp_c[2];
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    bms_config_pack_defaults(&pack);
    pack.register_count = 1;
    pack.registers[0].address = 0x84;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Voll-Ladekriterien: Spannung über der Zell-OV-Schwelle. */
    bms_config_pack_defaults(&pack);
    pack.soc_full_cell_voltage_v = pack.cell_over_voltage_v + 0.05f;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Taperstrom muss positiv sein. */
    bms_config_pack_defaults(&pack);
    pack.soc_full_charge_current_a = 0.0f;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Temperaturfenster muss aufsteigend sein. */
    bms_config_pack_defaults(&pack);
    pack.soc_full_max_temp_c = pack.soc_full_min_temp_c;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Haltezeit darf nicht 0 sein. */
    bms_config_pack_defaults(&pack);
    pack.soc_full_hold_s = 0.0f;
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Der Daemon erwartet 4 Basisframes pro Messsatz (250 ms). */
    bms_config_pack_defaults(&pack);
    pack.register_count = 1;
    pack.registers[0].address = 0x3A;
    pack.registers[0].value = 8; /* SCAN Period 8 */
    CHECK_INT(bms_config_validate_pack(&pack, err, sizeof(err)),
              BMS_ERR_RANGE);
}

TEST(test_roundtrip)
{
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;
    bms_pack_config pack;
    bms_pack_config out;
    char err[256];
    bms_config_pack_defaults(&pack);
    bms_strlcpy(pack.name, "Testpack", sizeof(pack.name));
    pack.register_count = 2;
    pack.registers[0].address = 0x14;
    pack.registers[0].value = 0x1234;
    pack.registers[1].address = 0x15;
    pack.registers[1].value = 0xABCD;

    char path[512];
    snprintf(path, sizeof(path), "%s/pack.bin", dir);
    CHECK_INT(bms_config_write(path, BMS_MAGIC_PACK, &pack, sizeof(pack)),
              BMS_OK);
    memset(&out, 0, sizeof(out));
    CHECK_INT(bms_config_read(path, BMS_MAGIC_PACK, &out, sizeof(out), err,
                              sizeof(err)),
              BMS_OK);
    CHECK_STREQ(out.name, "Testpack");
    CHECK_INT(out.register_count, 2);
    CHECK_INT(out.registers[1].value, 0xABCD);
    CHECK_NEAR(out.nominal_capacity_ah, 314.0f, 1e-4f);

    /* Falsche Magic. */
    CHECK_INT(bms_config_read(path, BMS_MAGIC_GLOBAL, &out, sizeof(out), err,
                              sizeof(err)),
              BMS_ERR_FORMAT);

    /* CRC beschaedigen. */
    uint8_t *raw = NULL;
    size_t size = 0;
    CHECK_INT(bms_read_file(path, &raw, &size), BMS_OK);
    raw[size - 1] ^= 0xFF;
    CHECK_INT(bms_write_file_atomic(path, raw, size, 0644), BMS_OK);
    free(raw);
    CHECK_INT(bms_config_read(path, BMS_MAGIC_PACK, &out, sizeof(out), err,
                              sizeof(err)),
              BMS_ERR_CRC);

    /* Version manipulieren. */
    bms_config_write(path, BMS_MAGIC_PACK, &pack, sizeof(pack));
    CHECK_INT(bms_read_file(path, &raw, &size), BMS_OK);
    bms_file_header *hdr = (bms_file_header *)raw;
    hdr->version = 999;
    bms_write_file_atomic(path, raw, size, 0644);
    free(raw);
    CHECK_INT(bms_config_read(path, BMS_MAGIC_PACK, &out, sizeof(out), err,
                              sizeof(err)),
              BMS_ERR_VERSION);

    unlink(path);
    rmdir(dir);
    free(dir);
}

TEST(test_read_global_only)
{
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;
    bms_global_config global;
    bms_global_config out;
    char err[256];
    bms_config_global_defaults(&global);
    bms_strlcpy(global.shm_name, "/nur_global", sizeof(global.shm_name));

    char path[512];
    snprintf(path, sizeof(path), "%s/global.bin", dir);
    CHECK_INT(bms_config_write(path, BMS_MAGIC_GLOBAL, &global,
                               sizeof(global)),
              BMS_OK);
    memset(&out, 0, sizeof(out));
    CHECK_INT(bms_config_read_global(dir, &out, err, sizeof(err)), BMS_OK);
    CHECK_STREQ(out.shm_name, "/nur_global");

    /* Fehlendes Verzeichnis wird als Fehler gemeldet, nicht als Default. */
    CHECK(bms_config_read_global("/kein-bms-test-verzeichnis", &out, err,
                                 sizeof(err)) != BMS_OK);

    unlink(path);
    rmdir(dir);
    free(dir);
}

TEST(test_load_dir_and_state)
{
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;

    bms_global_config global;
    bms_pack_config packs[BMS_MAX_PACKS];
    bms_config_global_defaults(&global);
    global.pack_count = 2;
    bms_strlcpy(global.state_dir, dir, sizeof(global.state_dir));
    for (uint32_t i = 0; i < 2; i++) {
        bms_config_pack_defaults(&packs[i]);
        snprintf(packs[i].name, sizeof(packs[i].name), "P%u", i + 1);
        packs[i].afe_index = i;
    }

    char path[512];
    snprintf(path, sizeof(path), "%s/global.bin", dir);
    CHECK_INT(bms_config_write(path, BMS_MAGIC_GLOBAL, &global,
                               sizeof(global)),
              BMS_OK);
    for (uint32_t i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/pack%u.bin", dir, i);
        CHECK_INT(bms_config_write(path, BMS_MAGIC_PACK, &packs[i],
                                   sizeof(packs[i])),
                  BMS_OK);
    }

    bms_global_config loaded_global;
    bms_pack_config loaded_packs[BMS_MAX_PACKS];
    uint32_t count = 0;
    char err[256];
    int rc = bms_config_load_dir(dir, &loaded_global, loaded_packs,
                                 BMS_MAX_PACKS, &count, err, sizeof(err));
    CHECK_INT(rc, 2);
    CHECK_INT(count, 2);
    CHECK_STREQ(loaded_packs[1].name, "P2");

    bms_pack_persist persist;
    memset(&persist, 0, sizeof(persist));
    persist.initialized = 1;
    persist.soc = 42.0f;
    persist.throughput_ah = 123.5f;
    persist.cycle_count = 0.4f;
    persist.full_timer_s = 12.0f;
    persist.full_synced = 0;
    CHECK_INT(bms_state_write(dir, 1, &persist), BMS_OK);
    bms_pack_persist state_out;
    memset(&state_out, 0, sizeof(state_out));
    CHECK_INT(bms_state_read(dir, 1, &state_out, err, sizeof(err)), BMS_OK);
    CHECK_INT(state_out.initialized, 1);
    CHECK_NEAR(state_out.soc, 42.0f, 1e-4f);
    CHECK_NEAR(state_out.throughput_ah, 123.5f, 1e-4f);
    CHECK_NEAR(state_out.cycle_count, 0.4f, 1e-4f);
    CHECK_NEAR(state_out.full_timer_s, 12.0f, 1e-4f);

    unlink(path);
    for (uint32_t i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/pack%u.bin", dir, i);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/global.bin", dir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/pack1_state.bin", dir);
    unlink(path);
    rmdir(dir);
    free(dir);
}

static int write_configs(const char *dir, const bms_global_config *global,
                         const bms_pack_config *packs)
{
    char path[512];
    int rc;

    snprintf(path, sizeof(path), "%s/global.bin", dir);
    rc = bms_config_write(path, BMS_MAGIC_GLOBAL, global, sizeof(*global));
    if (rc != BMS_OK)
        return rc;
    for (uint32_t i = 0; i < global->pack_count; i++) {
        snprintf(path, sizeof(path), "%s/pack%u.bin", dir, i);
        rc = bms_config_write(path, BMS_MAGIC_PACK, &packs[i], sizeof(packs[i]));
        if (rc != BMS_OK)
            return rc;
    }
    return BMS_OK;
}

TEST(test_cs_multiplexer_validation)
{
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;

    bms_global_config global;
    bms_global_config loaded_global;
    bms_pack_config packs[BMS_MAX_PACKS];
    bms_pack_config loaded_packs[BMS_MAX_PACKS];
    uint32_t count = 0;
    char err[256];

    bms_config_global_defaults(&global);
    global.pack_count = 2;
    for (uint32_t i = 0; i < 2; i++) {
        bms_config_pack_defaults(&packs[i]);
        snprintf(packs[i].name, sizeof(packs[i].name), "P%u", i + 1);
        packs[i].afe_index = i;
    }

    /* Ein CS-Pin adressiert nur 2 AFEs. */
    global.cs_pin_count = 1;
    packs[1].afe_index = 2;
    CHECK_INT(write_configs(dir, &global, packs), BMS_OK);
    CHECK_INT(bms_config_load_dir(dir, &loaded_global, loaded_packs,
                                  BMS_MAX_PACKS, &count, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Doppelte afe_index wuerde zweimal denselben AFE lesen. */
    global.cs_pin_count = 3;
    packs[1].afe_index = 0;
    CHECK_INT(write_configs(dir, &global, packs), BMS_OK);
    CHECK_INT(bms_config_load_dir(dir, &loaded_global, loaded_packs,
                                  BMS_MAX_PACKS, &count, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Mehrere Packs ohne CS-Multiplexer. */
    global.cs_pin_count = 0;
    packs[1].afe_index = 1;
    CHECK_INT(write_configs(dir, &global, packs), BMS_OK);
    CHECK_INT(bms_config_load_dir(dir, &loaded_global, loaded_packs,
                                  BMS_MAX_PACKS, &count, err, sizeof(err)),
              BMS_ERR_RANGE);

    /* Gueltige Konfiguration. */
    global.cs_pin_count = 3;
    CHECK_INT(write_configs(dir, &global, packs), BMS_OK);
    CHECK_INT(bms_config_load_dir(dir, &loaded_global, loaded_packs,
                                  BMS_MAX_PACKS, &count, err, sizeof(err)),
              2);

    char path[512];
    for (uint32_t i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/pack%u.bin", dir, i);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/global.bin", dir);
    unlink(path);
    rmdir(dir);
    free(dir);
}

TEST(test_measurement_frames)
{
    bms_pack_config pack;
    bms_config_pack_defaults(&pack);
    /* Ohne Scheduler-Register gilt der Standardmesssatz (4 Frames). */
    CHECK_INT(bms_config_measurement_frames(&pack), 4);

    pack.register_count = 1;
    pack.registers[0].address = 0x3A;
    pack.registers[0].value = 6; /* SCAN Period 4 -> Index 3 */
    CHECK_INT(bms_config_measurement_frames(&pack), 4);
    pack.registers[0].value = 8; /* SCAN Period 8 -> Index 4 */
    CHECK_INT(bms_config_measurement_frames(&pack), 8);
    pack.registers[0].value = 12; /* SCAN Period 32 -> Index 6 */
    CHECK_INT(bms_config_measurement_frames(&pack), 32);
    pack.registers[0].value = 0; /* jeder Basisframe */
    CHECK_INT(bms_config_measurement_frames(&pack), 1);

    /* Realer Wert aus config/bms.json: SCHEDULE = 0x5507. */
    pack.registers[0].value = 0x5507;
    CHECK_INT(bms_config_measurement_frames(&pack), 4);
}

static void run_tests(void)
{
    RUN(test_defaults_valid);
    RUN(test_invalid_global_total_limit);
    RUN(test_invalid_pack);
    RUN(test_roundtrip);
    RUN(test_read_global_only);
    RUN(test_load_dir_and_state);
    RUN(test_cs_multiplexer_validation);
    RUN(test_measurement_frames);
}

TEST_MAIN("config")
