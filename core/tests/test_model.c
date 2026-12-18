#include <math.h>
#include <string.h>

#include "bms/common.h"
#include "bms/model.h"
#include "bms_test.h"

static void init_pack(bms_pack_pdo *p, uint32_t id, float voltage, float current,
                      float soc, float capacity)
{
    memset(p, 0, sizeof(*p));
    p->id = id;
    p->valid = 1;
    p->afe_state = BMS_AFE_RUN;
    p->power_state = BMS_POWER_ON;
    p->mosfet_status = BMS_MOS_DSG | BMS_MOS_CHG;
    p->pack_voltage = voltage;
    p->current = current;
    p->soc = soc;
    p->total_capacity_ah = capacity;
}

TEST(test_aggregate_valid)
{
    bms_pack_pdo packs[2];
    bms_shm_header hdr;
    memset(&hdr, 0, sizeof(hdr));

    init_pack(&packs[0], 1, 52.0f, 10.0f, 50.0f, 100.0f);
    init_pack(&packs[1], 2, 54.0f, -4.0f, 70.0f, 300.0f);

    bms_model_aggregate(&hdr, packs, 2);
    CHECK_INT(hdr.pack_count, 2);
    CHECK_NEAR(hdr.total_voltage, 53.0f, 1e-4f);
    CHECK_NEAR(hdr.total_current, 6.0f, 1e-4f);
    CHECK_NEAR(hdr.total_soc, (50.0f * 100.0f + 70.0f * 300.0f) / 400.0f,
               1e-3f);
    CHECK_NEAR(hdr.total_power_w, 52.0f * 10.0f + 54.0f * -4.0f, 1e-3f);
    CHECK_INT(hdr.packs_with_faults, 0);
}

TEST(test_aggregate_skips_invalid)
{
    bms_pack_pdo packs[3];
    bms_shm_header hdr;
    memset(&hdr, 0, sizeof(hdr));

    init_pack(&packs[0], 1, 50.0f, 5.0f, 40.0f, 100.0f);
    init_pack(&packs[1], 2, 60.0f, 5.0f, 80.0f, 100.0f);
    packs[1].valid = 0;
    init_pack(&packs[2], 3, 60.0f, 5.0f, 60.0f, 100.0f);
    packs[2].faults = BMS_FAULT_CELL_UNDER_VOLTAGE;

    bms_model_aggregate(&hdr, packs, 3);
    /* Ungueltige Strings zaehlen weder in den Summen noch im Mittel. */
    CHECK_INT(hdr.pack_count, 3);
    CHECK_NEAR(hdr.total_voltage, 55.0f, 1e-4f);
    CHECK_NEAR(hdr.total_current, 10.0f, 1e-4f);
    CHECK_NEAR(hdr.total_soc, 50.0f, 1e-3f);
    CHECK_INT(hdr.packs_with_faults, 1);
}

TEST(test_aggregate_ignores_inactive_current)
{
    bms_pack_pdo packs[3];
    bms_shm_header hdr;
    memset(&hdr, 0, sizeof(hdr));

    init_pack(&packs[0], 1, 50.0f, -10.0f, 50.0f, 100.0f);
    init_pack(&packs[1], 2, 50.0f, -10.0f, 50.0f, 100.0f);
    /* Gültiger Messwert, aber kein geschlossener Pfad (z. B. nach einem
     * Neustart): Der eingefrorene Strom darf nicht in die Summe. */
    init_pack(&packs[2], 3, 60.0f, -100.0f, 50.0f, 100.0f);
    packs[2].afe_state = BMS_AFE_PROBE;
    packs[2].power_state = BMS_POWER_OFF;
    packs[2].mosfet_status = 0;

    bms_model_aggregate(&hdr, packs, 3);
    CHECK_NEAR(hdr.total_current, -20.0f, 1e-4f);
    CHECK_NEAR(hdr.total_power_w, -1000.0f, 1e-3f);
    CHECK_INT(hdr.packs_with_faults, 0);
}

TEST(test_total_discharge_current)
{
    bms_pack_pdo packs[4];
    memset(packs, 0, sizeof(packs));

    init_pack(&packs[0], 1, 52.0f, -10.0f, 50.0f, 100.0f);
    init_pack(&packs[1], 2, 52.0f, -4.0f, 50.0f, 100.0f);
    init_pack(&packs[2], 3, 52.0f, 2.0f, 50.0f, 100.0f);
    init_pack(&packs[3], 4, 52.0f, -100.0f, 50.0f, 100.0f);
    packs[3].valid = 0;

    /* Netto: -10 - 4 + 2 = -12 A; der ungültige String zählt nicht. */
    CHECK_NEAR(bms_model_total_discharge_current(packs, 4), 12.0f, 1e-6f);

    /* Ein String ohne geschlossenen Pfad zählt nicht, auch wenn sein letzter
     * Messwert noch als gültig im PDO steht. */
    packs[3].valid = 1;
    packs[3].afe_state = BMS_AFE_PROBE;
    packs[3].power_state = BMS_POWER_OFF;
    packs[3].mosfet_status = 0;
    CHECK_NEAR(bms_model_total_discharge_current(packs, 4), 12.0f, 1e-6f);

    packs[3].afe_state = BMS_AFE_RUN;
    packs[3].power_state = BMS_POWER_FAULT;
    CHECK_NEAR(bms_model_total_discharge_current(packs, 4), 12.0f, 1e-6f);

    packs[3].power_state = BMS_POWER_ON;
    packs[3].mosfet_status = 0;
    CHECK_NEAR(bms_model_total_discharge_current(packs, 4), 12.0f, 1e-6f);

    /* Erst mit geschlossenem Entladepfad zählt der Strom wieder. */
    packs[3].mosfet_status = BMS_MOS_DSG;
    CHECK_NEAR(bms_model_total_discharge_current(packs, 4), 112.0f, 1e-6f);

    /* Nur Ladestrom: keine Entladung. */
    packs[0].current = 10.0f;
    packs[1].current = 4.0f;
    packs[2].current = 2.0f;
    CHECK_NEAR(bms_model_total_discharge_current(packs, 3), 0.0f, 1e-6f);

    CHECK_NEAR(bms_model_total_discharge_current(NULL, 4), 0.0f, 1e-6f);
    CHECK_NEAR(bms_model_total_discharge_current(packs, 0), 0.0f, 1e-6f);
}

TEST(test_aggregate_capacity_fallback)
{
    bms_pack_pdo packs[2];
    bms_shm_header hdr;
    memset(&hdr, 0, sizeof(hdr));

    /* total_capacity_ah fehlt: available_capacity_ah wird verwendet. */
    init_pack(&packs[0], 1, 52.0f, 0.0f, 20.0f, 0.0f);
    packs[0].available_capacity_ah = 50.0f;
    /* Beide Kapazitaeten 0: Gewicht 1, damit der SOC nicht durch 0 teilt. */
    init_pack(&packs[1], 2, 52.0f, 0.0f, 60.0f, 0.0f);
    packs[1].available_capacity_ah = 0.0f;

    bms_model_aggregate(&hdr, packs, 2);
    CHECK_NEAR(hdr.total_soc, (20.0f * 50.0f + 60.0f * 1.0f) / 51.0f, 1e-3f);

    /* Kein gueltiger String: keine Division durch 0. */
    packs[0].valid = 0;
    packs[1].valid = 0;
    bms_model_aggregate(&hdr, packs, 2);
    CHECK_NEAR(hdr.total_voltage, 0.0f, 1e-6f);
    CHECK_NEAR(hdr.total_soc, 0.0f, 1e-6f);
}

TEST(test_current_known)
{
    bms_pack_pdo packs[3];
    bms_shm_header hdr;
    memset(&hdr, 0, sizeof(hdr));

    init_pack(&packs[0], 1, 52.0f, -10.0f, 50.0f, 100.0f);
    init_pack(&packs[1], 2, 52.0f, -6.0f, 50.0f, 100.0f);
    init_pack(&packs[2], 3, 52.0f, 0.0f, 50.0f, 100.0f);

    CHECK_INT(bms_model_current_known(packs, 3), 1);
    bms_model_aggregate(&hdr, packs, 3);
    CHECK_INT(hdr.total_current_valid, 1);

    /* Kommunikationsfehler: Strom unbekannt, obwohl der Leistungspfad
     * physisch noch geschlossen sein kann (MOS fallen erst mit dem
     * Watchdog). */
    packs[1].valid = 0;
    packs[1].afe_state = BMS_AFE_FAULT;
    packs[1].power_state = BMS_POWER_FAULT;
    CHECK_INT(bms_model_current_known(packs, 3), 0);
    bms_model_aggregate(&hdr, packs, 3);
    CHECK_INT(hdr.total_current_valid, 0);

    /* OFF ist exakt 0 A: die Ausgaenge sind nachweislich aus, der Strom
     * gilt als bekannt, auch ohne gueltigen Messsatz. */
    packs[1].power_state = BMS_POWER_OFF;
    packs[1].mosfet_status = 0;
    CHECK_INT(bms_model_current_known(packs, 3), 1);
    bms_model_aggregate(&hdr, packs, 3);
    CHECK_INT(hdr.total_current_valid, 1);

    /* Gueltiger Messsatz, aber kein endlicher Strom: unbekannt. */
    packs[1].power_state = BMS_POWER_ON;
    packs[1].valid = 1;
    packs[1].current = NAN;
    CHECK_INT(bms_model_current_known(packs, 3), 0);

    packs[1].current = 0.0f;
    CHECK_INT(bms_model_current_known(packs, 3), 1);
    CHECK_INT(bms_model_current_known(NULL, 3), 1);
    CHECK_INT(bms_model_current_known(packs, 0), 1);
}

static void run_tests(void)
{
    RUN(test_aggregate_valid);
    RUN(test_aggregate_skips_invalid);
    RUN(test_aggregate_ignores_inactive_current);
    RUN(test_aggregate_capacity_fallback);
    RUN(test_total_discharge_current);
    RUN(test_current_known);
}

TEST_MAIN("model")
