#include <pthread.h>
#include <string.h>

#include "bms/afe.h"
#include "bms/common.h"
#include "bms/config.h"
#include "bms/control.h"
#include "bms/ipc.h"
#include "bms/model.h"
#include "bms/util.h"
#include "bms_test.h"

/* Der Test bindet die Uebersetzungseinheit direkt ein, um die statischen
 * Zustandsfunktionen (run_afe_fsm, handle_commands, count_spi_error, ...)
 * ohne Aenderung der Produktionsschnittstelle pruefen zu koennen. */
#include "../src/daemon.c"

/* --- Nachbildung des AFE-Registersatzes --------------------------------- */

typedef struct {
    uint16_t reg[0x100];
    int fail_reads;   /* Anzahl noch fehlschlagender Lesezugriffe */
    uint8_t fail_addr;
    int fail_writes;  /* Anzahl noch fehlschlagender Schreibzugriffe */
    uint8_t fail_write_addr;
    int read_calls;
    int write_calls;
} fake_afe;

static int fake_read(void *ctx, uint32_t pack, uint8_t addr, uint16_t *out,
                     uint8_t count)
{
    fake_afe *f = ctx;
    (void)pack;
    f->read_calls++;
    if (f->fail_reads > 0 && addr == f->fail_addr) {
        f->fail_reads--;
        return BMS_ERR_CRC;
    }
    for (uint8_t i = 0; i < count; i++)
        out[i] = f->reg[(uint8_t)(addr + i)];
    return BMS_OK;
}

static int fake_write(void *ctx, uint32_t pack, uint8_t addr, uint16_t value)
{
    fake_afe *f = ctx;
    (void)pack;
    f->write_calls++;
    if (f->fail_writes > 0 && addr == f->fail_write_addr) {
        f->fail_writes--;
        return BMS_ERR_CRC;
    }
    f->reg[addr] = value;
    return BMS_OK;
}

/* 16 Zellen zu 3,3 V, SUM und VBLK je 52,8 V, Die-Temperatur 25 Grad. */
static void fake_init(fake_afe *f)
{
    memset(f, 0, sizeof(*f));
    f->reg[PB7170_REG_TOP_STATUS] = 3u << 13;
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        f->reg[PB7170_REG_CELL1 + i] = 33000;
    f->reg[PB7170_REG_SUM] = 33000;
    f->reg[PB7170_REG_VBLK] = 21120;
    f->reg[PB7170_REG_TEMP] = 20142;
    f->reg[PB7170_REG_CURRENT] = 0x7000; /* kein Strom */
}

static void ctx_setup(daemon_ctx *ctx, fake_afe *f)
{
    fake_init(f);
    memset(ctx, 0, sizeof(*ctx));
    bms_config_global_defaults(&ctx->global);
    ctx->global.pack_count = 1;
    ctx->global.max_consecutive_spi_errors = 5;
    ctx->pack_count = 1;
    bms_config_pack_defaults(&ctx->cfg[0]);
    ctx->cfg[0].cell_count = BMS_CELLS_PER_PACK;
    ctx->cfg[0].ntc_count = 0; /* keine NTC-Pruefung im Test */
    ctx->transport.ctx = f;
    ctx->transport.read = fake_read;
    ctx->transport.write = fake_write;
    bms_runtime_init(&ctx->rt[0]);
    ctx->rt[0].mos_bits_written = 0xFFFFFFFFu;
    ctx->rt[0].balance_mask_written = 0xFFFFFFFFu;
    ctx->pdo[0].afe_state = (uint32_t)ctx->rt[0].afe_state;
}

/* Laufender String direkt nach einem gueltigen Messsatz. */
static void ctx_setup_run(daemon_ctx *ctx, fake_afe *f)
{
    ctx_setup(ctx, f);
    ctx->rt[0].afe_state = BMS_AFE_RUN;
    ctx->pdo[0].afe_state = BMS_AFE_RUN;
    ctx->rt[0].sch_cnt_valid = 1;
    ctx->rt[0].last_sch_cnt = 8;
    ctx->rt[0].last_sch_change_ms = 4000;
    ctx->rt[0].block_valid = 1;
    ctx->rt[0].last_block = 2;
    ctx->rt[0].measurement_valid = 1;
    ctx->pdo[0].valid = 1;
    f->reg[PB7170_REG_STATUS_MISC] = 8u << 10;
}

/* --- Diagnose: CRC beim Pull-down-Lesen ------------------------------- */

TEST(test_diag_retry_after_crc)
{
    static daemon_ctx ctx;
    static fake_afe f;
    ctx_setup(&ctx, &f);
    ctx.rt[0].afe_state = BMS_AFE_DIAGNOSE;
    ctx.pdo[0].afe_state = BMS_AFE_DIAGNOSE;
    ctx.rt[0].diag_step = 2;
    ctx.rt[0].diag_step_ms = 1000;

    /* Lesen der Pull-down-Werte schlaegt fehl: Die Diagnosekonfiguration
     * bleibt aktiv, der Schritt wird nicht weitergeschaltet und nichts
     * vorzeitig geloescht. */
    /* afe_read() wiederholt CRC-Fehler dreimal: alle Versuche scheitern
     * lassen, damit der Fehler an die Zustandsmaschine durchgereicht wird. */
    f.fail_reads = 3;
    f.fail_addr = PB7170_REG_CC0;
    int writes_before = f.write_calls;
    run_afe_fsm(&ctx, 0, 5000);
    CHECK_INT(ctx.rt[0].diag_step, 2);
    CHECK_INT(ctx.rt[0].afe_state, BMS_AFE_DIAGNOSE);
    CHECK_INT(f.write_calls, writes_before);
    CHECK_INT(ctx.rt[0].consecutive_spi_errors, 1);

    /* Naechster Zyklus liest erneut (kein erneutes Umschalten) und geht
     * erst nach gueltigen Werten auf Schritt 3. */
    int reads_before = f.read_calls;
    CHECK_INT(ctx.rt[0].diag_step, 2);
    run_afe_fsm(&ctx, 0, 7000);
    CHECK_INT(ctx.rt[0].diag_step, 3);
    CHECK(f.read_calls > reads_before);

    /* Schritt 3 loescht die Diagnosekonfiguration. Auch ein Fehler beim
     * Loeschen wiederholt nur das Loeschen und nie die Messung. */
    f.fail_writes = 1;
    f.fail_write_addr = 0x50;
    run_afe_fsm(&ctx, 0, 8000);
    CHECK_INT(ctx.rt[0].diag_step, 3);
    CHECK_INT(ctx.rt[0].afe_state, BMS_AFE_DIAGNOSE);

    run_afe_fsm(&ctx, 0, 9000);
    CHECK_INT(ctx.rt[0].afe_state, BMS_AFE_RUN);
    CHECK_INT(ctx.rt[0].diag_result, 0);
    CHECK_INT(f.reg[0x50], 0);
    CHECK_INT(f.reg[0x51], 0);
    CHECK_INT(f.reg[0x52], 0);
    CHECK_INT(f.reg[PB7170_REG_LOCK_DEBUG], 0);
}

/* --- Messblock nach SPI-Fehler erneut lesen ---------------------------- */

TEST(test_measurement_block_retry)
{
    static daemon_ctx ctx;
    static fake_afe f;
    ctx_setup_run(&ctx, &f);
    ctx.rt[0].last_block = 0;
    ctx.rt[0].block_valid = 1;
    ctx.pdo[0].current = 42.0f; /* alter, noch nicht neu gelesener Wert */

    f.fail_reads = 3;
    f.fail_addr = PB7170_REG_CC0;
    int reads_before = f.read_calls;
    run_afe_fsm(&ctx, 0, 5000);

    /* Kein Commit: derselbe Block bleibt offen und wird erneut gelesen. */
    CHECK(f.read_calls > reads_before);
    CHECK_INT(ctx.rt[0].last_block, 0);
    CHECK_INT(ctx.rt[0].block_valid, 1);
    CHECK_INT(ctx.rt[0].measurement_valid, 0);
    CHECK_INT(ctx.pdo[0].valid, 0);
    CHECK_INT(ctx.rt[0].consecutive_spi_errors, 1);

    reads_before = f.read_calls;
    run_afe_fsm(&ctx, 0, 5125);
    CHECK(f.read_calls > reads_before); /* Block wurde wiederholt gelesen */
    CHECK_INT(ctx.rt[0].last_block, 2);
    CHECK_INT(ctx.rt[0].measurement_valid, 1);
    CHECK_INT(ctx.pdo[0].valid, 1);
    CHECK_INT(ctx.rt[0].consecutive_spi_errors, 0);
    CHECK_NEAR(ctx.pdo[0].current, 0.0f, 1e-6f); /* frischer Wert, nicht 42 */
}

/* --- Alter Messwert nach Statusfehler nicht als frisch ----------------- */

TEST(test_stale_sample_not_republished)
{
    static daemon_ctx ctx;
    static fake_afe f;
    ctx_setup_run(&ctx, &f);
    ctx.pdo[0].valid = 1;
    ctx.pdo[0].current = 12.0f;

    /* Statuslesen schlaegt fehl: Das PDO darf den alten Satz nicht mehr als
     * gueltig ausgeben. */
    f.fail_reads = 3;
    f.fail_addr = PB7170_REG_STATUS_MISC;
    run_afe_fsm(&ctx, 0, 5000);
    CHECK_INT(ctx.pdo[0].valid, 0);
    CHECK_INT(ctx.rt[0].afe_state, BMS_AFE_RUN);

    /* Naechster Zyklus: gleicher Messblock (kein neuer Satz). Trotzdem wird
     * der alte Wert nicht wieder als gueltig veroeffentlicht. */
    run_afe_fsm(&ctx, 0, 5125);
    CHECK_INT(ctx.pdo[0].valid, 0);
    CHECK_NEAR(ctx.pdo[0].current, 12.0f, 1e-6f);
}

/* --- Befehle: Serialisierung und Quittung ------------------------------ */

TEST(test_command_serialization)
{
    static daemon_ctx ctx;
    static fake_afe f;
    char name[64];
    snprintf(name, sizeof(name), "/bms_daemon_test_%ld", (long)getpid());
    shm_unlink(name);

    bms_shm *shm = NULL;
    CHECK_INT(bms_ipc_create(name, &shm), BMS_OK);
    shm->hdr.pack_count = 1;
    ctx_setup(&ctx, &f);
    ctx.shm = shm;

    /* Zwei Clients setzen dasselbe Feld gegenlaeufig, bevor der Daemon
     * wieder an die Reihe kommt. */
    bms_cmd_token first, second;
    CHECK_INT(bms_cmd_submit(shm, 0, 1, 1, 0, 0, 0, 0, &first), BMS_OK);
    CHECK_INT(bms_cmd_submit(shm, 0, 1, 0, 0, 0, 0, 0, &second), BMS_OK);
    CHECK_INT(second.seq, first.seq + 1);

    handle_commands(&ctx, 0);
    CHECK_INT(ctx.last_cmd_seq[0], second.seq);
    CHECK_INT(ctx.rt[0].desired_charge, 0); /* letzter Vorgang gewinnt */
    CHECK_INT(bms_cmd_wait_ack(shm, 0, first.seq, 10), BMS_OK);
    CHECK_INT(bms_cmd_wait_ack(shm, 0, second.seq, 10), BMS_OK);

    /* Zwei Quittungsanforderungen: eine Verarbeitung bestaetigt beide. */
    bms_cmd_token clear1, clear2;
    CHECK_INT(bms_cmd_submit(shm, 0, 0, 0, 0, 0, 1, 0, &clear1), BMS_OK);
    CHECK_INT(bms_cmd_submit(shm, 0, 0, 0, 0, 0, 1, 0, &clear2), BMS_OK);
    CHECK_INT(clear2.clear_request, clear1.clear_request + 1);
    handle_commands(&ctx, 0);
    CHECK_INT(ctx.last_clear_req[0], clear2.clear_request);
    CHECK_INT(bms_cmd_wait_clear(shm, 0, clear1.clear_request, 10), BMS_OK);
    CHECK_INT(bms_cmd_wait_clear(shm, 0, clear2.clear_request, 10), BMS_OK);

    bms_ipc_close(shm);
    shm_unlink(name);
}

/* --- Gesamtentladestrom bei unbekanntem Strom -------------------------- */

TEST(test_total_discharge_unknown_current)
{
    static daemon_ctx ctx;
    static fake_afe f;
    ctx_setup(&ctx, &f);
    ctx.pack_count = 2;
    bms_config_pack_defaults(&ctx.cfg[1]);
    ctx.cfg[1].cell_count = BMS_CELLS_PER_PACK;
    ctx.global.max_total_discharge_current_a = 50.0f;

    /* String 1 entlaedt 100 A (ueber dem Limit), String 2 ist wegen eines
     * Kommunikationsfehlers nicht messbar. */
    ctx.rt[0].afe_state = BMS_AFE_RUN;
    ctx.rt[0].power_state = BMS_POWER_ON;
    ctx.rt[0].mos_bits = BMS_MOS_DSG;
    ctx.rt[0].mos_bits_written = BMS_MOS_DSG;
    ctx.pdo[0].valid = 1;
    ctx.pdo[0].afe_state = BMS_AFE_RUN;
    ctx.pdo[0].power_state = BMS_POWER_ON;
    ctx.pdo[0].mosfet_status = BMS_MOS_DSG;
    ctx.pdo[0].current = -100.0f;

    ctx.rt[1].afe_state = BMS_AFE_FAULT;
    ctx.rt[1].power_state = BMS_POWER_FAULT;
    ctx.pdo[1].afe_state = BMS_AFE_FAULT;
    ctx.pdo[1].power_state = BMS_POWER_FAULT;
    ctx.pdo[1].valid = 0;

    check_total_discharge(&ctx);
    CHECK_INT(ctx.rt[0].latched_faults & BMS_FAULT_TOTAL_OC_DISCHARGE, 0);
    CHECK(ctx.last_current_warn_ms != 0);

    /* Sobald der Strom wieder bekannt ist, greift das Limit. */
    ctx.pdo[1].valid = 1;
    ctx.pdo[1].power_state = BMS_POWER_ON;
    ctx.pdo[1].mosfet_status = BMS_MOS_DSG;
    ctx.pdo[1].current = 0.0f;
    check_total_discharge(&ctx);
    CHECK(ctx.rt[0].latched_faults & BMS_FAULT_TOTAL_OC_DISCHARGE);
    CHECK(ctx.rt[1].latched_faults & BMS_FAULT_TOTAL_OC_DISCHARGE);
    CHECK_INT(ctx.pdo[0].power_state, BMS_POWER_FAULT);
    CHECK_INT(ctx.pdo[1].power_state, BMS_POWER_FAULT);
}

/* --- Eintritt in AFE-FAULT: Runtime und PDO gleich --------------------- */

TEST(test_fault_entry_consistent)
{
    static daemon_ctx ctx;
    static fake_afe f;
    ctx_setup_run(&ctx, &f);
    ctx.global.max_consecutive_spi_errors = 2;
    ctx.rt[0].consecutive_spi_errors = 1;
    ctx.rt[0].power_state = BMS_POWER_ON;
    ctx.rt[0].mos_bits = BMS_MOS_DSG | BMS_MOS_CHG;
    ctx.rt[0].mos_bits_written = BMS_MOS_DSG | BMS_MOS_CHG;
    ctx.pdo[0].mosfet_status = BMS_MOS_DSG | BMS_MOS_CHG;
    ctx.pdo[0].power_state = BMS_POWER_ON;
    ctx.pdo[0].valid = 1;

    /* Der zweite Fehler in Folge erreicht die Schwelle. */
    f.fail_reads = 3;
    f.fail_addr = PB7170_REG_STATUS_MISC;
    run_afe_fsm(&ctx, 0, 5000);

    CHECK_INT(ctx.rt[0].afe_state, BMS_AFE_FAULT);
    CHECK_INT(ctx.pdo[0].afe_state, BMS_AFE_FAULT);
    CHECK_INT(ctx.rt[0].power_state, BMS_POWER_FAULT);
    CHECK_INT(ctx.pdo[0].power_state, BMS_POWER_FAULT);
    CHECK_INT(ctx.pdo[0].mosfet_status, 0);
    CHECK_INT(ctx.rt[0].mos_bits, 0);
    CHECK_INT(ctx.pdo[0].valid, 0);
    CHECK(ctx.rt[0].latched_faults & BMS_FAULT_COMM_ERROR);
    CHECK_INT(ctx.pdo[0].faults, ctx.rt[0].active_faults);
    CHECK_INT(ctx.pdo[0].latched_faults, ctx.rt[0].latched_faults);
    CHECK_INT(ctx.pdo[0].spi_consecutive_errors,
              ctx.rt[0].consecutive_spi_errors);
    CHECK_INT(ctx.pdo[0].spi_error_count, ctx.rt[0].total_spi_errors);

    /* Auch im FAULT-Zweig spiegelt das PDO den Nullzustand. */
    ctx.rt[0].mos_bits = BMS_MOS_DSG;
    ctx.pdo[0].mosfet_status = BMS_MOS_DSG;
    ctx.pdo[0].power_state = BMS_POWER_ON;
    ctx.cycle = 0;
    run_afe_fsm(&ctx, 0, 6000);
    CHECK_INT(ctx.pdo[0].power_state, BMS_POWER_FAULT);
    CHECK_INT(ctx.pdo[0].mosfet_status, 0);
    CHECK_INT(ctx.pdo[0].afe_state, BMS_AFE_FAULT);
    CHECK_INT(ctx.pdo[0].faults, ctx.rt[0].active_faults);
    CHECK_INT(ctx.pdo[0].latched_faults, ctx.rt[0].latched_faults);
}

static void run_tests(void)
{
    RUN(test_diag_retry_after_crc);
    RUN(test_measurement_block_retry);
    RUN(test_stale_sample_not_republished);
    RUN(test_command_serialization);
    RUN(test_total_discharge_unknown_current);
    RUN(test_fault_entry_consistent);
}

TEST_MAIN("bmsd")
