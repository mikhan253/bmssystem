#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/common.h"
#include "bms/config.h"
#include "bms/control.h"
#include "bms/util.h"
#include "bms_test.h"

static void prepare(bms_pack_config *cfg, bms_global_config *global,
                    bms_pack_pdo *pdo)
{
    bms_config_pack_defaults(cfg);
    bms_config_global_defaults(global);
    memset(pdo, 0, sizeof(*pdo));
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        pdo->cell_voltage[i] = 3.28f;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo->ntc_temperature[i] = 25.0f;
    pdo->pack_voltage = 52.48f;
    pdo->cell_sum_voltage = 52.48f;
    pdo->die_temperature = 30.0f;
    pdo->soc = 50.0f;
    pdo->available_charge_current = 125.0f;
    pdo->available_discharge_current = -125.0f;
    pdo->valid = 1;
    pdo->afe_state = BMS_AFE_RUN;
    pdo->power_state = BMS_POWER_ON;
    pdo->mosfet_status = BMS_MOS_CHG | BMS_MOS_DSG;
}

TEST(test_ackable_alert_flags)
{
    /* Ohne Live-Schutzbits werden nur selbstheilende Ereignisse geloescht:
     * Zell-/Pack-Spannungen, Die-Temperatur, Balancer-/Messablauf. */
    uint32_t ack = bms_ackable_alert_flags(1u << 11, 0, 0, 0); /* FLG0 OV */
    CHECK(ack == (1u << 11));
    ack = bms_ackable_alert_flags(1u << 10, 0, 0, 0); /* FLG0 UV */
    CHECK(ack == (1u << 10));
    ack = bms_ackable_alert_flags((1u << 25) | (1u << 24), 0, 0, 0);
    CHECK(ack == ((1u << 25) | (1u << 24))); /* FLG1 BOV + BUV */
    ack = bms_ackable_alert_flags((1u << 23) | (1u << 22), 0, 0, 0);
    CHECK(ack == ((1u << 23) | (1u << 22))); /* FLG1 HT + LT */
    ack = bms_ackable_alert_flags(1u << 31, 0, 0, 0);
    CHECK(ack == (1u << 31)); /* FLG1 MSR_DONE */
    ack = bms_ackable_alert_flags(0, 0, 0, 0);
    CHECK(ack == 0);

    /* Harte Flags bleiben bis zur Quittierung stehen. */
    CHECK(bms_ackable_alert_flags(1u << 0, 0, 0, 0) == 0);  /* OCC */
    CHECK(bms_ackable_alert_flags(1u << 1, 0, 0, 0) == 0);  /* OCD */
    CHECK(bms_ackable_alert_flags(1u << 2, 0, 0, 0) == 0);  /* SCD */
    CHECK(bms_ackable_alert_flags(1u << 7, 0, 0, 0) == 0);  /* WDG */
    CHECK(bms_ackable_alert_flags(1u << 8, 0, 0, 0) == 0);  /* OVRD */
    CHECK(bms_ackable_alert_flags(1u << 9, 0, 0, 0) == 0);  /* PVDD */
    CHECK(bms_ackable_alert_flags(1u << 12, 0, 0, 0) == 0); /* FLG_LV */
    CHECK(bms_ackable_alert_flags(1u << 16, 0, 0, 0) == 0); /* FLG1 SPI */
    CHECK(bms_ackable_alert_flags(1u << 17, 0, 0, 0) == 0); /* FLG1 MIS */
    CHECK(bms_ackable_alert_flags((1u << 28) | (1u << 29), 0, 0, 0) == 0);

    /* Gemisch: nur die selbstheilenden Anteile werden zurueckgegeben. */
    ack = bms_ackable_alert_flags((1u << 11) | (1u << 7) | (1u << 25), 0, 0, 0);
    CHECK(ack == ((1u << 11) | (1u << 25)));

    /* Solange der AFE eine Schutzbedingung live meldet, wird nichts geloescht:
     * ALRT_STAT0 OV (Bit 4), ALRT_STAT1 UV (Bit 3), Zell- oder AUXIN-Alarm. */
    CHECK(bms_ackable_alert_flags(1u << 11, 1u << 4, 0, 0) == 0);
    CHECK(bms_ackable_alert_flags(1u << 25, 0, 0x00010000u, 0) == 0);
    CHECK(bms_ackable_alert_flags(1u << 11, 0, 0, 1u) == 0);
    CHECK(bms_ackable_alert_flags(1u << 11, 0, 0x0001u, 0) == 0);
    /* Balancer-Status und Reset/Sleep sind keine Schutzbedingung. */
    ack = bms_ackable_alert_flags(1u << 11, 0x0400u, 0, 0);
    CHECK(ack == (1u << 11));
    ack = bms_ackable_alert_flags(1u << 11, 0xC000u, 0, 0);
    CHECK(ack == (1u << 11));
}

TEST(test_hw_fault_mapping)
{
    uint32_t warn = 0;
    uint32_t faults = bms_faults_from_hw(1u << 0, 0, 0, 0, &warn);
    CHECK(faults & BMS_FAULT_HW_OC_CHARGE);
    faults = bms_faults_from_hw(1u << 1, 0, 0, 0, &warn);
    CHECK(faults & BMS_FAULT_HW_OC_DISCHARGE);
    faults = bms_faults_from_hw(1u << 16, 0, 0, 0, &warn);
    CHECK(faults & BMS_FAULT_COMM_ERROR);
    faults = bms_faults_from_hw(0, 1u << 14, 0, 0, &warn);
    CHECK(faults & BMS_FAULT_AFE_STATE_ERROR);
    faults = bms_faults_from_hw(0, 1u << 18, 0, 0, &warn);
    CHECK(faults & BMS_FAULT_CHIP_SUPPLY);
    faults = bms_faults_from_hw(0, 0, 0x0001, 0, &warn);
    CHECK(faults & BMS_FAULT_CELL_OVER_VOLTAGE);
    CHECK(faults & BMS_FAULT_CELL_UNDER_VOLTAGE);

    /* FLG_LV sperrt nur das Laden und darf kein Unterspannungsfehler sein. */
    warn = 0;
    faults = bms_faults_from_hw(1u << 12, 0, 0, 0, &warn);
    CHECK_INT(faults, 0);
    CHECK(warn & BMS_WARN_CHARGE_PROHIBIT_LV);
}

TEST(test_flg_lv_blocks_charge_only)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_charge = 1;
    rt.desired_discharge = 1;
    pdo.hw_alert_flags = 1u << 12; /* FLG_LV */

    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
    CHECK_INT(rt.mos_bits, BMS_MOS_DSG);

    /* Ohne die Flagge sind beide Pfade frei. */
    pdo.hw_alert_flags = 0;
    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1250, 0.25f);
    CHECK_INT(rt.mos_bits, BMS_MOS_CHG | BMS_MOS_DSG);

    /* Nur Ladewunsch und FLG_LV: Ausgaenge bleiben aus, kein Fehlerzustand. */
    bms_pack_runtime rt2;
    bms_runtime_init(&rt2);
    rt2.desired_charge = 1;
    pdo.hw_alert_flags = 1u << 12;
    bms_power_step(&rt2, &pdo, &cfg, &global, 52.48f, 1, 1000, 0.25f);
    CHECK_INT(rt2.power_state, BMS_POWER_OFF);
    CHECK_INT(rt2.mos_bits, 0);
}

TEST(test_charge_zero_limit_only_charge_path)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_charge = 1;
    rt.desired_discharge = 1;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = -15.0f;

    /* Temperaturlimit 0 A: nur der Ladepfad ist offen, Entladen bleibt frei. */
    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
    CHECK_INT(rt.mos_bits, BMS_MOS_DSG);
    CHECK_INT(rt.charge_limit_blocked, 1);

    /* 1 degC liegt noch in der Hysterese (2 K Abstand zur 0-degC-Grenze). */
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 1.0f;
    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1250, 0.25f);
    CHECK_INT(rt.charge_limit_blocked, 1);
    CHECK_INT(rt.mos_bits, BMS_MOS_DSG);

    /* 3 degC: Freigabe, beide Pfade. */
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 3.0f;
    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1500, 0.25f);
    CHECK_INT(rt.charge_limit_blocked, 0);
    CHECK_INT(rt.mos_bits, BMS_MOS_CHG | BMS_MOS_DSG);

    /* Nur Ladewunsch bei -15 degC: Ausgänge bleiben aus, kein Fehlerzustand. */
    bms_pack_runtime rt2;
    bms_runtime_init(&rt2);
    rt2.desired_charge = 1;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = -15.0f;
    bms_power_step(&rt2, &pdo, &cfg, &global, 52.48f, 1, 1000, 0.25f);
    CHECK_INT(rt2.power_state, BMS_POWER_OFF);
    CHECK_INT(rt2.mos_bits, 0);
    CHECK_INT(rt2.latched_faults, 0);
}

TEST(test_sw_oc_at_zero_charge_limit)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_fault_state fs;
    prepare(&cfg, &global, &pdo);
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = -15.0f;
    pdo.available_charge_current = 0.0f;
    pdo.available_discharge_current = -50.0f;
    pdo.current = 10.0f;
    pdo.power_state = BMS_POWER_ON;
    pdo.mosfet_status = BMS_MOS_CHG | BMS_MOS_DSG;

    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_SW_OC_CHARGE);
    CHECK(!(fs.latched & BMS_FAULT_SW_OC_CHARGE));

    /* Während der Vorladung fließt der Strom über den Widerstand und darf
     * keinen Software-Überstrom auslösen. */
    prepare(&cfg, &global, &pdo);
    pdo.available_charge_current = 0.0f;
    pdo.current = 10.0f;
    pdo.power_state = BMS_POWER_PRECHARGE;
    pdo.mosfet_status = BMS_MOS_PRE;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_CHARGE));
}

TEST(test_sw_oc_at_zero_discharge_limit)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_fault_state fs;

    prepare(&cfg, &global, &pdo);
    pdo.available_charge_current = 125.0f;
    pdo.available_discharge_current = -0.0f;
    pdo.current = -10.0f;
    pdo.power_state = BMS_POWER_ON;
    pdo.mosfet_status = BMS_MOS_CHG | BMS_MOS_DSG;

    /* -0.0 A im PDO darf den 0-A-Schutz nicht deaktivieren. */
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_SW_OC_DISCHARGE);
    CHECK(!(fs.latched & BMS_FAULT_SW_OC_DISCHARGE));

    /* Strom in die Gegenrichtung löst den Entlade-Überstrom nicht aus. */
    pdo.current = 10.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_DISCHARGE));

    /* Die 2-A-Toleranz bleibt erhalten. */
    pdo.current = -1.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_DISCHARGE));
}

TEST(test_sw_oc_requires_closed_path)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_fault_state fs;

    /* Nach dem Gesamtlimit-Trip steht der String in FAULT, die MOSFETs sind
     * aus, aber der 250-ms-Mittelwert des Stroms klingt noch ab. Das darf
     * keinen zusätzlichen SW_OC_DISCHARGE auslösen. */
    prepare(&cfg, &global, &pdo);
    pdo.available_charge_current = 125.0f;
    pdo.available_discharge_current = 0.0f;
    pdo.current = -40.0f;
    pdo.power_state = BMS_POWER_FAULT;
    pdo.mosfet_status = 0;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_DISCHARGE));
    CHECK(!(fs.latched & BMS_FAULT_SW_OC_DISCHARGE));

    /* Nur der Ladepfad ist geschlossen: kein Entlade-Überstrom. */
    pdo.power_state = BMS_POWER_ON;
    pdo.mosfet_status = BMS_MOS_CHG;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_DISCHARGE));

    /* Auch OFF mit gesetztem Bit darf nichts auslösen. */
    pdo.power_state = BMS_POWER_OFF;
    pdo.mosfet_status = BMS_MOS_DSG;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_DISCHARGE));

    /* Geschlossener Entladepfad löst weiterhin aus. */
    pdo.power_state = BMS_POWER_ON;
    pdo.mosfet_status = BMS_MOS_DSG;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_SW_OC_DISCHARGE);

    /* Gleiches Verhalten für den Ladepfad. */
    pdo.available_charge_current = 0.0f;
    pdo.available_discharge_current = -50.0f;
    pdo.current = 40.0f;
    pdo.mosfet_status = BMS_MOS_DSG;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_SW_OC_CHARGE));

    pdo.mosfet_status = BMS_MOS_CHG;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_SW_OC_CHARGE);
}

TEST(test_clear_faults_resets_scheduler)
{
    bms_pack_runtime rt;

    bms_runtime_init(&rt);
    rt.sch_cnt_valid = 1;
    rt.last_sch_cnt = 7;
    rt.last_sch_change_ms = 12345;
    rt.block_valid = 1;
    rt.last_block = 3;
    rt.measurement_valid = 1;

    bms_clear_faults(&rt);
    CHECK_INT(rt.sch_cnt_valid, 0);
    CHECK_INT(rt.last_sch_cnt, 0);
    CHECK_INT(rt.last_sch_change_ms, 0);
    CHECK_INT(rt.block_valid, 0);
    CHECK_INT(rt.last_block, 0);
    CHECK_INT(rt.measurement_valid, 0);
}

TEST(test_evaluate_faults)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_fault_state fs;
    prepare(&cfg, &global, &pdo);

    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK_INT(fs.active, 0);
    CHECK_INT(fs.latched, 0);

    /* Zell-OV kommt aus ALRT_OVCELL; die Software rechnet die Schwelle nicht
     * nach. */
    pdo.hw_alert_cells = 0x0001u;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_CELL_OVER_VOLTAGE);
    CHECK(!(fs.latched & BMS_FAULT_CELL_OVER_VOLTAGE));
    CHECK(!(fs.active & BMS_FAULT_CELL_UNDER_VOLTAGE));

    /* Zell-UV sitzt in den oberen 16 Bit desselben Registers. */
    pdo.hw_alert_cells = 0x00010000u;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_CELL_UNDER_VOLTAGE);
    CHECK(!(fs.active & BMS_FAULT_CELL_OVER_VOLTAGE));

    /* Eine ueberhoehte Zelle ohne AFE-Meldung ist kein Fehler mehr: Die
     * Auswertung der Zellspannung liegt allein beim AFE. */
    prepare(&cfg, &global, &pdo);
    pdo.cell_voltage[3] = 3.70f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_CELL_OVER_VOLTAGE));
    CHECK(fs.warnings & BMS_WARN_CELL_DELTA_HIGH);

    prepare(&cfg, &global, &pdo);
    pdo.ntc_temperature[0] = 70.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_PACK_OVER_TEMP);
    CHECK(!(fs.latched & BMS_FAULT_PACK_OVER_TEMP));

    /* Zellabgleich: Der AFE meldet ihn ueber FLG/STAT (THR_MSMTCH); die
     * Software warnt nur noch bei grosser Streuung. */
    prepare(&cfg, &global, &pdo);
    pdo.cell_voltage[0] = 3.80f;
    pdo.cell_voltage[1] = 3.30f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_CELL_MISMATCH));
    CHECK(fs.warnings & BMS_WARN_CELL_DELTA_HIGH);
    pdo.hw_alert_flags = 1u << 17; /* FLG1 MIS */
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_CELL_MISMATCH);

    /* Die-Temperatur bewertet der AFE (THR_DIOT/DIOTU). */
    prepare(&cfg, &global, &pdo);
    pdo.die_temperature = 100.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.active & BMS_FAULT_DIE_OVER_TEMP));
    pdo.hw_alert_flags = 1u << 22; /* FLG1 HT */
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_DIE_OVER_TEMP);

    /* ALERT-Leitung low, aber kein Register meldet etwas: Hinweis auf eine
     * falsche Alarm-Zuordnung oder eine defekte Leitung, kein Fehler. */
    prepare(&cfg, &global, &pdo);
    pdo.hw_alert_line = 1;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK_INT(fs.active, 0);
    CHECK(fs.warnings & BMS_WARN_ALERT_LINE);

    /* Meldet der AFE etwas, ist die Leitung erwartungsgemaess low. */
    pdo.hw_alert_flags = 1u << 10; /* FLG0 UV */
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_CELL_UNDER_VOLTAGE);
    CHECK(!(fs.warnings & BMS_WARN_ALERT_LINE));

    /* Ein SOC außerhalb 0…100 % ist ein Schätzerproblem und darf keine
     * Sicherheitsabschaltung auslösen. */
    prepare(&cfg, &global, &pdo);
    pdo.soc = 120.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK_INT(fs.active, 0);

    prepare(&cfg, &global, &pdo);
    pdo.spi_consecutive_errors = global.max_consecutive_spi_errors;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_COMM_ERROR);

    prepare(&cfg, &global, &pdo);
    pdo.current = 200.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_SW_OC_CHARGE);

    prepare(&cfg, &global, &pdo);
    pdo.current = -200.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_SW_OC_DISCHARGE);

    prepare(&cfg, &global, &pdo);
    pdo.pack_voltage = 60.0f;
    pdo.cell_sum_voltage = 52.48f;
    pdo.hw_alert_flags = 1u << 25; /* FLG1 BOV */
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.active & BMS_FAULT_PACK_OVER_VOLTAGE);
    /* VBLK != SUM ist ein Messproblem und kein SPI-Wiederholungsfehler. */
    CHECK(fs.warnings & BMS_WARN_MEASUREMENT_SUM_MISMATCH);
    CHECK(!(fs.warnings & BMS_WARN_SPI_RETRY));

    /* Echte SPI-Wiederholung bleibt SPI_RETRY. */
    prepare(&cfg, &global, &pdo);
    pdo.spi_consecutive_errors = 1;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.warnings & BMS_WARN_SPI_RETRY);
}

TEST(test_limits)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    prepare(&cfg, &global, &pdo);
    float charge = 0.0f, discharge = 0.0f;
    uint32_t warnings = 0;

    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 125.0f, 0.01f);
    CHECK_NEAR(discharge, -125.0f, 0.01f);

    bms_compute_limits(&cfg, &pdo, 1, 0, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 30.0f, 0.01f);
    CHECK_NEAR(discharge, 0.0f, 0.01f);

    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = -15.0f;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 0.0f, 0.01f);
    CHECK_NEAR(discharge, -50.0f, 0.01f);
    CHECK(warnings & BMS_WARN_DERATING_TEMPERATURE);

    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 70.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 0.0f, 0.01f);
    CHECK_NEAR(discharge, 0.0f, 0.01f);
}

TEST(test_limits_hot_and_cold_sensor)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    float charge = 0.0f, discharge = 0.0f;
    uint32_t warnings = 0;

    /* Ein einzelner heisser NTC (57 degC) begrenzt auch das Laden: Tabellen-
     * schritt 55 degC erlaubt 60 A, die uebrigen Sensoren liegen bei 25 degC
     * (157 A). Entladen ist im selben Schritt auf 80 A begrenzt. */
    prepare(&cfg, &global, &pdo);
    pdo.ntc_temperature[0] = 57.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 60.0f, 0.01f);
    CHECK_NEAR(discharge, -80.0f, 0.01f);
    CHECK(warnings & BMS_WARN_DERATING_TEMPERATURE);

    /* Ein einzelner kalter NTC (-15 degC) sperrt das Laden (Tabellenschritt
     * -20 degC erlaubt 0 A) und begrenzt das Entladen auf 50 A. */
    prepare(&cfg, &global, &pdo);
    pdo.ntc_temperature[3] = -15.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 0.0f, 0.01f);
    CHECK_NEAR(discharge, -50.0f, 0.01f);
    CHECK(warnings & BMS_WARN_DERATING_TEMPERATURE);

    /* Ohne Extremwert bleibt es beim Nennstrom, ohne Derating-Warnung. */
    prepare(&cfg, &global, &pdo);
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK_NEAR(charge, 125.0f, 0.01f);
    CHECK_NEAR(discharge, -125.0f, 0.01f);
    CHECK(!(warnings & BMS_WARN_DERATING_TEMPERATURE));
}

TEST(test_warning_limits)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_fault_state fs;
    prepare(&cfg, &global, &pdo);

    cfg.temp_warn_high_c = 50.0f;
    cfg.temp_warn_low_c = 0.0f;
    cfg.current_warn_percent = 90.0f;

    /* Temperatur hoch: unter der Schwelle still, ab Schwelle aktiv. */
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 49.9f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.warnings & BMS_WARN_PACK_TEMP_HIGH));
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 50.0f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.warnings & BMS_WARN_PACK_TEMP_HIGH);

    /* 2 K Hysterese: 48,5 degC haelt die Warnung, 47,5 degC loescht sie. */
    pdo.warnings = fs.warnings;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 48.5f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.warnings & BMS_WARN_PACK_TEMP_HIGH);
    pdo.warnings = fs.warnings;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 47.5f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.warnings & BMS_WARN_PACK_TEMP_HIGH));

    /* Temperatur niedrig. */
    prepare(&cfg, &global, &pdo);
    cfg.temp_warn_low_c = 0.0f;
    pdo.ntc_temperature[1] = 0.5f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.warnings & BMS_WARN_PACK_TEMP_LOW));
    pdo.ntc_temperature[1] = -0.5f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.warnings & BMS_WARN_PACK_TEMP_LOW);
    pdo.warnings = fs.warnings;
    pdo.ntc_temperature[1] = 1.5f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(fs.warnings & BMS_WARN_PACK_TEMP_LOW);
    pdo.warnings = fs.warnings;
    pdo.ntc_temperature[1] = 2.5f;
    bms_evaluate_faults(&pdo, &cfg, &global, 0, &fs);
    CHECK(!(fs.warnings & BMS_WARN_PACK_TEMP_LOW));

    /* Strom nahe Limit: 90 % von 125 A = 112,5 A. */
    prepare(&cfg, &global, &pdo);
    float charge = 0.0f, discharge = 0.0f;
    uint32_t warnings = 0;
    pdo.current = 110.0f;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK(!(warnings & BMS_WARN_CURRENT_NEAR_LIMIT));
    pdo.current = 113.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK(warnings & BMS_WARN_CURRENT_NEAR_LIMIT);

    /* Hysterese 85 %: 107 A halten die Warnung, 105 A loeschen sie. */
    pdo.warnings = BMS_WARN_CURRENT_NEAR_LIMIT;
    pdo.current = 107.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK(warnings & BMS_WARN_CURRENT_NEAR_LIMIT);
    pdo.current = 105.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK(!(warnings & BMS_WARN_CURRENT_NEAR_LIMIT));

    /* Entladerichtung. */
    pdo.warnings = 0;
    pdo.current = -120.0f;
    warnings = 0;
    bms_compute_limits(&cfg, &pdo, 1, 1, &charge, &discharge, &warnings);
    CHECK(warnings & BMS_WARN_CURRENT_NEAR_LIMIT);
}

TEST(test_balancing_correction)
{
    float line[BMS_CELL_NODES];
    for (unsigned i = 0; i < BMS_CELL_NODES; i++)
        line[i] = 0.1f;

    float cells[BMS_CELLS_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = 3.30f;

    /* Nur Zelle 3 balanced (0-basiert). R_bal = 10 Ohm, alle Abgriffe
     * 0,1 Ohm: I = U_mess / 10. Die Nachbarn 2 und 4 werden durch den
     * gemeinsamen Abgriff um I*0,1 Ohm zu hoch gemessen. */
    cells[3] = 3.30f / 1.02f;
    float i3 = cells[3] / 10.0f;
    cells[2] = 3.30f + i3 * 0.1f;
    cells[4] = 3.30f + i3 * 0.1f;

    float added = bms_correct_balancing_cells(cells, BMS_CELLS_PER_PACK,
                                              1u << 3, 10.0f, line);
    CHECK_NEAR(cells[3], 3.30f, 1e-5f);
    CHECK_NEAR(cells[2], 3.30f, 1e-5f);
    CHECK_NEAR(cells[4], 3.30f, 1e-5f);
    CHECK_NEAR(cells[1], 3.30f, 1e-6f);
    CHECK_NEAR(cells[5], 3.30f, 1e-6f);
    /* In der Mitte heben sich die Fehler der Nachbarn auf. */
    CHECK_NEAR(added, 0.0f, 1e-5f);

    /* Endzelle 0: die Summe der Messwerte ist um I*R0 zu niedrig. */
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = 3.30f;
    cells[0] = 3.30f / 1.02f;
    float i0 = cells[0] / 10.0f;
    cells[1] = 3.30f + i0 * 0.1f;
    added = bms_correct_balancing_cells(cells, BMS_CELLS_PER_PACK, 1u << 0,
                                        10.0f, line);
    CHECK_NEAR(cells[0], 3.30f, 1e-5f);
    CHECK_NEAR(cells[1], 3.30f, 1e-5f);
    CHECK_NEAR(added, i0 * 0.1f, 1e-6f);

    /* Ohne Balancerwiderstand oder ohne Maske bleibt alles unveraendert. */
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        cells[i] = 3.30f;
    added = bms_correct_balancing_cells(cells, BMS_CELLS_PER_PACK, 0xFFFFu,
                                        0.0f, line);
    CHECK_NEAR(added, 0.0f, 1e-9f);
    added = bms_correct_balancing_cells(cells, BMS_CELLS_PER_PACK, 0, 10.0f,
                                        line);
    CHECK_NEAR(added, 0.0f, 1e-9f);
    CHECK_NEAR(cells[0], 3.30f, 1e-9f);

    /* Ohne Leitungswiderstaende gibt es nichts zu korrigieren. */
    float no_line[BMS_CELL_NODES] = {0};
    added = bms_correct_balancing_cells(cells, BMS_CELLS_PER_PACK,
                                        0xFFFFu, 10.0f, no_line);
    CHECK_NEAR(added, 0.0f, 1e-9f);
    CHECK_NEAR(cells[0], 3.30f, 1e-9f);

    /* Bits ausserhalb der konfigurierten Zellenzahl werden ignoriert. */
    float one[1] = {3.30f / 1.02f};
    added = bms_correct_balancing_cells(one, 1, 0xFFFFu, 10.0f, line);
    CHECK_NEAR(one[0], 3.30f, 1e-5f);
    CHECK_NEAR(added, 0.0647059f, 1e-5f);
}

TEST(test_i2t)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);

    rt.power_state = BMS_POWER_PRECHARGE;
    bms_update_i2t(&rt, &cfg, 2.0f, 1.0f);
    CHECK_NEAR(rt.precharge_i2t, 4.0f, 1e-4f);
    bms_update_i2t(&rt, &cfg, -3.0f, 0.5f);
    CHECK_NEAR(rt.precharge_i2t, 8.5f, 1e-4f);

    rt.power_state = BMS_POWER_ON;
    bms_update_i2t(&rt, &cfg, 0.0f, 1.0f);
    CHECK_NEAR(rt.precharge_i2t, 8.4f, 1e-4f);
    bms_update_i2t(&rt, &cfg, 0.0f, 1000.0f);
    CHECK_NEAR(rt.precharge_i2t, 0.0f, 1e-4f);
}

TEST(test_power_direct_on)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_charge = 1;
    rt.desired_discharge = 1;

    bms_power_step(&rt, &pdo, &cfg, &global, 52.0f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
    CHECK_INT(rt.mos_bits, BMS_MOS_CHG | BMS_MOS_DSG);

    rt.desired_charge = 0;
    rt.desired_discharge = 0;
    bms_power_step(&rt, &pdo, &cfg, &global, 52.0f, 1, 1250, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_OFF);
    CHECK_INT(rt.mos_bits, 0);
}

TEST(test_power_precharge)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_discharge = 1;
    pdo.pack_voltage = 52.5f;

    bms_power_step(&rt, &pdo, &cfg, &global, 10.0f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_PRECHARGE);
    CHECK_INT(rt.mos_bits, BMS_MOS_PRE);

    bms_power_step(&rt, &pdo, &cfg, &global, 52.0f, 1, 1250, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
    CHECK_INT(rt.mos_bits, BMS_MOS_DSG);
}

TEST(test_power_timeout)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_discharge = 1;
    pdo.pack_voltage = 52.5f;

    bms_power_step(&rt, &pdo, &cfg, &global, 10.0f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_PRECHARGE);
    uint64_t later = 1000 + (uint64_t)(cfg.precharge_timeout_s * 1000.0f) + 10;
    bms_power_step(&rt, &pdo, &cfg, &global, 10.0f, 1, later, 1.0f);
    CHECK(rt.latched_faults & BMS_FAULT_PRECHARGE_TIMEOUT);
    CHECK_INT(rt.power_state, BMS_POWER_FAULT);
    CHECK_INT(rt.mos_bits, 0);
}

TEST(test_power_i2t)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_discharge = 1;
    pdo.pack_voltage = 52.5f;
    pdo.current = 10.0f;

    bms_power_step(&rt, &pdo, &cfg, &global, 10.0f, 1, 1000, 0.25f);
    rt.precharge_i2t = cfg.precharge_max_i2t + 1.0f;
    bms_power_step(&rt, &pdo, &cfg, &global, 10.0f, 1, 1250, 0.25f);
    CHECK(rt.latched_faults & BMS_FAULT_PRECHARGE_I2T);
    CHECK_INT(rt.power_state, BMS_POWER_FAULT);
}

TEST(test_power_hard_fault_blocks)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_discharge = 1;
    rt.latched_faults = BMS_FAULT_COMM_ERROR;
    rt.active_faults = rt.latched_faults;

    bms_power_step(&rt, &pdo, &cfg, &global, 52.0f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_FAULT);
    CHECK_INT(rt.mos_bits, 0);

    bms_clear_faults(&rt);
    CHECK_INT(rt.latched_faults, 0);
    CHECK_INT(rt.power_state, BMS_POWER_OFF);
    bms_power_step(&rt, &pdo, &cfg, &global, 52.0f, 1, 1250, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
}

TEST(test_power_ov_blocks_charge_only)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_charge = 1;
    rt.desired_discharge = 1;
    rt.active_faults = BMS_FAULT_CELL_OVER_VOLTAGE;

    /* Zell-OV sperrt nur den Ladepfad, der String bleibt in Betrieb. */
    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1000, 0.25f);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
    CHECK_INT(rt.mos_bits, BMS_MOS_DSG);
    CHECK_INT(rt.latched_faults, 0);

    /* Ohne OV sind wieder beide Pfade frei. */
    rt.active_faults = 0;
    bms_power_step(&rt, &pdo, &cfg, &global, 52.48f, 1, 1250, 0.25f);
    CHECK_INT(rt.mos_bits, BMS_MOS_CHG | BMS_MOS_DSG);
}

TEST(test_sw_oc_self_heals)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;
    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_discharge = 1;
    pdo.available_discharge_current = -125.0f;
    pdo.current = -200.0f;

    /* Der Überstrom wird nicht gelatcht, sondern sperrt die Richtung. */
    (void)bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1, 1000,
                          0.25f);
    CHECK(rt.active_faults & BMS_FAULT_SW_OC_DISCHARGE);
    CHECK(!(rt.latched_faults & BMS_FAULT_SW_OC_DISCHARGE));
    CHECK_INT(rt.power_state, BMS_POWER_OFF);

    /* Innerhalb der Wiedereinschaltpause bleibt die Sperre aktiv, auch wenn
     * der Strom laengst wieder im erlaubten Bereich liegt. */
    pdo.current = -1.0f;
    (void)bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1, 2000,
                          0.25f);
    CHECK(rt.active_faults & BMS_FAULT_SW_OC_DISCHARGE);
    CHECK(!(rt.latched_faults & BMS_FAULT_SW_OC_DISCHARGE));

    /* Nach Ablauf der Pause faellt der Fehler von selbst weg. */
    (void)bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1, 12000,
                          0.25f);
    CHECK(!(rt.active_faults & BMS_FAULT_SW_OC_DISCHARGE));
    CHECK_INT(rt.latched_faults, 0);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
}

TEST(test_balancing)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    prepare(&cfg, &global, &pdo);

    pdo.cell_voltage[5] = 3.50f;
    pdo.cell_voltage[11] = 3.27f;
    uint32_t mask = bms_balancing_mask(&cfg, &pdo);
    CHECK_INT(mask, (1u << 5));

    pdo.current = 30.0f;
    CHECK_INT(bms_balancing_mask(&cfg, &pdo), 0);

    pdo.current = 0.0f;
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 50.0f;
    CHECK_INT(bms_balancing_mask(&cfg, &pdo), 0);

    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        pdo.ntc_temperature[i] = 25.0f;
    pdo.faults = BMS_FAULT_COMM_ERROR;
    CHECK_INT(bms_balancing_mask(&cfg, &pdo), 0);
}

TEST(test_measurement_blocks)
{
    bms_pack_runtime rt;
    bms_runtime_init(&rt);
    rt.block_settle_guard = 1;
    uint32_t sets = 99;

    /* Frame genau auf der Blockgrenze wird übersprungen. */
    CHECK_INT(bms_measurement_step(&rt, 4, &sets), 0);
    CHECK_INT(sets, 0);
    CHECK_INT(rt.block_valid, 0);

    /* Erster sicherer Frame: Daten werden gelesen, aber erst der erfolgreiche
     * Lesevorgang bucht den Block (bms_measurement_commit). */
    CHECK_INT(bms_measurement_step(&rt, 6, &sets), 1);
    CHECK_INT(sets, 0);
    CHECK_INT(rt.block_valid, 0);

    /* Ohne Commit gilt derselbe Block erneut als neu: nach einem
     * Lesefehler wird er im naechsten Zyklus wiederholt. */
    CHECK_INT(bms_measurement_step(&rt, 6, &sets), 1);
    CHECK_INT(sets, 0);
    CHECK_INT(rt.block_valid, 0);
    bms_measurement_commit(&rt, 6);
    CHECK_INT(rt.block_valid, 1);
    CHECK_INT(rt.last_block, 1);

    /* Gleicher Block: kein erneutes Lesen. */
    CHECK_INT(bms_measurement_step(&rt, 6, &sets), 0);
    CHECK_INT(bms_measurement_step(&rt, 8, &sets), 0); /* Grenzframe */
    CHECK_INT(bms_measurement_step(&rt, 10, &sets), 1);
    CHECK_INT(sets, 1);
    bms_measurement_commit(&rt, 10);

    /* Sprung von Block 2 auf Block 4: ein Satz fehlt, n = 2. */
    CHECK_INT(bms_measurement_step(&rt, 18, &sets), 1);
    CHECK_INT(sets, 2);

    /* 5-Bit-Wrap: Block 7 -> Block 0 ist ein Schritt. */
    rt.last_block = 7;
    rt.block_valid = 1;
    CHECK_INT(bms_measurement_step(&rt, 2, &sets), 1);
    CHECK_INT(sets, 1);

    /* Grenzframe 0 bleibt gesperrt. */
    rt.last_block = 7;
    CHECK_INT(bms_measurement_step(&rt, 0, &sets), 0);
}

TEST(test_direction_blocks)
{
    int charge = 0, discharge = 0, fatal = 0;
    bms_direction_blocks(BMS_FAULT_CELL_OVER_VOLTAGE, &charge, &discharge,
                         &fatal);
    CHECK_INT(charge, 1);
    CHECK_INT(discharge, 0);
    CHECK_INT(fatal, 0);

    bms_direction_blocks(BMS_FAULT_CELL_UNDER_VOLTAGE, &charge, &discharge,
                         &fatal);
    CHECK_INT(charge, 0);
    CHECK_INT(discharge, 1);

    bms_direction_blocks(BMS_FAULT_TOTAL_OC_DISCHARGE, &charge, &discharge,
                         &fatal);
    CHECK_INT(charge, 0);
    CHECK_INT(discharge, 1);
    CHECK_INT(fatal, 0);

    /* Temperaturfehler sperren beide Richtungen, sind aber nicht fatal. */
    bms_direction_blocks(BMS_FAULT_PACK_OVER_TEMP, &charge, &discharge,
                         &fatal);
    CHECK_INT(charge, 1);
    CHECK_INT(discharge, 1);
    CHECK_INT(fatal, 0);

    bms_direction_blocks(BMS_FAULT_COMM_ERROR, &charge, &discharge, &fatal);
    CHECK_INT(charge, 1);
    CHECK_INT(discharge, 1);
    CHECK_INT(fatal, 1);

    bms_direction_blocks(0, &charge, &discharge, &fatal);
    CHECK_INT(charge, 0);
    CHECK_INT(discharge, 0);
    CHECK_INT(fatal, 0);
}

TEST(test_bus_ready)
{
    bms_global_config global;
    bms_config_global_defaults(&global);
    CHECK_INT(bms_bus_ready(&global, 52.0f, 1), 1);
    CHECK_INT(bms_bus_ready(&global, 52.0f, 0), 0);
    CHECK_INT(bms_bus_ready(&global, 1.0f, 1), 0);
    CHECK_INT(bms_bus_ready(&global, 90.0f, 1), 0);
}

TEST(test_pack_update_pipeline)
{
    bms_pack_config cfg;
    bms_global_config global;
    bms_pack_pdo pdo;
    bms_pack_runtime rt;

    prepare(&cfg, &global, &pdo);
    bms_runtime_init(&rt);
    rt.desired_charge = 1;
    rt.desired_discharge = 1;

    /* Bus passt: OFF -> ON, beide Pfade frei. */
    int safe = bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1,
                               1000, 0.25f);
    CHECK_INT(safe, 0);
    CHECK_INT(rt.power_state, BMS_POWER_ON);
    CHECK(rt.mos_bits & BMS_MOS_CHG);
    CHECK(rt.mos_bits & BMS_MOS_DSG);
    CHECK_INT(pdo.faults, 0);

    /* Mit leitenden Pfaden stehen die dynamischen Limits im PDO. */
    (void)bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1, 1250,
                          0.25f);
    CHECK(pdo.available_charge_current > 0.0f);
    CHECK(pdo.available_discharge_current < 0.0f);

    /* Balancing landet in PDO und Warnungen. */
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        pdo.cell_voltage[i] = 3.40f;
    pdo.cell_voltage[5] = 3.47f;
    pdo.pack_voltage = 3.40f * 15.0f + 3.47f;
    pdo.cell_sum_voltage = pdo.pack_voltage;
    pdo.soc = 99.0f;
    pdo.current = 0.0f;
    (void)bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1, 1500,
                          0.25f);
    CHECK(pdo.balancing_mask & (1u << 5));
    CHECK(pdo.warnings & BMS_WARN_BALANCING_ACTIVE);

    /* Kommunikationsfehler ist ein Lifecycle-Fehler -> sicher abschalten. */
    pdo.spi_consecutive_errors = global.max_consecutive_spi_errors;
    safe = bms_pack_update(&rt, &pdo, &cfg, &global, pdo.pack_voltage, 1, 1750,
                           0.25f);
    CHECK_INT(safe, 1);
    CHECK_INT(rt.mos_bits, 0);
    CHECK(rt.active_faults & BMS_FAULT_COMM_ERROR);
}

static void run_tests(void)
{
    RUN(test_ackable_alert_flags);
    RUN(test_hw_fault_mapping);
    RUN(test_flg_lv_blocks_charge_only);
    RUN(test_charge_zero_limit_only_charge_path);
    RUN(test_sw_oc_at_zero_charge_limit);
    RUN(test_sw_oc_at_zero_discharge_limit);
    RUN(test_sw_oc_requires_closed_path);
    RUN(test_clear_faults_resets_scheduler);
    RUN(test_evaluate_faults);
    RUN(test_limits);
    RUN(test_limits_hot_and_cold_sensor);
    RUN(test_warning_limits);
    RUN(test_i2t);
    RUN(test_power_direct_on);
    RUN(test_power_precharge);
    RUN(test_power_timeout);
    RUN(test_power_i2t);
    RUN(test_power_hard_fault_blocks);
    RUN(test_power_ov_blocks_charge_only);
    RUN(test_sw_oc_self_heals);
    RUN(test_balancing);
    RUN(test_balancing_correction);
    RUN(test_measurement_blocks);
    RUN(test_direction_blocks);
    RUN(test_bus_ready);
    RUN(test_pack_update_pipeline);
}

TEST_MAIN("control")
