#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/common.h"
#include "bms/model.h"
#include "bms/util.h"
#include "bms_test.h"
#include "checks.h"

static void fill(bms_snapshot *snap)
{
    memset(snap, 0, sizeof(*snap));
    snap->hdr.magic = 0x314D5342u;
    snap->hdr.abi_version = BMS_ABI_VERSION;
    snap->hdr.pack_count = 1;
    snap->hdr.cycle = 1;
    snap->hdr.alive = 1;
    snap->hdr.bus_voltage = 51.2f;
    snap->hdr.bus_voltage_valid = 1;
    snap->hdr.total_voltage = 51.2f;
    snap->hdr.total_current = -10.0f;
    snap->hdr.total_soc = 60.0f;
    snap->hdr.packs_with_faults = 0;

    bms_pack_pdo *p = &snap->packs[0];
    p->id = 1;
    bms_strlcpy(p->name, "String 1", BMS_NAME_MAX);
    p->valid = 1;
    p->afe_state = BMS_AFE_RUN;
    p->power_state = BMS_POWER_ON;
    p->soc = 60.0f;
    p->pack_voltage = 52.48f;
    p->cell_sum_voltage = 52.48f;
    p->current = -10.0f;
    p->available_charge_current = 125.0f;
    p->available_discharge_current = -125.0f;
    p->die_temperature = 30.0f;
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        p->cell_voltage[i] = 3.28f;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        p->ntc_temperature[i] = 25.0f;
}

static bms_mon_event *find_event(bms_mon_report *report, const char *key)
{
    for (unsigned i = 0; i < report->count; i++)
        if (strcmp(report->events[i].key, key) == 0)
            return &report->events[i];
    return NULL;
}

TEST(test_initial_ok)
{
    bms_snapshot snap;
    bms_monitor_state state;
    bms_mon_report report;
    fill(&snap);
    bms_monitor_init(&state);
    bms_monitor_check(&state, &snap, 1000, 3000, &report);
    CHECK(find_event(&report, "stale") == NULL);
    CHECK(find_event(&report, "fault-new") == NULL);
    CHECK(find_event(&report, "cell-invalid") == NULL);
    CHECK(find_event(&report, "bus") != NULL); /* erste Meldung: gültig */
}

TEST(test_fault_transition)
{
    bms_snapshot snap;
    bms_monitor_state state;
    bms_mon_report report;
    fill(&snap);
    bms_monitor_init(&state);
    bms_monitor_check(&state, &snap, 1000, 3000, &report);

    snap.hdr.cycle = 2;
    snap.packs[0].faults = BMS_FAULT_CELL_OVER_VOLTAGE;
    snap.packs[0].latched_faults = snap.packs[0].faults;
    snap.hdr.packs_with_faults = 1;
    bms_monitor_check(&state, &snap, 1250, 3000, &report);
    bms_mon_event *ev = find_event(&report, "fault-new");
    CHECK(ev != NULL);
    CHECK(ev && ev->severity == BMS_MON_ERROR);
    CHECK(ev && strstr(ev->text, "CELL_OVER_VOLTAGE") != NULL);
    CHECK(find_event(&report, "fault-count") != NULL);

    snap.hdr.cycle = 3;
    snap.packs[0].faults = 0;
    snap.packs[0].latched_faults = 0;
    snap.hdr.packs_with_faults = 0;
    bms_monitor_check(&state, &snap, 1500, 3000, &report);
    ev = find_event(&report, "fault-clear");
    CHECK(ev != NULL);
    CHECK(ev && ev->severity == BMS_MON_INFO);
}

TEST(test_stale_detection)
{
    bms_snapshot snap;
    bms_monitor_state state;
    bms_mon_report report;
    fill(&snap);
    bms_monitor_init(&state);
    bms_monitor_check(&state, &snap, 1000, 3000, &report);
    bms_monitor_check(&state, &snap, 2000, 3000, &report);
    CHECK(find_event(&report, "stale") == NULL);
    bms_monitor_check(&state, &snap, 5000, 3000, &report);
    CHECK(find_event(&report, "stale") != NULL);

    snap.hdr.alive = 0;
    bms_monitor_check(&state, &snap, 6000, 3000, &report);
    CHECK(find_event(&report, "alive") != NULL);
}

TEST(test_invalid_measurements)
{
    bms_snapshot snap;
    bms_monitor_state state;
    bms_mon_report report;
    fill(&snap);
    bms_monitor_init(&state);
    bms_monitor_check(&state, &snap, 1000, 3000, &report);

    snap.hdr.cycle = 2;
    snap.packs[0].cell_voltage[3] = 9.0f;
    bms_monitor_check(&state, &snap, 1250, 3000, &report);
    CHECK(find_event(&report, "cell-invalid") != NULL);

    snap.hdr.cycle = 3;
    snap.packs[0].cell_voltage[3] = 3.28f;
    snap.packs[0].cell_voltage[4] = 3.60f;
    snap.packs[0].cell_voltage[5] = 3.20f;
    bms_monitor_check(&state, &snap, 1400, 3000, &report);
    CHECK(find_event(&report, "cell-spread") != NULL);

    snap.hdr.cycle = 4;
    snap.packs[0].cell_voltage[4] = 3.28f;
    snap.packs[0].cell_voltage[5] = 3.28f;
    snap.packs[0].ntc_temperature[0] = 200.0f;
    bms_monitor_check(&state, &snap, 1500, 3000, &report);
    CHECK(find_event(&report, "temp-invalid") != NULL);

    snap.hdr.cycle = 5;
    snap.packs[0].ntc_temperature[0] = 25.0f;
    snap.packs[0].current = 200.0f;
    bms_monitor_check(&state, &snap, 1750, 3000, &report);
    CHECK(find_event(&report, "current-limit") != NULL);
}

TEST(test_bus_and_afe)
{
    bms_snapshot snap;
    bms_monitor_state state;
    bms_mon_report report;
    fill(&snap);
    bms_monitor_init(&state);
    bms_monitor_check(&state, &snap, 1000, 3000, &report);

    snap.hdr.cycle = 2;
    snap.hdr.bus_voltage_valid = 0;
    bms_monitor_check(&state, &snap, 1250, 3000, &report);
    CHECK(find_event(&report, "bus") != NULL);
    CHECK(find_event(&report, "bus-invalid") != NULL);

    snap.hdr.cycle = 3;
    snap.hdr.bus_voltage_valid = 1;
    snap.packs[0].afe_state = BMS_AFE_FAULT;
    snap.packs[0].spi_error_count = 3;
    snap.packs[0].spi_consecutive_errors = 3;
    bms_monitor_check(&state, &snap, 1500, 3000, &report);
    CHECK(find_event(&report, "afe-fault") != NULL);
    CHECK(find_event(&report, "spi-errors") != NULL);
}

static void run_tests(void)
{
    RUN(test_initial_ok);
    RUN(test_fault_transition);
    RUN(test_stale_detection);
    RUN(test_invalid_measurements);
    RUN(test_bus_and_afe);
}

TEST_MAIN("monitord/checks")
