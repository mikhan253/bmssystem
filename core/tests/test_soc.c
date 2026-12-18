#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/config.h"
#include "bms/soc.h"
#include "bms/util.h"
#include "bms_test.h"

static void setup(bms_soc_model *model, bms_pack_config *cfg)
{
    bms_config_pack_defaults(cfg);
    bms_soc_model_init(model, cfg);
}

static void init_persist(bms_pack_persist *p, const bms_soc_model *model,
                         float cell_voltage)
{
    float cells[BMS_CELLS_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = cell_voltage;
    bms_soc_persist_init(p, model, cells, BMS_CELLS_PER_PACK);
}

static void step(bms_soc_model *model, bms_pack_persist *p, float current,
                 float dt_s, float cell_voltage, float temp)
{
    float cells[BMS_CELLS_PER_PACK];
    float temps[BMS_NTC_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = cell_voltage;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        temps[i] = temp;
    bms_soc_update(model, p, current, dt_s, cells, BMS_CELLS_PER_PACK, temps,
                   BMS_NTC_PER_PACK);
}

/* Führt n Schritte aus und liefert die Anzahl der Voll-Synchronisationen. */
static int run_steps(bms_soc_model *model, bms_pack_persist *p, float current,
                     float dt_s, float cell_voltage, float temp, int n)
{
    int syncs = 0;
    float cells[BMS_CELLS_PER_PACK];
    float temps[BMS_NTC_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = cell_voltage;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        temps[i] = temp;
    for (int i = 0; i < n; i++) {
        if (bms_soc_update(model, p, current, dt_s, cells, BMS_CELLS_PER_PACK,
                           temps, BMS_NTC_PER_PACK) == BMS_SOC_SYNC_FULL)
            syncs++;
    }
    return syncs;
}

TEST(test_ocv_interpolation)
{
    bms_pack_config cfg;
    bms_soc_model model;
    setup(&model, &cfg);
    CHECK_NEAR(bms_soc_ocv_from_soc(&model, 50.0f), 3.26f, 1e-4f);
    CHECK_NEAR(bms_soc_from_ocv(&model, 3.26f), 50.0f, 1e-3f);
    CHECK_NEAR(bms_soc_from_ocv(&model, 2.0f), 0.0f, 1e-3f);
    CHECK_NEAR(bms_soc_from_ocv(&model, 4.0f), 100.0f, 1e-3f);
    CHECK_NEAR(bms_soc_ocv_from_soc(&model, 0.0f), 2.50f, 1e-4f);
    CHECK_NEAR(bms_soc_ocv_from_soc(&model, 100.0f), 3.40f, 1e-4f);
}

TEST(test_persist_init)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    CHECK_INT(p.initialized, 1);
    CHECK_INT(p.version, BMS_STATE_VERSION);
    CHECK_NEAR(bms_soc_pack_soc(&p), 50.0f, 1e-3f);
    CHECK_NEAR(p.throughput_ah, 0.0f, 1e-6f);
    CHECK_NEAR(p.cycle_count, 0.0f, 1e-6f);
    CHECK_INT(p.full_synced, 0);
}

TEST(test_persist_init_without_valid_cells)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    float cells[BMS_CELLS_PER_PACK];
    memset(cells, 0, sizeof(cells));
    bms_soc_persist_init(&p, &model, cells, BMS_CELLS_PER_PACK);
    CHECK_INT(p.initialized, 1);
    CHECK_NEAR(bms_soc_pack_soc(&p), 50.0f, 1e-6f);
}

TEST(test_coulomb_counting)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    float cells[BMS_CELLS_PER_PACK];
    float temps[BMS_NTC_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = 3.26f;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        temps[i] = 25.0f;

    /* 31.4 A für eine Stunde = 10 % von 314 Ah. */
    bms_soc_update(&model, &p, 31.4f, 3600.0f, cells, BMS_CELLS_PER_PACK,
                   temps, BMS_NTC_PER_PACK);
    CHECK_NEAR(bms_soc_pack_soc(&p), 60.0f, 0.05f);
    CHECK_NEAR(p.throughput_ah, 31.4f, 1e-3f);
    CHECK_NEAR(p.cycle_count, 31.4f / 628.0f, 1e-4f);

    init_persist(&p, &model, 3.26f);
    bms_soc_update(&model, &p, -31.4f, 1800.0f, cells, BMS_CELLS_PER_PACK,
                   temps, BMS_NTC_PER_PACK);
    CHECK_NEAR(bms_soc_pack_soc(&p), 45.0f, 0.05f);
    CHECK_NEAR(p.throughput_ah, 15.7f, 1e-3f);
}

TEST(test_cycle_count)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    /* 2*Cnom Durchsatz = ein äquivalenter Vollzyklus. */
    step(&model, &p, 628.0f, 3600.0f, 3.26f, 25.0f);
    CHECK_NEAR(p.cycle_count, 1.0f, 1e-3f);
}

TEST(test_soc_clamped)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    step(&model, &p, -1000.0f, 3600.0f, 3.26f, 25.0f);
    CHECK_NEAR(bms_soc_pack_soc(&p), 0.0f, 1e-6f);
    init_persist(&p, &model, 3.26f);
    step(&model, &p, 1000.0f, 3600.0f, 3.26f, 25.0f);
    CHECK_NEAR(bms_soc_pack_soc(&p), 100.0f, 1e-6f);
}

TEST(test_invalid_current_ignored)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    float cells[BMS_CELLS_PER_PACK];
    float temps[BMS_NTC_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = 3.26f;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        temps[i] = 25.0f;

    int rc = bms_soc_update(&model, &p, NAN, 1.0f, cells, BMS_CELLS_PER_PACK,
                            temps, BMS_NTC_PER_PACK);
    CHECK_INT(rc, BMS_SOC_SYNC_NONE);
    CHECK_NEAR(bms_soc_pack_soc(&p), 50.0f, 1e-3f);
    CHECK_NEAR(p.throughput_ah, 0.0f, 1e-6f);
}

TEST(test_full_charge_sync)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    /* Kriterien: 5 A Taperstrom, 3,50 V mittlere Zellspannung, 25 degC,
     * Haltezeit 60 s. */
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.50f, 25.0f, 59), 0);
    CHECK(p.full_timer_s < 60.0f);
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.50f, 25.0f, 1), 1);
    CHECK_NEAR(bms_soc_pack_soc(&p), 100.0f, 1e-6f);
    CHECK_INT(p.full_synced, 1);
    CHECK_NEAR(p.full_timer_s, 0.0f, 1e-6f);

    /* Im selben Voll-Abschnitt wird nur einmal synchronisiert und der
     * Haltezeit-Zähler bleibt stehen. */
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.50f, 25.0f, 120), 0);
    CHECK_NEAR(p.full_timer_s, 0.0f, 1e-6f);

    /* Ende des Ladeabschnitts setzt die Erkennung zurück. */
    step(&model, &p, -1.0f, 1.0f, 3.40f, 25.0f);
    CHECK_INT(p.full_synced, 0);
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.50f, 25.0f, 60), 1);
}

TEST(test_full_charge_requires_low_current)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    /* 10 A liegen über dem Taperstrom von 6,28 A. */
    CHECK_INT(run_steps(&model, &p, 10.0f, 1.0f, 3.50f, 25.0f, 120), 0);
    CHECK_INT(p.full_synced, 0);
}

TEST(test_full_charge_requires_voltage)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.40f, 25.0f, 120), 0);
    CHECK_INT(p.full_synced, 0);
}

TEST(test_full_charge_requires_temperature)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.50f, 50.0f, 120), 0);
    CHECK_INT(run_steps(&model, &p, 5.0f, 1.0f, 3.50f, 0.0f, 120), 0);
    CHECK_INT(p.full_synced, 0);
}

TEST(test_full_charge_ignores_discharge)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    CHECK_INT(run_steps(&model, &p, -5.0f, 1.0f, 3.50f, 25.0f, 120), 0);
    CHECK_INT(p.full_synced, 0);
}

TEST(test_small_current_double_precision)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    /* 0,17 A ueber 24 h: float32 verliert diesen Beitrag bei SOC >= 64 %
     * vollstaendig, double muss ihn mit ca. 1,30 % abbilden. */
    p.soc = 64.0;
    step(&model, &p, 0.17f, 86400.0f, 3.26f, 25.0f);
    CHECK_NEAR(p.soc, 65.2994, 1e-3);
    CHECK_NEAR(p.throughput_ah, 4.08, 1e-6);
}

TEST(test_deadband_ignores_sensor_offset)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    /* Unter 0,1 A wird nicht integriert, damit der CADC-Offset den SOC
     * nicht ueber Tage verschiebt. */
    const double initial_soc = p.soc;
    step(&model, &p, 0.05f, 86400.0f, 3.26f, 25.0f);
    CHECK_NEAR(p.soc, initial_soc, 1e-12);
    CHECK_NEAR(p.throughput_ah, 0.0, 1e-9);
}

TEST(test_large_throughput_accumulates)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);

    /* 20000 Ah entsprechen ca. 32 Vollzyklen. float32 wuerde den Zaehler
     * bereits nach wenigen tausend Ah einfrieren. */
    step(&model, &p, 1.0f, 20000.0f * 3600.0f, 3.26f, 25.0f);
    CHECK_NEAR(p.throughput_ah, 20000.0, 1e-6);
    CHECK_NEAR(p.cycle_count, 20000.0 / 628.0, 1e-6);
}

TEST(test_capacity_helpers)
{
    bms_pack_config cfg;
    bms_soc_model model;
    bms_pack_persist p;
    setup(&model, &cfg);
    init_persist(&p, &model, 3.26f);
    p.soc = 50.0f;
    CHECK_NEAR(bms_soc_total_capacity_ah(&model), 314.0f, 1e-4f);
    CHECK_NEAR(bms_soc_available_capacity_ah(&model, &p), 157.0f, 0.1f);
    p.soc = 90.0f;
    CHECK_NEAR(bms_soc_available_capacity_ah(&model, &p), 282.6f, 0.1f);
}

static void run_tests(void)
{
    RUN(test_ocv_interpolation);
    RUN(test_persist_init);
    RUN(test_persist_init_without_valid_cells);
    RUN(test_coulomb_counting);
    RUN(test_cycle_count);
    RUN(test_soc_clamped);
    RUN(test_invalid_current_ignored);
    RUN(test_small_current_double_precision);
    RUN(test_deadband_ignores_sensor_offset);
    RUN(test_large_throughput_accumulates);
    RUN(test_full_charge_sync);
    RUN(test_full_charge_requires_low_current);
    RUN(test_full_charge_requires_voltage);
    RUN(test_full_charge_requires_temperature);
    RUN(test_full_charge_ignores_discharge);
    RUN(test_capacity_helpers);
}

TEST_MAIN("soc")
