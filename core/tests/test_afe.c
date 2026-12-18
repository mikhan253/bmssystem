#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/afe.h"
#include "bms/config.h"
#include "bms/util.h"
#include "bms_test.h"

typedef struct {
    uint16_t regs[256];
    uint32_t selected;
    int writes;
} fake_afe;

static int fake_select(void *ctx, uint32_t pack)
{
    fake_afe *fake = ctx;
    fake->selected = pack;
    return BMS_OK;
}

static int fake_read(void *ctx, uint32_t pack, uint8_t addr, uint16_t *out,
                     uint8_t count)
{
    fake_afe *fake = ctx;
    (void)pack;
    for (uint8_t i = 0; i < count; i++)
        out[i] = fake->regs[(uint8_t)(addr + i)];
    return BMS_OK;
}

static int fake_write(void *ctx, uint32_t pack, uint8_t addr, uint16_t value)
{
    fake_afe *fake = ctx;
    (void)pack;
    fake->regs[addr] = value;
    fake->writes++;
    return BMS_OK;
}

/* Transport, der die ersten Leseversuche mit einem Datenfehler quittiert. */
typedef struct {
    uint16_t regs[256];
    int fail_count; /* so viele CRC-Fehler vor einem gueltigen Frame */
    int hard_err;   /* dauerhafter Fehler (z. B. BMS_ERR_IO) */
    int calls;
} flaky_afe;

static int flaky_read(void *ctx, uint32_t pack, uint8_t addr, uint16_t *out,
                      uint8_t count)
{
    flaky_afe *fake = ctx;
    (void)pack;
    fake->calls++;
    if (fake->hard_err)
        return fake->hard_err;
    if (fake->fail_count > 0) {
        fake->fail_count--;
        return BMS_ERR_CRC;
    }
    for (uint8_t i = 0; i < count; i++)
        out[i] = fake->regs[(uint8_t)(addr + i)];
    return BMS_OK;
}

TEST(test_read_retry)
{
    flaky_afe fake;
    memset(&fake, 0, sizeof(fake));
    fake.regs[PB7170_REG_TOP_STATUS] = 0x6000; /* Selbsttest fertig */
    bms_afe_transport t;
    memset(&t, 0, sizeof(t));
    t.ctx = &fake;
    t.read = flaky_read;
    bms_afe_raw raw;
    uint32_t top = 0;

    /* Zwei beschaedigte Frames: der dritte Versuch liefert Daten. */
    fake.fail_count = 2;
    CHECK_INT(bms_afe_probe(&t, 0, &top), BMS_OK);
    CHECK_INT(fake.calls, 3);

    /* Dauerhafter Datenfehler: nach drei Versuchen ist Schluss. */
    fake.fail_count = 100;
    fake.calls = 0;
    CHECK_INT(bms_afe_probe(&t, 0, &top), BMS_ERR_CRC);
    CHECK_INT(fake.calls, 3);
    fake.calls = 0;
    CHECK_INT(bms_afe_read_measurements(&t, 0, &raw), BMS_ERR_CRC);
    CHECK_INT(fake.calls, 3);

    /* Kernel-Fehler werden nicht wiederholt. */
    fake.hard_err = BMS_ERR_IO;
    fake.calls = 0;
    CHECK_INT(bms_afe_probe(&t, 0, &top), BMS_ERR_IO);
    CHECK_INT(fake.calls, 1);
}

TEST(test_spi_framing)
{
    uint8_t tx[PB7170_SPI_MAX_FRAME];
    size_t len = 0;
    bms_pb7170_prepare_read(0x84, 28, tx, &len);
    CHECK_INT(len, 59);
    CHECK_INT(tx[0], 0x08);
    CHECK_INT(tx[1], 0x9B);

    uint8_t rx[PB7170_SPI_MAX_FRAME];
    memset(rx, 0, sizeof(rx));
    rx[2] = 0x12;
    rx[3] = 0x34;
    rx[4] = 0xAB;
    rx[5] = 0xCD;
    uint8_t frame[PB7170_SPI_MAX_FRAME];
    memcpy(frame, rx, len);
    frame[0] = tx[0];
    frame[1] = tx[1];
    rx[len - 1] = bms_crc8(frame, len - 1);

    uint16_t out[28];
    CHECK_INT(bms_pb7170_decode_read(tx, rx, len, out, 28), BMS_OK);
    CHECK_INT(out[0], 0x1234);
    CHECK_INT(out[1], 0xABCD);

    rx[len - 1] ^= 0x01;
    CHECK_INT(bms_pb7170_decode_read(tx, rx, len, out, 28), BMS_ERR_CRC);

    bms_pb7170_prepare_write(0x14, 0x1234, tx, &len);
    CHECK_INT(len, 4);
    CHECK_INT(tx[0], 0x29);
    CHECK_INT(tx[1], 0x12);
    CHECK_INT(tx[2], 0x34);
    CHECK_INT(tx[3], bms_crc8(tx, 3));
}

TEST(test_config_verify)
{
    fake_afe fake;
    memset(&fake, 0, sizeof(fake));
    bms_afe_transport t = {&fake, fake_select, fake_read, fake_write};

    bms_pack_config cfg;
    bms_config_pack_defaults(&cfg);
    cfg.register_count = 3;
    cfg.registers[0] = (bms_register_setting){0x14, 0x0022};
    cfg.registers[1] = (bms_register_setting){0x15, 0x0194};
    cfg.registers[2] = (bms_register_setting){0x39, 0x001B};

    CHECK_INT(bms_afe_write_config(&t, 2, &cfg), BMS_OK);
    CHECK_INT(fake.regs[0x14], 0x0022);
    CHECK_INT(fake.regs[0x39], 0x001B);
    CHECK_INT(bms_afe_verify_config(&t, 2, &cfg), BMS_OK);

    fake.regs[0x15] = 0;
    CHECK_INT(bms_afe_verify_config(&t, 2, &cfg), BMS_ERR_FORMAT);

    CHECK_INT(bms_afe_set_mos(&t, 2, BMS_MOS_CHG | BMS_MOS_PRE), BMS_OK);
    CHECK_INT(fake.regs[PB7170_REG_MOS_TRIG], BMS_MOS_CHG | BMS_MOS_PRE);
}

TEST(test_conversion)
{
    bms_pack_config cfg;
    bms_config_pack_defaults(&cfg);
    memset(cfg.ntc_polynomial, 0, sizeof(cfg.ntc_polynomial));
    cfg.ntc_polynomial[BMS_NTC_POLY_ORDER - 1] = 1.0; /* T = Rohwert */
    bms_config_pack_calibration_identity(&cfg.calibration);
    cfg.cadc_current_factor_a = 0.015625f;
    cfg.vadc_current_factor_a = 0.025f;

    bms_afe_raw raw;
    memset(&raw, 0, sizeof(raw));
    raw.cc0 = (uint16_t)(int16_t)1000; /* +15.625 A */
    raw.sum = 32000;                   /* 51.2 V */
    raw.vblk = 20480;                  /* 51.2 V */
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        raw.cells[i] = 33000; /* 3.3 V */
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        raw.auxin[i] = (uint16_t)(20 + i);
    raw.temp = 19845;
    raw.current = 0x8000u | 1000;

    bms_afe_measurement m;
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.current, 15.625f, 1e-3f);
    CHECK_NEAR(m.cell_sum_voltage, 51.2f, 1e-2f);
    CHECK_NEAR(m.pack_voltage, 51.2f, 1e-2f);
    CHECK_NEAR(m.cells[0], 3.3f, 1e-4f);
    CHECK_NEAR(m.ntc[0], 20.0f, 1e-4f);
    CHECK_NEAR(m.ntc[3], 23.0f, 1e-4f);
    CHECK_NEAR(m.die_temperature, 30.0f, 0.05f);
    CHECK_NEAR(m.fast_current, 25.0f, 1e-3f);

    /* Entladerichtung: Bit 15 = 0. */
    raw.current = 1000;
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.fast_current, -25.0f, 1e-3f);

    /* Kalibrierung. */
    cfg.calibration.current_gain = 2.0f;
    cfg.calibration.current_offset = -1.0f;
    raw.current = 0;
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.current, 30.25f, 1e-3f);

    /* CURRENT[14:12] == 0b111 bedeutet "kein Strom". */
    cfg.calibration.current_gain = 1.0f;
    cfg.calibration.current_offset = 0.0f;
    raw.current = 0x7000;
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.fast_current, 0.0f, 1e-6f);

    /* Negative Zellrohwerte (>= 0xE000) werden als 0 V behandelt. */
    raw.cells[2] = 0xE000u;
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.cells[2], 0.0f, 1e-6f);
    CHECK_NEAR(m.cells[1], 3.3f, 1e-4f);
}

TEST(test_ntc_polynomial_precision)
{
    bms_pack_config cfg;
    bms_afe_raw raw;
    bms_afe_measurement m;

    bms_config_pack_defaults(&cfg);
    memset(&raw, 0, sizeof(raw));

    /* Regression: Der führende Koeffizient ist ~6,4e-45. In float32 wird er
     * denormal und liefert bei 6,8 °C nur ~5,2 °C. Die Referenzwerte stammen
     * aus der double-Auswertung des Standardpolynoms. */
    raw.auxin[0] = 34987; /* 6,8 °C */
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.ntc[0], 6.80f, 0.10f);

    raw.auxin[0] = 40000; /* -4,46 °C */
    bms_afe_convert(&raw, &cfg, &m);
    CHECK_NEAR(m.ntc[0], -4.46f, 0.15f);
}

TEST(test_probe_power_state)
{
    fake_afe fake;
    memset(&fake, 0, sizeof(fake));
    bms_afe_transport t = {&fake, fake_select, fake_read, fake_write};
    uint32_t top = 0;

    fake.regs[PB7170_REG_TOP_STATUS] = 0x4000; /* PWR_STATE = 0x2 */
    CHECK_INT(bms_afe_probe(&t, 0, &top), BMS_ERR_UNAVAILABLE);

    fake.regs[PB7170_REG_TOP_STATUS] = 0x6000; /* PWR_STATE = 0x3 */
    CHECK_INT(bms_afe_probe(&t, 0, &top), BMS_OK);
    CHECK_INT(top, 0x6000);

    /* Reservebits duerfen variieren. */
    fake.regs[PB7170_REG_TOP_STATUS] = 0x6080;
    CHECK_INT(bms_afe_probe(&t, 0, &top), BMS_OK);
}

TEST(test_diag_compare)
{
    bms_afe_diag_raw up;
    bms_afe_diag_raw down;
    memset(&up, 0, sizeof(up));
    memset(&down, 0, sizeof(down));
    for (int i = 0; i < 16; i++)
        up.cells[i] = down.cells[i] = 33000;
    /* VBLK (2,5 mV/LSB) und SUM (1,6 mV/LSB) beschreiben dieselbe Spannung. */
    up.vblk = down.vblk = 20000; /* 50 V */
    up.sum = down.sum = 31250;   /* 50 V */

    /* Plausible Messung: kein Befund. */
    CHECK_INT(bms_afe_diag_compare(&up, &down, 16, 1000), 0);

    /* Einzelner gebrochener Abgriff C4: die Pull-up-Messung von Zelle 4 und
     * die Pull-down-Messung von Zelle 5 liegen 800 mV zu hoch. */
    up.cells[3] = (uint16_t)(33000 + 8000);
    down.cells[4] = (uint16_t)(33000 + 8000);
    CHECK_INT(bms_afe_diag_compare(&up, &down, 16, 1000), 1u << 3);

    /* Unterhalb der Schwelle (100 mV = 1000 LSB): kein Befund. */
    bms_afe_diag_raw up_small = up;
    bms_afe_diag_raw down_small = down;
    up_small.cells[3] = (uint16_t)(33000 + 500);
    down_small.cells[4] = (uint16_t)(33000 + 500);
    CHECK_INT(bms_afe_diag_compare(&up_small, &down_small, 16, 1000), 0);

    /* Zwei benachbarte Abgriffe C4 und C5: DATA[3] und DATA[4] negativ,
     * DATA[5] positiv. Der Bereich umfasst Zelle 4 und 5. */
    bms_afe_diag_raw up2 = up;
    bms_afe_diag_raw down2 = down;
    for (int i = 0; i < 16; i++)
        up2.cells[i] = down2.cells[i] = 33000;
    up2.cells[3] = (uint16_t)(33000 + 8000);
    up2.cells[4] = (uint16_t)(33000 + 8000);
    down2.cells[4] = (uint16_t)(33000 + 8000);
    down2.cells[5] = (uint16_t)(33000 + 8000);
    CHECK_INT(bms_afe_diag_compare(&up2, &down2, 16, 1000),
              (1u << 3) | (1u << 4));

    /* Zusatzbedingung AN2022-02: VBLK liegt mehr als 100 mV ueber SUM. */
    bms_afe_diag_raw up_top = up;
    bms_afe_diag_raw down_top = down;
    for (int i = 0; i < 16; i++)
        up_top.cells[i] = down_top.cells[i] = 33000;
    down_top.sum = 31200; /* 80 mV Differenz */
    CHECK_INT(bms_afe_diag_compare(&up_top, &down_top, 16, 1000), 0);
    down_top.sum = 31000; /* 400 mV Differenz */
    CHECK_INT(bms_afe_diag_compare(&up_top, &down_top, 16, 1000), 1u << 15);

    CHECK_INT(bms_afe_diag_compare(NULL, &down, 16, 1000), 0xFFFF);
}

TEST(test_status_read)
{
    fake_afe fake;
    memset(&fake, 0, sizeof(fake));
    fake.regs[0x01] = 0x1234;
    fake.regs[0x02] = 0x0003;
    fake.regs[0x03] = 0x8000;
    fake.regs[0x05] = 0x0005;
    fake.regs[0x06] = 0x0001;
    fake.regs[0x07] = 0x0002;
    fake.regs[0x08] = 0x0004;
    fake.regs[0x0A] = 0x0008;
    fake.regs[0x0F] = 40;
    fake.regs[0x10] = 0x0003;

    bms_afe_transport t = {&fake, fake_select, fake_read, fake_write};
    bms_afe_status st;
    CHECK_INT(bms_afe_read_status(&t, 0, &st), BMS_OK);
    CHECK_INT(st.status_misc, 0x1234);
    CHECK_INT(st.alert_flags0, 0x0003);
    CHECK_INT(st.alert_flags1, 0x8000);
    CHECK_INT(st.alert_state0, 0x0005);
    CHECK_INT(st.alert_state1, 0x0001);
    CHECK_INT(st.alert_ovcell, 0x0002);
    CHECK_INT(st.alert_uvcell, 0x0004);
    CHECK_INT(st.alert_aux, 0x0008);
    CHECK_INT(st.balancer_timer, 40);
    CHECK_INT(st.balancer_status, 0x0003);
}

/* Der erste Schreibzugriff scheitert; die beiden Balancer-Register muessen
 * trotzdem geschrieben werden. */
typedef struct {
    int mos;
    int bal_en;
    int bal_cmd;
} safe_spy;

static int spy_write(void *ctx, uint32_t pack, uint8_t addr, uint16_t value)
{
    safe_spy *spy = ctx;
    (void)pack;
    (void)value;
    if (addr == PB7170_REG_MOS_TRIG) {
        spy->mos++;
        return BMS_ERR_IO;
    }
    if (addr == PB7170_REG_BLSWEN)
        spy->bal_en++;
    if (addr == PB7170_REG_BLSW_CMD)
        spy->bal_cmd++;
    return BMS_OK;
}

TEST(test_safe_writes_all)
{
    safe_spy spy;
    memset(&spy, 0, sizeof(spy));
    bms_afe_transport t = {&spy, fake_select, fake_read, spy_write};

    CHECK_INT(bms_afe_safe(&t, 0), BMS_ERR_IO);
    CHECK_INT(spy.mos, 1);
    CHECK_INT(spy.bal_en, 1);
    CHECK_INT(spy.bal_cmd, 1);
}

TEST(test_clear_alerts)
{
    fake_afe fake;
    memset(&fake, 0, sizeof(fake));
    bms_afe_transport t = {&fake, fake_select, fake_read, fake_write};

    /* SLP/RST und die Schutz-Zustandsbits in ALRT_STAT0 werden per
     * Write-1-to-Clear zurueckgenommen (Datenblatt 10.8). */
    CHECK_INT(bms_afe_clear_alerts(&t, 0), BMS_OK);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_FLG0], 0xFFFF);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_FLG1], 0xFFFF);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_STAT0],
              0xC000u | PB7170_STAT0_PROT_MASK);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_STAT1], 0x8000);
}

TEST(test_ack_flags)
{
    fake_afe fake;
    memset(&fake, 0, sizeof(fake));
    bms_afe_transport t = {&fake, fake_select, fake_read, fake_write};

    /* Nur die uebergebenen Bits quittieren (Write-1-to-Clear). */
    fake.regs[PB7170_REG_ALRT_FLG0] = 0x0003;
    fake.regs[PB7170_REG_ALRT_FLG1] = 0x8000;
    CHECK_INT(bms_afe_ack_flags(&t, 0, 0x0001, 0x0000), BMS_OK);
    CHECK_INT(fake.writes, 1);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_FLG0], 0x0001);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_FLG1], 0x8000);

    CHECK_INT(bms_afe_ack_flags(&t, 0, 0x0000, 0x8000), BMS_OK);
    CHECK_INT(fake.writes, 2);
    CHECK_INT(fake.regs[PB7170_REG_ALRT_FLG1], 0x8000);

    /* Ohne Flags kein Schreibzugriff. */
    CHECK_INT(bms_afe_ack_flags(&t, 0, 0x0000, 0x0000), BMS_OK);
    CHECK_INT(fake.writes, 2);
}

static void run_tests(void)
{
    RUN(test_spi_framing);
    RUN(test_read_retry);
    RUN(test_config_verify);
    RUN(test_conversion);
    RUN(test_ntc_polynomial_precision);
    RUN(test_probe_power_state);
    RUN(test_diag_compare);
    RUN(test_status_read);
    RUN(test_safe_writes_all);
    RUN(test_clear_alerts);
    RUN(test_ack_flags);
}

TEST_MAIN("afe")
