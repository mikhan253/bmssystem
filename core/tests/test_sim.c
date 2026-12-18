#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/afe.h"
#include "bms/config.h"
#include "bms/control.h"
#include "bms/ipc.h"
#include "bms/sim.h"
#include "bms/util.h"
#include "bms_test.h"

static bms_sim *make_sim(bms_pack_config packs[2],
                         bms_global_config *global)
{
    bms_config_global_defaults(global);
    global->pack_count = 2;
    for (int i = 0; i < 2; i++) {
        bms_config_pack_defaults(&packs[i]);
        snprintf(packs[i].name, sizeof(packs[i].name), "String %d", i + 1);
        packs[i].afe_index = (uint32_t)i;
    }
    char err[128];
    bms_sim *sim = bms_sim_create(global, packs, 2, 1234, err, sizeof(err));
    CHECK_MSG(sim != NULL, "%s", err);
    return sim;
}

TEST(test_measurements)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    CHECK_INT(bms_sim_transport(sim, &t), BMS_OK);

    bms_afe_raw raw;
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_OK);
    bms_afe_measurement m;
    bms_afe_convert(&raw, &packs[0], &m);
    CHECK_MSG(m.pack_voltage > 45.0f && m.pack_voltage < 60.0f,
              "Vpack=%.3f", m.pack_voltage);
    CHECK_MSG(m.cells[0] > 3.0f && m.cells[0] < 3.6f, "Vcell=%.3f",
              m.cells[0]);
    CHECK_MSG(m.ntc[0] > 15.0f && m.ntc[0] < 30.0f, "T=%.2f", m.ntc[0]);
    CHECK_MSG(m.current > -1.0f && m.current < 1.0f, "I=%.2f", m.current);

    float bus = 0.0f;
    CHECK_INT(bms_sim_bus_voltage(sim, &bus), BMS_OK);
    CHECK(bus > 45.0f && bus < 60.0f);
    bms_sim_destroy(sim);
}

TEST(test_discharge_and_direction)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);
    bms_sim_set_load(sim, 20.0f);

    /* Nur CHG: Bei Entladewunsch darf kein Strom fließen. */
    CHECK_INT(t.select(t.ctx, 0), BMS_OK);
    bms_afe_set_mos(&t, 0, BMS_MOS_CHG);
    CHECK_INT(t.select(t.ctx, 1), BMS_OK);
    bms_afe_set_mos(&t, 1, BMS_MOS_CHG);
    bms_sim_step(sim, 1.0f);
    CHECK_NEAR(bms_sim_pack_current(sim, 0), 0.0f, 1e-4f);

    /* DSG auf Pack 0: gesamter Strom über diesen String. */
    CHECK_INT(t.select(t.ctx, 0), BMS_OK);
    bms_afe_set_mos(&t, 0, BMS_MOS_DSG);
    bms_sim_step(sim, 1.0f);
    CHECK_NEAR(bms_sim_pack_current(sim, 0), -20.0f, 0.01f);
    CHECK_NEAR(bms_sim_pack_current(sim, 1), 0.0f, 1e-3f);

    float v_before = bms_sim_pack_voltage(sim, 0);
    float soc_before = bms_sim_true_soc(sim, 0);
    bms_sim_step(sim, 1.0f);
    CHECK(bms_sim_pack_voltage(sim, 0) < v_before);
    CHECK(bms_sim_true_soc(sim, 0) < soc_before);
    bms_sim_destroy(sim);
}

TEST(test_precharge)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);
    bms_sim_set_load(sim, 0.0f);

    /* Bus entladen. */
    for (int i = 0; i < 20; i++)
        bms_sim_step(sim, 0.5f);
    float bus_low = bms_sim_bus(sim);
    CHECK(bus_low < 5.0f);

    bms_afe_set_mos(&t, 0, BMS_MOS_PRE);
    for (int i = 0; i < 10; i++)
        bms_sim_step(sim, 0.25f);
    CHECK(bms_sim_bus(sim) > bus_low);
    CHECK(bms_sim_pack_current(sim, 0) < 0.0f);
    bms_sim_destroy(sim);
}

TEST(test_faults)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);

    bms_sim_set_fault(sim, BMS_SIM_FAULT_OVERTEMP);
    bms_sim_step(sim, 0.25f);
    bms_afe_status st;
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    CHECK(st.alert_flags0 & (1u << 13));
    bms_afe_raw raw;
    bms_afe_measurement m;
    bms_afe_read_measurements(&t, 0, &raw);
    bms_afe_convert(&raw, &packs[0], &m);
    CHECK_NEAR(m.ntc[0], 72.0f, 1.0f);
    CHECK_NEAR(m.die_temperature, 90.0f, 0.2f);
    CHECK_INT(t.select(t.ctx, 1), BMS_OK);
    CHECK_INT(bms_afe_read_measurements(&t, 1, &raw), BMS_OK);
    CHECK_INT(t.select(t.ctx, 0), BMS_OK);

    bms_sim_set_fault(sim, BMS_SIM_FAULT_CELL_UV);
    bms_sim_step(sim, 0.25f);
    bms_afe_read_measurements(&t, 0, &raw);
    bms_afe_convert(&raw, &packs[0], &m);
    CHECK_NEAR(m.cells[0], 2.35f, 1e-3f);

    bms_sim_set_fault(sim, BMS_SIM_FAULT_COMM);
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_ERR_IO);

    bms_sim_set_fault(sim, BMS_SIM_FAULT_BUS_INVALID);
    float bus;
    CHECK_INT(bms_sim_bus_voltage(sim, &bus), BMS_ERR_UNAVAILABLE);

    bms_sim_set_fault(sim, BMS_SIM_FAULT_NONE);
    CHECK_INT(bms_sim_bus_voltage(sim, &bus), BMS_OK);
    bms_sim_destroy(sim);
}

TEST(test_mux_fault)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    CHECK_INT(bms_sim_transport(sim, &t), BMS_OK);

    /* Der Mux faellt erst im laufenden Betrieb aus: bis dahin ist der zweite
     * String adressierbar, danach bleibt der zuletzt gewaehlte aktiv. */
    bms_sim_set_fault(sim, BMS_SIM_FAULT_MUX);
    CHECK_INT(t.select(t.ctx, 1), BMS_OK);
    for (int i = 0; i < 65; i++)
        bms_sim_step(sim, 0.125f);
    CHECK_INT(t.select(t.ctx, 0), BMS_OK);
    CHECK_INT(t.select(t.ctx, 1), BMS_ERR_IO);
    /* bms_afe_probe() scheitert schon an der Umschaltung und darf nicht in
     * String 1 hineinschreiben. */
    CHECK_INT(bms_afe_probe(&t, 1, NULL), BMS_ERR_IO);

    bms_sim_set_fault(sim, BMS_SIM_FAULT_NONE);
    CHECK_INT(t.select(t.ctx, 1), BMS_OK);
    bms_sim_destroy(sim);
}

TEST(test_wirebreak_diag)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);
    bms_sim_set_fault(sim, BMS_SIM_FAULT_WIREBREAK);

    bms_afe_diag_raw up;
    bms_afe_diag_raw down;
    CHECK_INT(bms_afe_diag_unlock(&t, 0), BMS_OK);
    CHECK_INT(bms_afe_diag_pullup(&t, 0), BMS_OK);
    CHECK_INT(bms_afe_diag_read(&t, 0, &up), BMS_OK);
    CHECK_INT(bms_afe_diag_pulldown(&t, 0), BMS_OK);
    CHECK_INT(bms_afe_diag_read(&t, 0, &down), BMS_OK);
    CHECK_INT(bms_afe_diag_clear(&t, 0), BMS_OK);

    uint16_t mask = bms_afe_diag_compare(&up, &down, 16,
                                         global.diag_wire_break_delta_lsb);
    CHECK_INT(mask, (1u << 3));
    bms_sim_destroy(sim);
}

TEST(test_wirebreak_top)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);
    bms_sim_set_fault(sim, BMS_SIM_FAULT_WIREBREAK_TOP);

    bms_afe_diag_raw up;
    bms_afe_diag_raw down;
    CHECK_INT(bms_afe_diag_unlock(&t, 0), BMS_OK);
    CHECK_INT(bms_afe_diag_pullup(&t, 0), BMS_OK);
    CHECK_INT(bms_afe_diag_read(&t, 0, &up), BMS_OK);
    CHECK_INT(bms_afe_diag_pulldown(&t, 0), BMS_OK);
    CHECK_INT(bms_afe_diag_read(&t, 0, &down), BMS_OK);
    CHECK_INT(bms_afe_diag_clear(&t, 0), BMS_OK);

    /* VBLK - SUM > 100 mV: nur der oberste Abgriff (Zelle 16) gilt als
     * unterbrochen. */
    uint16_t mask = bms_afe_diag_compare(&up, &down, 16,
                                         global.diag_wire_break_delta_lsb);
    CHECK_INT(mask, 1u << 15);
    bms_sim_destroy(sim);
}

TEST(test_pack_current_split)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);
    bms_sim_set_load(sim, 20.0f);
    CHECK_INT(t.select(t.ctx, 0), BMS_OK);
    bms_afe_set_mos(&t, 0, BMS_MOS_DSG);
    CHECK_INT(t.select(t.ctx, 1), BMS_OK);
    bms_afe_set_mos(&t, 1, BMS_MOS_DSG);
    bms_sim_step(sim, 0.25f);

    float i0 = bms_sim_pack_current(sim, 0);
    float i1 = bms_sim_pack_current(sim, 1);
    CHECK_NEAR(i0 + i1, -20.0f, 0.2f);
    CHECK_MSG(fabsf(i0 - i1) > 0.05f,
              "Strings teilen den Strom gleichmaessig: i0=%.3f i1=%.3f", i0, i1);
    bms_sim_destroy(sim);
}

TEST(test_profile_dynamics)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);
    bms_sim_set_load(sim, 20.0f);
    bms_sim_set_profile(sim, 1);
    CHECK_INT(t.select(t.ctx, 0), BMS_OK);
    bms_afe_set_mos(&t, 0, BMS_MOS_CHG | BMS_MOS_DSG);
    CHECK_INT(t.select(t.ctx, 1), BMS_OK);
    bms_afe_set_mos(&t, 1, BMS_MOS_CHG | BMS_MOS_DSG);

    int saw_charge = 0;
    int saw_discharge = 0;
    float lowest = 1e9f;
    float highest = -1e9f;
    for (int i = 0; i < 400; i++) {
        bms_sim_step(sim, 0.25f);
        float sum =
            bms_sim_pack_current(sim, 0) + bms_sim_pack_current(sim, 1);
        if (sum > 2.0f)
            saw_charge = 1;
        if (sum < -2.0f)
            saw_discharge = 1;
        if (sum < lowest)
            lowest = sum;
        if (sum > highest)
            highest = sum;
    }
    CHECK_MSG(saw_charge, "Profil laedt nie (max=%.2f)", highest);
    CHECK_MSG(saw_discharge, "Profil entlaedt nie (min=%.2f)", lowest);
    CHECK_MSG(highest - lowest > 15.0f, "Profil schwankt zu wenig: %.2f..%.2f",
              lowest, highest);
    bms_sim_destroy(sim);
}

TEST(test_balancing_active)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);

    CHECK_MSG(bms_sim_true_soc(sim, 0) > 90.0f, "Start-SOC=%.1f",
              bms_sim_true_soc(sim, 0));

    bms_afe_raw raw;
    bms_afe_measurement m;
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_OK);
    bms_afe_convert(&raw, &packs[0], &m);

    bms_pack_pdo pdo;
    memset(&pdo, 0, sizeof(pdo));
    memcpy(pdo.cell_voltage, m.cells, sizeof(pdo.cell_voltage));
    memcpy(pdo.ntc_temperature, m.ntc, sizeof(pdo.ntc_temperature));
    pdo.current = 0.0f;
    pdo.power_state = BMS_POWER_ON;

    uint32_t mask = bms_balancing_mask(&packs[0], &pdo);
    CHECK_MSG(mask != 0, "Balancing startet nie (Zellen %.3f..%.3f V)",
              m.cells[11], m.cells[5]);

    unsigned highest = 0;
    for (unsigned i = 1; i < BMS_CELLS_PER_PACK; i++)
        if (m.cells[i] > m.cells[highest])
            highest = i;
    CHECK_MSG((mask & (1u << highest)) != 0,
              "hoechste Zelle %u fehlt in Maske 0x%04x", highest + 1, mask);
    bms_sim_destroy(sim);
}

TEST(test_balancing_measurement_drop)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_config_global_defaults(&global);
    global.pack_count = 2;
    for (int i = 0; i < 2; i++) {
        bms_config_pack_defaults(&packs[i]);
        snprintf(packs[i].name, sizeof(packs[i].name), "String %d", i + 1);
        packs[i].afe_index = (uint32_t)i;
        packs[i].balancer_resistance_ohm = 10.0f;
        /* Alle Zellabgriffe haben 0,1 Ohm. */
        for (unsigned k = 0; k < BMS_CELL_NODES; k++)
            packs[i].balancer_line_resistance_ohm[k] = 0.1f;
    }
    char err[128];
    bms_sim *sim = bms_sim_create(&global, packs, 2, 1234, err, sizeof(err));
    CHECK_MSG(sim != NULL, "%s", err);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);

    bms_afe_raw raw;
    bms_afe_measurement before;
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_OK);
    bms_afe_convert(&raw, &packs[0], &before);

    /* Balancer fuer Zelle 5 einschalten. */
    CHECK_INT(t.write(t.ctx, 0, PB7170_REG_BLSWEN, 1u << 5), BMS_OK);
    CHECK_INT(t.write(t.ctx, 0, PB7170_REG_BLSW_CMD, 10), BMS_OK);
    bms_sim_step(sim, 0.001f);

    bms_afe_status st;
    bms_afe_measurement m;
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_OK);
    bms_afe_convert(&raw, &packs[0], &m);
    CHECK_INT(st.balancer_status, 1u << 5);

    /* Simulierter Abfall: Zelle 5 wird zu niedrig, die Nachbarn 4 und 6
     * durch den gemeinsamen Abgriff zu hoch gemessen. */
    CHECK(m.cells[5] < before.cells[5] - 1e-3f);
    CHECK(m.cells[4] > before.cells[4] + 1e-3f);
    CHECK(m.cells[6] > before.cells[6] + 1e-3f);
    CHECK_NEAR(m.cells[3], before.cells[3], 2e-4f);

    /* Die Daemon-Korrektur stellt die wahren Zellspannungen wieder her. */
    float added = bms_correct_balancing_cells(
        m.cells, packs[0].cell_count, st.balancer_status,
        packs[0].balancer_resistance_ohm,
        packs[0].balancer_line_resistance_ohm);
    CHECK_NEAR(m.cells[5], before.cells[5], 2e-4f);
    CHECK_NEAR(m.cells[4], before.cells[4], 2e-4f);
    CHECK_NEAR(m.cells[6], before.cells[6], 2e-4f);
    CHECK_NEAR(m.cells[3], before.cells[3], 2e-4f);
    /* In der Mitte heben sich die Messfehler in der Summe auf. */
    CHECK_NEAR(m.cell_sum_voltage + added, before.cell_sum_voltage, 5e-3f);

    /* Endzelle 0: die Zellsumme ist um I*R0 zu niedrig. */
    CHECK_INT(t.write(t.ctx, 0, PB7170_REG_BLSWEN, 1u << 0), BMS_OK);
    CHECK_INT(t.write(t.ctx, 0, PB7170_REG_BLSW_CMD, 10), BMS_OK);
    bms_sim_step(sim, 0.001f);
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_OK);
    bms_afe_convert(&raw, &packs[0], &m);
    CHECK_INT(st.balancer_status, 1u << 0);

    added = bms_correct_balancing_cells(
        m.cells, packs[0].cell_count, st.balancer_status,
        packs[0].balancer_resistance_ohm,
        packs[0].balancer_line_resistance_ohm);
    CHECK(added > 0.0f);
    CHECK_NEAR(m.cells[0], before.cells[0], 2e-4f);
    CHECK_NEAR(m.cells[1], before.cells[1], 2e-4f);
    CHECK_NEAR(m.cell_sum_voltage + added, before.cell_sum_voltage, 5e-3f);

    /* Zwei Balancer gleichzeitig: die Stroeme ueberlagern sich. */
    CHECK_INT(t.write(t.ctx, 0, PB7170_REG_BLSWEN,
                      (1u << 5) | (1u << 10)), BMS_OK);
    CHECK_INT(t.write(t.ctx, 0, PB7170_REG_BLSW_CMD, 10), BMS_OK);
    bms_sim_step(sim, 0.001f);
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_OK);
    bms_afe_convert(&raw, &packs[0], &m);
    CHECK_INT(st.balancer_status, (1u << 5) | (1u << 10));

    added = bms_correct_balancing_cells(
        m.cells, packs[0].cell_count, st.balancer_status,
        packs[0].balancer_resistance_ohm,
        packs[0].balancer_line_resistance_ohm);
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        CHECK_NEAR(m.cells[i], before.cells[i], 2e-4f);
    CHECK_NEAR(m.cell_sum_voltage + added, before.cell_sum_voltage, 5e-3f);
    bms_sim_destroy(sim);
}

TEST(test_schedule_counter)
{
    bms_pack_config packs[2];
    bms_global_config global;
    bms_sim *sim = make_sim(packs, &global);
    if (!sim)
        return;
    bms_afe_transport t;
    bms_sim_transport(sim, &t);

    bms_afe_status st;
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    uint32_t first = (st.status_misc >> 10) & 0x1Fu;

    bms_sim_step(sim, 0.25f);
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    uint32_t second = (st.status_misc >> 10) & 0x1Fu;

    CHECK_MSG(first != second, "SCH_CNT bleibt stehen");
    CHECK_MSG(second < 32u, "SCH_CNT ausserhalb der fuenf Bits");

    /* 62,5-ms-Basisframes: 125 ms muessen genau zwei Schritte sein. */
    bms_sim_step(sim, 0.125f);
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    uint32_t third = (st.status_misc >> 10) & 0x1Fu;
    CHECK_INT((third + 32u - second) & 0x1Fu, 2);

    /* 0,25 s sind vier Basisframes, also ein vollstaendiger Messsatz. */
    bms_sim_step(sim, 0.25f);
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    uint32_t fourth = (st.status_misc >> 10) & 0x1Fu;
    CHECK_INT((fourth + 32u - third) & 0x1Fu, 4);
    bms_sim_destroy(sim);
}

static void run_tests(void)
{
    RUN(test_measurements);
    RUN(test_discharge_and_direction);
    RUN(test_precharge);
    RUN(test_faults);
    RUN(test_wirebreak_diag);
    RUN(test_wirebreak_top);
    RUN(test_mux_fault);
    RUN(test_pack_current_split);
    RUN(test_profile_dynamics);
    RUN(test_balancing_active);
    RUN(test_balancing_measurement_drop);
    RUN(test_schedule_counter);
}

TEST_MAIN("simulation")
