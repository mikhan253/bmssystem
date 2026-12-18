#include "daemon.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include "bms/afe.h"
#include "bms/common.h"
#include "bms/config.h"
#include "bms/control.h"
#include "bms/ipc.h"
#include "bms/log.h"
#include "bms/model.h"
#include "bms/sim.h"
#include "bms/soc.h"
#include "bms/util.h"
#include "hw.h"

typedef struct {
    bms_global_config global;
    bms_pack_config cfg[BMS_MAX_PACKS];
    uint32_t pack_count;

    bms_shm *shm;
    bms_pack_pdo pdo[BMS_MAX_PACKS];
    bms_pack_persist persist[BMS_MAX_PACKS];
    bms_pack_runtime rt[BMS_MAX_PACKS];
    bms_soc_model soc[BMS_MAX_PACKS];

    bms_afe_transport transport;
    bms_hw *hw;
#if BMS_WITH_SIM
    bms_sim *sim;
#endif

    /* Rohmesswerte der Kabelbruchdiagnose, jeweils ein Schritt pro Zyklus. */
    bms_afe_diag_raw diag_up[BMS_MAX_PACKS];
    bms_afe_diag_raw diag_down[BMS_MAX_PACKS];

    uint32_t last_cmd_seq[BMS_MAX_PACKS];
    uint32_t last_clear_req[BMS_MAX_PACKS];
    uint32_t last_restart_req[BMS_MAX_PACKS];

    uint32_t cycle;
    uint32_t bus_valid;
    float bus_voltage;
    uint64_t last_cycle_ms;
    uint64_t last_persist_ms;
    uint64_t last_bus_warn_ms;
    uint64_t last_current_warn_ms;
    uint32_t next_persist_pack;
    uint64_t cycle_overrun_since_ms;

    /* Persistenz laeuft in einem eigenen Thread mit niedriger Prioritaet:
     * fsync auf NAND/SD kann den 125-ms-Zyklus sonst sprengen. */
    pthread_t persist_thread;
    pthread_mutex_t persist_mutex;
    pthread_cond_t persist_cond;
    bms_pack_persist persist_queue[BMS_MAX_PACKS];
    uint32_t persist_pending;
    uint32_t persist_busy;
    uint32_t persist_stop;
    int persist_started;
    /* In diesem Zyklus wurde die Notabschaltung ausgeloest. */
    uint32_t emergency;
    /* Ein Kernel-Zugriff auf die Hardware ist fehlgeschlagen: beenden. */
    uint32_t fatal;
} daemon_ctx;

/* Ein Zyklus gilt erst als Haenger, wenn er diese Zeit ueberschreitet. Der
 * AFE-Watchdog liegt bei etwa 3 s; 1,5 s deckt auch einen kurz blockierten
 * SPI-Zugriff ab, ohne einen echten Stillstand zu verschleiern. */
#define BMS_CYCLE_STALL_TIMEOUT_MS 1500u

/* AN2022-02 sieht je Umschaltvorgang 1 s Messzeit vor. Der AFE liefert
 * alle 250 ms einen neuen Satz; 1 s deckt also mehrere Messungen ab und
 * stellt sicher, dass der letzte Wert sicher auf dem neuen Pull-Widerstand
 * beruht. */
#define BMS_DIAG_SETTLE_MS 1000u

/* Aendert sich SCH_CNT so lange nicht, liefert der AFE keine neuen Werte. */
#define BMS_SCH_CNT_TIMEOUT_MS 2000u

static volatile sig_atomic_t g_stop;

static void set_afe_state(daemon_ctx *ctx, uint32_t i, bms_afe_state state,
                          const char *reason)
{
    if (ctx->rt[i].afe_state == state)
        return;
    BMS_LOGI("Pack %u: AFE %s -> %s%s%s", i + 1,
             bms_afe_state_name(ctx->rt[i].afe_state), bms_afe_state_name(state),
             reason ? ": " : "", reason ? reason : "");
    ctx->rt[i].afe_state = state;
    ctx->pdo[i].afe_state = (uint32_t)state;
}

static void latch(daemon_ctx *ctx, uint32_t i, uint32_t faults,
                  const char *reason)
{
    uint32_t before = ctx->rt[i].latched_faults;
    ctx->rt[i].latched_faults |= faults;
    ctx->rt[i].active_faults |= faults;
    uint32_t added = ctx->rt[i].latched_faults & ~before;
    if (added) {
        char names[256];
        bms_format_faults(added, names, sizeof(names));
        BMS_LOGW("Pack %u: Fehler %s (%s)", i + 1, names,
                 reason ? reason : "?");
    }
}

/* String sicher abschalten und Runtime/PDO sofort angleichen. Ohne diesen
 * Schritt zeigte das PDO nach einem Kommunikationsfehler noch die alten
 * MOS-Bits und power_state ON, obwohl der String schon in FAULT steht. */
static void set_fault_outputs(daemon_ctx *ctx, uint32_t i)
{
    ctx->rt[i].power_state = BMS_POWER_FAULT;
    ctx->rt[i].mos_bits = 0;
    ctx->rt[i].balancing_mask = 0;
    ctx->rt[i].mos_bits_written = 0xFFFFFFFFu;
    ctx->rt[i].balance_mask_written = 0xFFFFFFFFu;
    ctx->pdo[i].valid = 0;
    bms_runtime_to_pdo(&ctx->rt[i], &ctx->pdo[i]);
}

/* Notabschaltung, auch aus der Zustandsmaschine heraus aufrufbar. */
static void emergency_off(daemon_ctx *ctx, const char *reason);
/* Nicht behebbarer Kernel-Fehler: Notabschaltung und Programmende. */
static void fatal_hw_error(daemon_ctx *ctx, const char *reason);

/* Kommunikationsfehler zaehlen.
 *
 * BMS_ERR_IO bedeutet in hw.c einen fehlgeschlagenen Kernel-Aufruf: ioctl()
 * fuer den SPI-Transfer bzw. gpiod_line_request_set_values() fuer die
 * CS-Leitungen. Ein solcher Fehler darf im Betrieb nicht vorkommen: Es wird
 * sofort notabgeschaltet und der Daemon beendet sich (fatal_hw_error).
 * Datenfehler (CRC, Format) werden dagegen nur gezaehlt und fuehren erst nach
 * max_consecutive_spi_errors zum sicheren Zustand des einen Strings. */
static void count_spi_error(daemon_ctx *ctx, uint32_t i, int rc,
                            const char *what)
{
    if (rc == BMS_OK) {
        if (ctx->rt[i].consecutive_spi_errors > 0)
            BMS_LOGI("Pack %u: Kommunikation wieder OK", i + 1);
        ctx->rt[i].consecutive_spi_errors = 0;
        ctx->pdo[i].spi_consecutive_errors = 0;
        return;
    }
    ctx->rt[i].consecutive_spi_errors++;
    ctx->rt[i].total_spi_errors++;
    ctx->pdo[i].spi_consecutive_errors = ctx->rt[i].consecutive_spi_errors;
    ctx->pdo[i].spi_error_count = ctx->rt[i].total_spi_errors;
    BMS_LOGD("Pack %u: %s fehlgeschlagen (%d, %u in Folge)", i + 1, what, rc,
             ctx->rt[i].consecutive_spi_errors);
    if (rc == BMS_ERR_IO) {
        BMS_LOGE("Pack %u: %s: Kernel-I/O-Fehler (%d)", i + 1, what, rc);
        fatal_hw_error(ctx, "SPI-Transfer");
        return;
    }
    if (ctx->rt[i].consecutive_spi_errors <
        ctx->global.max_consecutive_spi_errors)
        return;
    latch(ctx, i, BMS_FAULT_COMM_ERROR, what);
    set_afe_state(ctx, i, BMS_AFE_FAULT, "Kommunikationsfehler");
    if (bms_afe_safe(&ctx->transport, i) == BMS_ERR_IO) {
        BMS_LOGE("Pack %u: Safe-Kommando: Kernel-I/O-Fehler", i + 1);
        fatal_hw_error(ctx, "Safe-Kommando");
        return;
    }
    /* Runtime und PDO sofort auf FAULT bringen: das PDO darf nicht fuer einen
     * Zyklus noch geschlossene Ausgaenge melden, obwohl der String bereits
     * verriegelt ist. Nach Wiederkehr der Kommunikation muessen die MOS-Bits
     * neu geschrieben werden. */
    set_fault_outputs(ctx, i);
}

/* Safe-Kommando (MOS/Balancing aus) senden und wie jeden anderen Buszugriff
 * behandeln: Ein Kernel-Fehler loest die Notabschaltung aus. */
static void safe_pack(daemon_ctx *ctx, uint32_t i)
{
    count_spi_error(ctx, i, bms_afe_safe(&ctx->transport, i),
                    "Safe-Kommando");
}

/* CS-Multiplexer auf einen String umschalten. Ohne select (Simulation ohne
 * Mux) gibt es nichts zu tun. */
static int select_pack(daemon_ctx *ctx, uint32_t i)
{
    if (!ctx->transport.select)
        return BMS_OK;
    return ctx->transport.select(ctx->transport.ctx, i);
}

/* Setzt den AFE-Lebenszyklus zurueck. keep_faults sind Fehler, die diese
 * Funktion nicht loeschen darf: ein automatischer Neustart nach einem
 * AFE-Reset ist keine Bediener-Quittung. */
static void reset_afe_lifecycle(daemon_ctx *ctx, uint32_t i, const char *why,
                                uint32_t keep_faults)
{
    int rc = bms_afe_safe(&ctx->transport, i);
    if (rc == BMS_OK)
        rc = bms_afe_clear_alerts(&ctx->transport, i);
    if (rc == BMS_ERR_IO) {
        BMS_LOGE("Pack %u: %s: Kernel-I/O-Fehler (%d)", i + 1, why, rc);
        fatal_hw_error(ctx, why);
        return;
    }
    bms_clear_faults(&ctx->rt[i]);
    /* Nur softwaregefuehrte, stringuebergreifende Verriegelungen ueberleben
     * den AFE-Reset: AFE-Fehler erkennt der AFE nach der Neukonfiguration
     * selbst wieder, die Gesamtentladung kennt er nicht. bms_evaluate_faults()
     * nimmt latched_faults in active_faults auf, damit die Ausgaenge gesperrt
     * bleiben. */
    ctx->rt[i].latched_faults |= keep_faults;
    ctx->rt[i].active_faults |= keep_faults;
    ctx->pdo[i].hw_alert_flags = 0;
    ctx->pdo[i].hw_alert_state = 0;
    ctx->pdo[i].hw_alert_cells = 0;
    ctx->pdo[i].hw_alert_aux = 0;
    ctx->rt[i].diag_step = 0;
    ctx->rt[i].diag_step_ms = 0;
    /* Messwerte und Limits gehören zum alten Lebenszyklus. Besonders der
     * eingefrorene Strom würde sonst während Probe/Konfiguration/Diagnose
     * weiter im PDO stehen und das Gesamtentladelimit verfälschen. */
    ctx->pdo[i].valid = 0;
    ctx->pdo[i].current = 0.0f;
    ctx->pdo[i].fast_current = 0.0f;
    ctx->pdo[i].available_charge_current = 0.0f;
    ctx->pdo[i].available_discharge_current = 0.0f;
    set_afe_state(ctx, i, BMS_AFE_PROBE, why);
    bms_runtime_to_pdo(&ctx->rt[i], &ctx->pdo[i]);
}

static void handle_commands(daemon_ctx *ctx, uint32_t i)
{
    bms_cmd_snapshot cmd;
    bms_cmd_read(ctx->shm, i, &cmd);

    /* Neustart hat Vorrang: Beide Anforderungen im selben Zyklus werden
     * bestaetigt, aber der AFE wird nur einmal neu gestartet. Der fruehere
     * else-Zweig haette den Neustart bestaetigt und nie ausgefuehrt. */
    if (cmd.restart_request != ctx->last_restart_req[i]) {
        BMS_LOGI("Pack %u: AFE-Neustart angefordert", i + 1);
        reset_afe_lifecycle(ctx, i, "Neustart", 0);
    } else if (cmd.clear_request != ctx->last_clear_req[i]) {
        int had_fault = ctx->rt[i].latched_faults != 0 ||
                        ctx->rt[i].afe_state == BMS_AFE_FAULT;
        if (had_fault) {
            BMS_LOGI("Pack %u: Fehler quittiert", i + 1);
            reset_afe_lifecycle(ctx, i, "Quittierung", 0);
        } else {
            int rc = bms_afe_clear_alerts(&ctx->transport, i);
            if (rc == BMS_ERR_IO) {
                BMS_LOGE("Pack %u: Alarme loeschen: Kernel-I/O-Fehler (%d)",
                         i + 1, rc);
                fatal_hw_error(ctx, "Alarme loeschen");
            } else {
                BMS_LOGI("Pack %u: keine Fehler zu quittieren", i + 1);
            }
        }
    }

    if (cmd.seq != ctx->last_cmd_seq[i]) {
        if (cmd.charge_enable != ctx->rt[i].desired_charge ||
            cmd.discharge_enable != ctx->rt[i].desired_discharge)
            BMS_LOGI("Pack %u: Freigabe laden=%u entladen=%u", i + 1,
                     cmd.charge_enable, cmd.discharge_enable);
        ctx->rt[i].desired_charge = cmd.charge_enable ? 1u : 0u;
        ctx->rt[i].desired_discharge = cmd.discharge_enable ? 1u : 0u;
    }

    ctx->last_cmd_seq[i] = cmd.seq;
    ctx->last_clear_req[i] = cmd.clear_request;
    ctx->last_restart_req[i] = cmd.restart_request;
    bms_cmd_ack(ctx->shm, i, cmd.seq, cmd.clear_request, cmd.restart_request);
}

static void update_from_persist(daemon_ctx *ctx, uint32_t i)
{
    ctx->pdo[i].soc = bms_soc_pack_soc(&ctx->persist[i]);
    ctx->pdo[i].cycle_count = ctx->persist[i].cycle_count;
    ctx->pdo[i].total_capacity_ah = bms_soc_total_capacity_ah(&ctx->soc[i]);
    ctx->pdo[i].available_capacity_ah =
        bms_soc_available_capacity_ah(&ctx->soc[i], &ctx->persist[i]);
}

/* ALERT-Leitungen lesen. Sie haengen an keinem Multiplexer, ein Satz deckt
 * alle Strings ab. Die Leitungen sind nur das Sammelsignal des AFE; die
 * Fehler selbst kommen aus den ALRT_*-Registern. */
static void read_alert_lines(daemon_ctx *ctx)
{
    uint32_t mask = 0;
    if (ctx->hw) {
        int rc = bms_hw_alert_lines(ctx->hw, &mask);
        if (rc == BMS_ERR_IO) {
            fatal_hw_error(ctx, "ALERT-Leitungen");
            return;
        }
    }
    for (uint32_t i = 0; i < ctx->pack_count; i++)
        ctx->pdo[i].hw_alert_line = (mask >> i) & 1u;
}

static void run_afe_fsm(daemon_ctx *ctx, uint32_t i, uint64_t now_ms)
{
    bms_pack_runtime *rt = &ctx->rt[i];
    bms_pack_pdo *pdo = &ctx->pdo[i];
    const bms_pack_config *cfg = &ctx->cfg[i];
    bms_afe_status status;
    bms_afe_raw raw;
    bms_afe_measurement meas;
    int rc;

    switch (rt->afe_state) {
    case BMS_AFE_DISABLED:
        return;

    case BMS_AFE_PROBE: {
        uint32_t top = 0;
        rc = bms_afe_probe(&ctx->transport, i, &top);
        if (rc == BMS_ERR_UNAVAILABLE)
            return; /* Selbsttest laeuft noch */
        count_spi_error(ctx, i, rc, "Probe");
        if (rc != BMS_OK)
            return;
        BMS_LOGI("Pack %u: PB7170 erkannt (TOP_STATUS=0x%04X, PWR_STATE=%u)",
                 i + 1, top, (top >> 13) & 0x3u);
        safe_pack(ctx, i);
        if (ctx->emergency)
            return;
        set_afe_state(ctx, i, BMS_AFE_CONFIGURE, NULL);
        return;
    }

    case BMS_AFE_CONFIGURE:
        rc = bms_afe_write_config(&ctx->transport, i, cfg);
        if (rc == BMS_OK)
            rc = bms_afe_verify_config(&ctx->transport, i, cfg);
        count_spi_error(ctx, i, rc, "Konfiguration");
        if (rc != BMS_OK) {
            if (rt->consecutive_spi_errors >=
                ctx->global.max_consecutive_spi_errors)
                latch(ctx, i, BMS_FAULT_CONFIG_ERROR, "Konfiguration");
            return;
        }
        rc = bms_afe_clear_alerts(&ctx->transport, i);
        if (rc == BMS_OK)
            rc = bms_afe_enable_watchdog(&ctx->transport, i);
        count_spi_error(ctx, i, rc, "Watchdog");
        if (rc != BMS_OK)
            return;
        rt->diag_step = 0;
        set_afe_state(ctx, i, BMS_AFE_DIAGNOSE, "Konfiguration geschrieben");
        return;

    /* Die Diagnose läuft über mehrere Zyklen: der PB7170 liefert pro Zyklus
     * nur einen Satz Messwerte. Nach jedem Umschalten der Stromquelle wird
     * eine Sekunde gewartet (AN2022-02), bevor gelesen wird. */
    case BMS_AFE_DIAGNOSE:
        if (rt->diag_step == 0) {
            rc = bms_afe_diag_unlock(&ctx->transport, i);
            if (rc == BMS_OK)
                rc = bms_afe_diag_pullup(&ctx->transport, i);
            count_spi_error(ctx, i, rc, "Diagnose");
            if (rc == BMS_OK) {
                rt->diag_step = 1;
                rt->diag_step_ms = now_ms;
            }
            return;
        }
        /* Schritt 3 haengt an keiner Wartezeit: beide Messungen liegen vor,
         * es wird nur noch die Diagnosekonfiguration zurueckgenommen. Ein
         * Fehler hier wiederholt ausschliesslich das Loeschen, nie die
         * Messung. */
        if (rt->diag_step == 3) {
            rc = bms_afe_diag_clear(&ctx->transport, i);
            count_spi_error(ctx, i, rc, "Diagnose");
            if (rc != BMS_OK)
                return;
            uint16_t suspicious = bms_afe_diag_compare(
                &ctx->diag_up[i], &ctx->diag_down[i], cfg->cell_count,
                ctx->global.diag_wire_break_delta_lsb);
            rt->diag_result = suspicious;
            if (suspicious) {
                latch(ctx, i, BMS_FAULT_DIAG_ERROR, "Kabelbruchdiagnose");
                set_afe_state(ctx, i, BMS_AFE_FAULT, "Diagnose fehlerhaft");
                safe_pack(ctx, i);
            } else {
                BMS_LOGI("Pack %u: Diagnose erfolgreich", i + 1);
                set_afe_state(ctx, i, BMS_AFE_RUN, NULL);
            }
            return;
        }
        if (now_ms - rt->diag_step_ms < BMS_DIAG_SETTLE_MS)
            return;
        if (rt->diag_step == 1) {
            rc = bms_afe_diag_read(&ctx->transport, i, &ctx->diag_up[i]);
            if (rc == BMS_OK)
                rc = bms_afe_diag_pulldown(&ctx->transport, i);
            count_spi_error(ctx, i, rc, "Diagnose");
            if (rc == BMS_OK) {
                rt->diag_step = 2;
                rt->diag_step_ms = now_ms;
            }
            return;
        }
        if (rt->diag_step == 2) {
            /* Schlaegt das Lesen fehl, bleibt die Pull-down-Konfiguration
             * aktiv und derselbe Schritt wird wiederholt. Erst zwei gueltige
             * Messungen fuehren zu Schritt 3; sonst wuerde mit den Werten der
             * bereits zurueckgenommenen Diagnosekonfiguration verglichen. */
            rc = bms_afe_diag_read(&ctx->transport, i, &ctx->diag_down[i]);
            count_spi_error(ctx, i, rc, "Diagnose");
            if (rc != BMS_OK)
                return;
            rt->diag_step = 3;
            return;
        }
        return;

    case BMS_AFE_RUN: {
        rc = bms_afe_read_status(&ctx->transport, i, &status);
        if (rc != BMS_OK) {
            count_spi_error(ctx, i, rc, "Status lesen");
            pdo->valid = 0;
            pdo->spi_consecutive_errors = rt->consecutive_spi_errors;
            pdo->spi_error_count = rt->total_spi_errors;
            return;
        }

        pdo->hw_status = status.status_misc;
        pdo->hw_alert_flags =
            (uint32_t)status.alert_flags0 | ((uint32_t)status.alert_flags1 << 16);
        pdo->hw_alert_state =
            (uint32_t)status.alert_state0 | ((uint32_t)status.alert_state1 << 16);
        pdo->hw_alert_cells =
            (uint32_t)status.alert_ovcell | ((uint32_t)status.alert_uvcell << 16);
        pdo->hw_alert_aux = status.alert_aux;
        pdo->hw_balancer_timer = status.balancer_timer;
        pdo->hw_balancer_status = status.balancer_status;

        /* Ein Reset des AFE (EMV, Brown-out) setzt Schwellen, Watchdog und
         * MOS_SHUT_EN auf die Defaults zurueck. Der AFE meldet das selbst in
         * ALRT_STAT0[14]; ein zyklisches Ruecklesen aller Konfigurations-
         * register ist damit unnoetig. reset_afe_lifecycle() loescht das Bit
         * und konfiguriert den String neu. */
        if (status.alert_state0 & PB7170_ALRT_STAT0_RST) {
            BMS_LOGW("Pack %u: AFE meldet Reset - Konfiguration wird "
                     "erneuert", i + 1);
            /* Nur die Fehler, die die Neukonfiguration selbst aufhebt,
             * werden verworfen. Harte AFE-Ereignisse (Ueberstrom,
             * Kurzschluss, Watchdog, externe Abschaltung) und die
             * Gesamtentladung bleiben verriegelt: ein AFE-Reset ist keine
             * Bediener-Quittung. */
            uint32_t keep =
                ctx->rt[i].latched_faults &
                ~(uint32_t)(BMS_FAULT_AFE_STATE_ERROR | BMS_FAULT_CONFIG_ERROR |
                            BMS_FAULT_DIAG_ERROR | BMS_FAULT_COMM_ERROR |
                            BMS_FAULT_MEASUREMENT_INVALID);
            reset_afe_lifecycle(ctx, i, "AFE-Reset", keep);
            return;
        }

        /* STATUS_MISC[14:10] = SCH_CNT (Schedule Count, ein Schritt pro
         * 62,5-ms-Basisframe). Die Messwerte werden in 4-Frame-Blöcken
         * (250 ms) fertig; der Block ergibt sich aus SCH_CNT >> 2.
         * Zwischen zwei Blöcken wird derselbe Messsatz nicht erneut gelesen. */
        uint32_t sch_cnt = (status.status_misc >> 10) & 0x1Fu;
        if (rt->sch_cnt_valid &&
            now_ms - rt->last_sch_change_ms > BMS_SCH_CNT_TIMEOUT_MS) {
            /* Seit mehr als 2 s keine neue Auswertung. Das deckt sowohl einen
             * stehenden Scheduler als auch einen 2-s-Stall ab; bei 2 s wäre
             * der 5-Bit-SCH_CNT gerade einmal umgelaufen und der Block wieder
             * derselbe. Weiterarbeiten mit alten Werten waere gefaehrlich. */
            BMS_LOGW("Pack %u: keine neuen Messwerte seit %llu ms", i + 1,
                     (unsigned long long)(now_ms - rt->last_sch_change_ms));
            latch(ctx, i, BMS_FAULT_AFE_STATE_ERROR, "Scheduler steht");
            set_afe_state(ctx, i, BMS_AFE_FAULT, "Scheduler steht");
            safe_pack(ctx, i);
            set_fault_outputs(ctx, i);
            return;
        }
        if (!rt->sch_cnt_valid) {
            rt->sch_cnt_valid = 1;
            rt->last_sch_cnt = sch_cnt;
            rt->last_sch_change_ms = now_ms;
        } else if (sch_cnt != rt->last_sch_cnt) {
            rt->last_sch_cnt = sch_cnt;
            rt->last_sch_change_ms = now_ms;
        }

        uint32_t sets = 0;
        int new_data = bms_measurement_step(rt, sch_cnt, &sets);
        float meas_dt = 0.0f;

        if (!new_data) {
            /* Kein neuer Messsatz. Vor dem ersten Satz sind die PDO-Werte
             * noch leer und dürfen nicht bewertet werden. */
            if (!rt->measurement_valid)
                return;
        } else {
            rc = bms_afe_read_measurements(&ctx->transport, i, &raw);
            if (rc != BMS_OK) {
                count_spi_error(ctx, i, rc, "Messwerte lesen");
                /* Der Messblock gilt als nicht gelesen: kein Commit, damit
                 * derselbe Block im naechsten Zyklus erneut gelesen wird.
                 * measurement_valid=0 verhindert ausserdem, dass der alte
                 * Messsatz in den Folgezyklen als gueltig weiterlaeuft. */
                rt->measurement_valid = 0;
                pdo->valid = 0;
                pdo->spi_consecutive_errors = rt->consecutive_spi_errors;
                pdo->spi_error_count = rt->total_spi_errors;
                return;
            }
            bms_measurement_commit(rt, sch_cnt);
            rt->measurement_valid = 1;

            bms_afe_convert(&raw, cfg, &meas);
            pdo->current = meas.current;
            pdo->fast_current = meas.fast_current;
            pdo->current_raw = meas.current_raw;
            pdo->fast_current_raw = meas.fast_current_raw;
            pdo->pack_voltage = meas.pack_voltage;
            pdo->cell_sum_voltage = meas.cell_sum_voltage;
            pdo->die_temperature = meas.die_temperature;
            for (uint32_t c = 0; c < BMS_CELLS_PER_PACK; c++)
                pdo->cell_voltage[c] = meas.cells[c];
            for (uint32_t c = 0; c < BMS_NTC_PER_PACK; c++)
                pdo->ntc_temperature[c] = meas.ntc[c];

            /* Balancing und Zellmessung teilen sich die Leitung. Der
             * Balancerstrom I = U/R_bal verursacht an R_line einen
             * Spannungsabfall, der in der Messung fehlt. BLSW_STAT nennt
             * die tatsaechlich eingeschalteten Balancer-Schalter. */
            float correction = bms_correct_balancing_cells(
                pdo->cell_voltage, cfg->cell_count, status.balancer_status,
                cfg->balancer_resistance_ohm,
                cfg->balancer_line_resistance_ohm);
            if (correction > 0.0f)
                pdo->cell_sum_voltage += correction;

            if (sets > 0) {
                /* Ein Satz = 250 ms; bei n Sätzen seit der letzten Buchung
                 * wird der gemessene Strom über n * 250 ms fortgeschrieben. */
                meas_dt = 0.25f * (float)sets;
                if (sets > 1)
                    BMS_LOGW("Pack %u: %u Messsatz/Messsätze verpasst",
                             i + 1, sets - 1u);
                /* Bei offenen Ausgaengen fliesst kein Strom; der
                 * CADC-Offset wuerde sonst den SOC drift lassen. */
                float soc_current =
                    (rt->power_state == BMS_POWER_OFF ||
                     rt->power_state == BMS_POWER_FAULT)
                        ? 0.0f
                        : pdo->current;
                int sync = bms_soc_update(
                    &ctx->soc[i], &ctx->persist[i], soc_current, meas_dt,
                    pdo->cell_voltage, cfg->cell_count,
                    pdo->ntc_temperature, cfg->ntc_count);
                if (sync == BMS_SOC_SYNC_FULL)
                    BMS_LOGI("Pack %u: voller Ladeendpunkt erkannt - SOC auf "
                             "100 %% synchronisiert",
                             i + 1);
            } else if (!ctx->persist[i].initialized) {
                /* Erster Satz: nur OCV-Startwert, keine Coulomb-Integration
                 * (die Zeitbasis fehlt noch). */
                bms_soc_persist_init(&ctx->persist[i], &ctx->soc[i],
                                     pdo->cell_voltage, cfg->cell_count);
            }
            update_from_persist(ctx, i);
            count_spi_error(ctx, i, BMS_OK, "Messwerte lesen");
            /* Nur ein frisch gelesener Satz ist gueltig. Zyklen ohne neuen
             * Block behalten den letzten gueltigen Satz, duerfen ihn aber
             * nach einem Lesefehler nicht wieder als frisch markieren. */
            pdo->valid = 1;
        }

        uint32_t prev_active = rt->active_faults;
        uint32_t prev_power = (uint32_t)rt->power_state;
        if (bms_pack_update(rt, pdo, cfg, &ctx->global, ctx->bus_voltage,
                            (int)ctx->bus_valid, now_ms, meas_dt)) {
            set_afe_state(ctx, i, BMS_AFE_FAULT, "AFE-Fehler");
            safe_pack(ctx, i);
            set_fault_outputs(ctx, i);
            return;
        }

        if (rt->active_faults & ~prev_active) {
            char names[256];
            bms_format_faults(rt->active_faults & ~prev_active, names,
                              sizeof(names));
            BMS_LOGW("Pack %u: aktiver Fehler %s", i + 1, names);
        }

        /* Der AFE verlaesst den Schutz-Zustand erst, wenn die Software die
         * Ereignis-Flags loescht und die MOS erneut freigibt (Datenblatt
         * Abschnitt 10.8). Der Daemon nimmt deshalb selbstheilende Ereignisse
         * selbst zurueck - sonst bliebe eine Zell-/Pack-Spannung oder die
         * Die-Temperatur dauerhaft gesperrt, obwohl der AFE die Bedingung
         * laengst nicht mehr meldet. Welche Flags das sind, entscheidet
         * bms_ackable_alert_flags(): harte Ereignisse (Ueberstrom,
         * Kurzschluss, Watchdog, Zellabgleich, AUXIN, SPI) und FLG_LV bleiben
         * bis zur Quittierung stehen. */
        uint32_t ack = bms_ackable_alert_flags(
            pdo->hw_alert_flags, pdo->hw_alert_state, pdo->hw_alert_cells,
            pdo->hw_alert_aux);
        if (ack != 0) {
            rc = bms_afe_ack_flags(&ctx->transport, i, (uint16_t)(ack & 0xFFFFu),
                                   (uint16_t)(ack >> 16));
            count_spi_error(ctx, i, rc, "Alarm-Flags quittieren");
            if (rc != BMS_OK)
                return;
            /* Nach dem Loeschen genau einmal neu schreiben, damit der AFE die
             * Ausgaenge wieder freigibt. */
            rt->mos_bits_written = 0xFFFFFFFFu;
        }

        uint32_t mask = rt->balancing_mask;
        /* MOS_TRIG nur bei Aenderung schreiben. Der AFE haelt die Ausgaenge
         * selbst geschlossen, solange ein Schutz aktiv ist; nach dem
         * Quittieren (ALRT_FLG geloescht) setzt er sie erst mit dem naechsten
         * Schreibzugriff zurueck - deshalb setzt bms_clear_faults() den
         * Schreibcache auf "ungueltig". */
        if (rt->mos_bits != rt->mos_bits_written) {
            rc = bms_afe_set_mos(&ctx->transport, i, rt->mos_bits);
            count_spi_error(ctx, i, rc, "MOS-Ansteuerung");
            if (rc != BMS_OK)
                return; /* kein weiterer Zugriff nach Notabschaltung */
            rt->mos_bits_written = rt->mos_bits;
        }
        if (mask != rt->balance_mask_written ||
            (mask != 0 && pdo->hw_balancer_timer == 0)) {
            rc = bms_afe_set_balancing(&ctx->transport, i, (uint16_t)mask, 40);
            count_spi_error(ctx, i, rc, "Balancing");
            if (rc != BMS_OK)
                return; /* kein weiterer Zugriff nach Notabschaltung */
            rt->balance_mask_written = mask;
        }

        if (rt->power_state != (bms_power_state)prev_power)
            BMS_LOGI("Pack %u: Leistungsstufe %s", i + 1,
                     bms_power_state_name(rt->power_state));
        return;
    }

    case BMS_AFE_FAULT:
        /* Wiederholversuch im Fehlerzustand: Scheitert auch das Safe-Kommando
         * am Kernel, wird notabgeschaltet - aber nur, solange die
         * Notabschaltung noch nicht aktiv ist (sonst eine Meldung alle 5
         * Zyklen bei dauerhaft defektem Bus). */
        if ((ctx->cycle % 5u) == 0) {
            int safe_rc = bms_afe_safe(&ctx->transport, i);
            if (safe_rc == BMS_ERR_IO) {
                BMS_LOGE("Pack %u: Safe-Kommando: Kernel-I/O-Fehler", i + 1);
                fatal_hw_error(ctx, "Safe-Kommando");
            }
        }
        set_fault_outputs(ctx, i);
        pdo->faults = rt->active_faults;
        pdo->latched_faults = rt->latched_faults;
        return;

    default:
        return;
    }
}

/* 1, solange mindestens ein String die globale Entladeauslösung noch
 * nicht quittiert hat. */
static int total_discharge_tripped(const daemon_ctx *ctx)
{
    for (uint32_t i = 0; i < ctx->pack_count; i++)
        if (ctx->rt[i].latched_faults & BMS_FAULT_TOTAL_OC_DISCHARGE)
            return 1;
    return 0;
}

static void publish(daemon_ctx *ctx, int alive)
{
    bms_shm *shm = ctx->shm;
    if (!shm)
        return;

    bms_ipc_publish_begin(shm);
    /* Identität (Magic/ABI/Größe), Sync-Zähler und Doorbell bleiben erhalten;
     * nur die Messdaten werden überschrieben. */
    bms_shm_header hdr = shm->hdr;
    hdr.pack_count = ctx->pack_count;
    hdr.pack_capacity = BMS_MAX_PACKS;
    hdr.alive = alive ? 1u : 0u;
    hdr.cycle = ctx->cycle;
    bms_now_ts(&hdr.timestamp_s, &hdr.timestamp_ns);
    hdr.bus_voltage = ctx->bus_voltage;
    hdr.bus_voltage_valid = ctx->bus_valid;
    hdr.total_discharge_limit_a = ctx->global.max_total_discharge_current_a;
    hdr.total_discharge_tripped =
        total_discharge_tripped(ctx) ? 1u : 0u;
    bms_model_aggregate(&hdr, ctx->pdo, ctx->pack_count);
    memcpy(&shm->hdr, &hdr, sizeof(hdr));
    memcpy(shm->packs, ctx->pdo, ctx->pack_count * sizeof(ctx->pdo[0]));
    bms_ipc_publish_end(shm);
}

static void *persist_worker(void *arg)
{
    daemon_ctx *ctx = arg;

    /* Der Hauptthread laeuft ggf. mit SCHED_FIFO; der Schreiber darf ihn
     * waehrend eines fsync nicht verdraengen. */
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    if (pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp) != 0)
        BMS_LOGD("Persistenz-Thread: SCHED_OTHER nicht gesetzt");
    if (setpriority(PRIO_PROCESS, 0, 19) != 0)
        BMS_LOGD("Persistenz-Thread: nice 19 nicht gesetzt");

    pthread_mutex_lock(&ctx->persist_mutex);
    for (;;) {
        while (ctx->persist_pending == 0 && !ctx->persist_stop)
            pthread_cond_wait(&ctx->persist_cond, &ctx->persist_mutex);
        if (ctx->persist_pending == 0 && ctx->persist_stop)
            break;

        uint32_t pending = ctx->persist_pending;
        ctx->persist_pending = 0;
        bms_pack_persist work[BMS_MAX_PACKS];
        for (uint32_t i = 0; i < BMS_MAX_PACKS; i++)
            if (pending & (1u << i))
                work[i] = ctx->persist_queue[i];
        ctx->persist_busy = 1;
        pthread_mutex_unlock(&ctx->persist_mutex);

        for (uint32_t i = 0; i < BMS_MAX_PACKS; i++) {
            if (!(pending & (1u << i)))
                continue;
            int rc = bms_state_write(ctx->global.state_dir, i, &work[i]);
            if (rc != BMS_OK)
                BMS_LOGW("Pack %u: Zustand konnte nicht gespeichert werden (%d)",
                         i + 1, rc);
        }

        pthread_mutex_lock(&ctx->persist_mutex);
        ctx->persist_busy = 0;
        pthread_cond_broadcast(&ctx->persist_cond);
    }
    pthread_mutex_unlock(&ctx->persist_mutex);
    return NULL;
}

static int persist_start(daemon_ctx *ctx)
{
    if (pthread_mutex_init(&ctx->persist_mutex, NULL) != 0)
        return BMS_ERR;
    if (pthread_cond_init(&ctx->persist_cond, NULL) != 0) {
        pthread_mutex_destroy(&ctx->persist_mutex);
        return BMS_ERR;
    }
    ctx->persist_pending = 0;
    ctx->persist_busy = 0;
    ctx->persist_stop = 0;
    ctx->persist_started = 1;
    if (pthread_create(&ctx->persist_thread, NULL, persist_worker, ctx) != 0) {
        ctx->persist_started = 0;
        pthread_cond_destroy(&ctx->persist_cond);
        pthread_mutex_destroy(&ctx->persist_mutex);
        return BMS_ERR;
    }
    return BMS_OK;
}

static void persist_shutdown(daemon_ctx *ctx)
{
    if (!ctx->persist_started)
        return;
    pthread_mutex_lock(&ctx->persist_mutex);
    ctx->persist_stop = 1;
    pthread_cond_signal(&ctx->persist_cond);
    pthread_mutex_unlock(&ctx->persist_mutex);
    pthread_join(ctx->persist_thread, NULL);
    pthread_cond_destroy(&ctx->persist_cond);
    pthread_mutex_destroy(&ctx->persist_mutex);
    ctx->persist_started = 0;
}

static void persist_flush(daemon_ctx *ctx)
{
    if (!ctx->persist_started)
        return;
    pthread_mutex_lock(&ctx->persist_mutex);
    while (ctx->persist_pending != 0 || ctx->persist_busy)
        pthread_cond_wait(&ctx->persist_cond, &ctx->persist_mutex);
    pthread_mutex_unlock(&ctx->persist_mutex);
}

static void save_state(daemon_ctx *ctx, uint32_t i)
{
    if (!ctx->persist_started) {
        int rc = bms_state_write(ctx->global.state_dir, i, &ctx->persist[i]);
        if (rc != BMS_OK)
            BMS_LOGW("Pack %u: Zustand konnte nicht gespeichert werden (%d)",
                     i + 1, rc);
        return;
    }
    pthread_mutex_lock(&ctx->persist_mutex);
    ctx->persist_queue[i] = ctx->persist[i];
    ctx->persist_pending |= 1u << i;
    pthread_cond_signal(&ctx->persist_cond);
    pthread_mutex_unlock(&ctx->persist_mutex);
}

static void save_states(daemon_ctx *ctx)
{
    for (uint32_t i = 0; i < ctx->pack_count; i++)
        save_state(ctx, i);
    BMS_LOGI("Persistente Zustände zur Sicherung eingereiht");
}

/* Notabschaltung: Ausgänge sperren und einen quittierbaren Systemfehler
 * setzen. Wird bei wiederholten Zyklus-Überläufen und bei Kernel-Fehlern auf
 * dem AFE-Bus (GPIO setzen, SPI-Transfer) ausgelöst. */
static void emergency_off(daemon_ctx *ctx, const char *reason)
{
    BMS_LOGE("Notabschaltung: %s - Ausgaenge werden gesperrt",
             reason ? reason : "?");
    ctx->emergency = 1;
    for (uint32_t i = 0; i < ctx->pack_count; i++) {
        int sel_rc = select_pack(ctx, i);
        if (sel_rc != BMS_OK) {
            /* Ohne Umschaltung ginge das Safe-Kommando an den zuletzt
             * gewaehlten String. Lieber gar nicht schreiben und melden,
             * dass dieser String nicht gesperrt werden konnte. */
            BMS_LOGE("Pack %u: CS-Multiplexer nicht umschaltbar (%d) - "
                     "Ausgaenge koennen nicht gesperrt werden",
                     i + 1, sel_rc);
        } else if (bms_afe_safe(&ctx->transport, i) == BMS_ERR_IO) {
            BMS_LOGE("Pack %u: Safe-Kommando nicht sendbar - "
                     "Ausgaenge koennen nicht gesperrt werden", i + 1);
        }
        ctx->pdo[i].valid = 0;
        ctx->rt[i].mos_bits = 0;
        ctx->rt[i].mos_bits_written = 0xFFFFFFFFu;
        ctx->rt[i].balancing_mask = 0;
        ctx->rt[i].balance_mask_written = 0xFFFFFFFFu;
        latch(ctx, i, BMS_FAULT_SYSTEM_ERROR,
              reason ? reason : "Unbekannt");
        set_afe_state(ctx, i, BMS_AFE_FAULT, reason);
        bms_runtime_to_pdo(&ctx->rt[i], &ctx->pdo[i]);
    }
}

/* Kernel-Fehler auf einem Geraetefile (ioctl, pread, gpiod): Die Hardware
 * ist nicht mehr ansprechbar. Ausgaenge bestmoeglich sperren und den Daemon
 * mit Fehler beenden - weiterarbeiten waere blind. */
static void fatal_hw_error(daemon_ctx *ctx, const char *reason)
{
    if (ctx->fatal)
        return;
    BMS_LOGE("Hardwarezugriff nicht mehr moeglich (%s) - bmsd beendet sich",
             reason ? reason : "?");
    ctx->fatal = 1;
    emergency_off(ctx, reason);
}

/* Globales Entladelimit überschritten: alle Strings sofort sicher abschalten
 * und den Fehler in jedem String latchen. Der AFE bleibt im Zustand RUN,
 * damit die Messwerte weiterlaufen und eine Quittierung möglich bleibt.
 * Das Safe-Kommando wirkt direkt; der Cache wird verworfen, damit der
 * nächste reguläre Zyklus die MOS-Bits wieder schreibt. */
static void trip_total_discharge(daemon_ctx *ctx, float discharge_a)
{
    BMS_LOGE("Gesamtentladestrom %.1f A ueberschreitet Limit %.1f A - "
             "alle %u Strings werden gesperrt",
             discharge_a, ctx->global.max_total_discharge_current_a,
             ctx->pack_count);

    for (uint32_t i = 0; i < ctx->pack_count; i++) {
        bms_pack_runtime *rt = &ctx->rt[i];
        rt->latched_faults |= BMS_FAULT_TOTAL_OC_DISCHARGE;
        rt->active_faults |= BMS_FAULT_TOTAL_OC_DISCHARGE;
        rt->power_state = BMS_POWER_FAULT;
        rt->mos_bits = 0;
        rt->balancing_mask = 0;
        rt->precharge_start_ms = 0;
        rt->bus_invalid_since_ms = 0;
        rt->mos_bits_written = 0xFFFFFFFFu;
        rt->balance_mask_written = 0xFFFFFFFFu;
        bms_runtime_to_pdo(rt, &ctx->pdo[i]);

        if (ctx->fatal || ctx->emergency)
            break;
        if (select_pack(ctx, i) != BMS_OK) {
            fatal_hw_error(ctx, "CS-Multiplexer");
            break;
        }
        safe_pack(ctx, i);
    }
}

/* Prüft den Summenstrom aller Strings mit geschlossenem Leistungspfad gegen
 * das konfigurierte Entladelimit. Die Auslösung ist latchend: Solange ein
 * String den Fehler noch nicht quittiert hat, wird nicht erneut geschaltet.
 * Erst nach dem letzten clear wird die Bedingung wieder ausgewertet. */
static void check_total_discharge(daemon_ctx *ctx)
{
    const float limit = ctx->global.max_total_discharge_current_a;
    if (limit <= 0.0f || ctx->fatal || ctx->emergency)
        return;

    /* Kann ein String seinen Strom nicht mehr messen (Kommunikationsfehler,
     * Ausgaenge moeglicherweise noch geschlossen), ist die Summe
     * unvollstaendig. Dann wird das Limit nicht bewertet, statt einen zu
     * kleinen Wert als wahr zu nehmen; das PDO meldet total_current_valid=0.
     * Die betroffenen Strings sind bereits in FAULT und werden vom AFE-
     * Watchdog spaetestens nach ~3 s abgeschaltet. */
    if (!bms_model_current_known(ctx->pdo, ctx->pack_count)) {
        uint64_t now = bms_now_ms();
        if (now - ctx->last_current_warn_ms > 60000u) {
            BMS_LOGW("Gesamtstrom unbekannt - Gesamtentladelimit wird nicht "
                     "bewertet");
            ctx->last_current_warn_ms = now;
        }
        return;
    }

    float discharge =
        bms_model_total_discharge_current(ctx->pdo, ctx->pack_count);
    if (discharge <= limit)
        return;

    /* Erst wenn kein String mehr verriegelt ist, also der Bediener zuletzt
     * quittiert hat, wird neu ausgewertet. Sonst wuerde das Quittieren eines
     * einzelnen Strings alle anderen sofort wieder abschalten. */
    for (uint32_t i = 0; i < ctx->pack_count; i++) {
        if (ctx->rt[i].latched_faults & BMS_FAULT_TOTAL_OC_DISCHARGE)
            return;
    }

    trip_total_discharge(ctx, discharge);
}

static void read_bus(daemon_ctx *ctx)
{
    float voltage = 0.0f;
    int rc;
#if BMS_WITH_SIM
    if (ctx->sim) {
        rc = bms_sim_bus_voltage(ctx->sim, &voltage);
    } else
#endif
    if (ctx->hw) {
        rc = bms_hw_bus_voltage(ctx->hw, &ctx->global, &voltage);
    } else {
        rc = BMS_ERR_UNAVAILABLE;
    }

    if (rc == BMS_OK) {
        ctx->bus_voltage = voltage;
        ctx->bus_valid = 1;
        return;
    }
    if (rc == BMS_ERR_IO) {
        /* pread() auf die IIO-Datei ist fehlgeschlagen. */
        fatal_hw_error(ctx, "Busspannungs-ADC");
        return;
    }
    ctx->bus_valid = 0;
    uint64_t now = bms_now_ms();
    if (now - ctx->last_bus_warn_ms > 60000u) {
        BMS_LOGW("Busspannung ungueltig (%d) - Vorladung gesperrt", rc);
        ctx->last_bus_warn_ms = now;
    }
}

static void run_cycle(daemon_ctx *ctx, float dt_s)
{
    uint64_t now_ms = bms_now_ms();
    ctx->cycle++;
    ctx->emergency = 0;

#if BMS_WITH_SIM
    if (ctx->sim)
        bms_sim_step(ctx->sim, dt_s);
#endif
    read_bus(ctx);
    if (ctx->fatal)
        return;
    read_alert_lines(ctx);
    if (ctx->fatal)
        return;

    for (uint32_t i = 0; i < ctx->pack_count; i++) {
        if (ctx->fatal)
            break;
        /* Erst umschalten, dann zugreifen: schlaegt das Setzen der
         * CS-Leitungen fehl, zeigt der Mux noch auf den vorherigen String.
         * Ein Kernel-Fehler an GPIO/SPI darf im Betrieb nicht vorkommen -
         * dann wird notabgeschaltet und der Daemon beendet. */
        int sel_rc = select_pack(ctx, i);
        if (sel_rc != BMS_OK) {
            /* fatal_hw_error() meldet den betroffenen String selbst. */
            fatal_hw_error(ctx, "CS-Multiplexer");
            break;
        }
        handle_commands(ctx, i);
        if (ctx->emergency)
            break;
        run_afe_fsm(ctx, i, now_ms);
        if (ctx->emergency)
            break;
    }

    check_total_discharge(ctx);
    publish(ctx, 1);

    if (ctx->global.persist_interval_s > 0 &&
        now_ms - ctx->last_persist_ms >=
            (uint64_t)ctx->global.persist_interval_s * 1000u) {
        /* Einen String pro Zyklus einreihen: Der Hintergrund-Thread
         * schreibt, der Echtzeitzyklus wartet nicht auf das Flash. */
        save_state(ctx, ctx->next_persist_pack);
        ctx->next_persist_pack++;
        if (ctx->next_persist_pack >= ctx->pack_count) {
            ctx->next_persist_pack = 0;
            ctx->last_persist_ms = now_ms;
            BMS_LOGI("Alle Zustände zur Sicherung eingereiht");
        }
    }
}

static int setup_timer(uint32_t cycle_ms, int *fd_out)
{
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (fd < 0)
        return BMS_ERR_IO;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_interval.tv_sec = cycle_ms / 1000u;
    its.it_interval.tv_nsec = (long)(cycle_ms % 1000u) * 1000000L;
    its.it_value = its.it_interval;
    if (timerfd_settime(fd, 0, &its, NULL) != 0) {
        close(fd);
        return BMS_ERR_IO;
    }
    *fd_out = fd;
    return BMS_OK;
}

static int setup_signalfd(int *fd_out)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGQUIT);
    sigaddset(&mask, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0)
        return BMS_ERR_IO;
    int fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (fd < 0)
        return BMS_ERR_IO;
    *fd_out = fd;
    return BMS_OK;
}

static int acquire_lock(const char *path)
{
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    if (ftruncate(fd, 0) == 0)
        dprintf(fd, "%ld\n", (long)getpid());
    return fd;
}

static void apply_overrides(bms_global_config *global,
                            const bmsd_options *opt)
{
    if (opt->shm_name)
        bms_strlcpy(global->shm_name, opt->shm_name,
                    sizeof(global->shm_name));
    if (opt->state_dir)
        bms_strlcpy(global->state_dir, opt->state_dir,
                    sizeof(global->state_dir));
    if (opt->spi_device)
        bms_strlcpy(global->spi_device, opt->spi_device,
                    sizeof(global->spi_device));
    if (opt->gpio_chip)
        bms_strlcpy(global->gpio_chip, opt->gpio_chip,
                    sizeof(global->gpio_chip));
    if (opt->iio_path)
        bms_strlcpy(global->iio_path, opt->iio_path,
                    sizeof(global->iio_path));
}

int bmsd_run(const bmsd_options *opt)
{
    daemon_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    int timer_fd = -1;
    int sig_fd = -1;
    int lock_fd = -1;
    char err[256];
    int rc = 1;

    if (!opt)
        return 1;
    const char *config_dir = opt->config_dir ? opt->config_dir : "conf";

    if (bms_config_load_dir(config_dir, &ctx.global, ctx.cfg,
                            BMS_MAX_PACKS, &ctx.pack_count, err,
                            sizeof(err)) < 0) {
        BMS_LOGE("Konfiguration '%s' fehlerhaft: %s", config_dir, err);
        return 1;
    }
    apply_overrides(&ctx.global, opt);
    if (bms_config_validate_global(&ctx.global, err, sizeof(err)) != BMS_OK) {
        BMS_LOGE("Konfiguration ungueltig: %s", err);
        return 1;
    }
    if (bms_mkdir_p(ctx.global.state_dir, 0750) != BMS_OK) {
        BMS_LOGE("Zustandsverzeichnis '%s' nicht anlegbar",
                 ctx.global.state_dir);
        return 1;
    }

    char lock_path[BMS_PATH_MAX * 2];
    if (opt->lock_file)
        bms_strlcpy(lock_path, opt->lock_file, sizeof(lock_path));
    else
        snprintf(lock_path, sizeof(lock_path), "%s/bmsd.lock",
                 ctx.global.state_dir);
    lock_fd = acquire_lock(lock_path);
    if (lock_fd < 0) {
        BMS_LOGE("bmsd laeuft bereits (Lock '%s')", lock_path);
        return 1;
    }

    if (opt->priority > 0) {
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = opt->priority;
        if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0)
            BMS_LOGW("SCHED_FIFO-Prioritaet %d nicht gesetzt: %s",
                     opt->priority, strerror(errno));
        if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
            BMS_LOGD("mlockall fehlgeschlagen: %s", strerror(errno));
    }

    if (opt->simulate) {
#if BMS_WITH_SIM
        char sim_err[128];
        ctx.sim = bms_sim_create(&ctx.global, ctx.cfg, ctx.pack_count, 1,
                                 sim_err, sizeof(sim_err));
        if (!ctx.sim) {
            BMS_LOGE("Simulation nicht startbar: %s", sim_err);
            goto out;
        }
        bms_sim_transport(ctx.sim, &ctx.transport);
        bms_sim_set_load(ctx.sim, opt->sim_load);
        if (opt->sim_profile)
            bms_sim_set_profile(ctx.sim, 1);
        bms_sim_set_fault(ctx.sim, (bms_sim_fault)opt->sim_fault);
        BMS_LOGI("Simulation aktiv (%u Packs, Mittellast %.1f A, Profil %s)",
                 ctx.pack_count, opt->sim_load,
                 opt->sim_profile ? "an" : "aus");
#else
        BMS_LOGE("Simulation ist in diesem Build nicht enthalten "
                 "(mit SIM=1 bauen)");
        goto out;
#endif
    } else {
        if (bms_hw_open(&ctx.hw, &ctx.global, ctx.cfg, ctx.pack_count, err,
                        sizeof(err)) != BMS_OK) {
            BMS_LOGE("Hardware-Initialisierung fehlgeschlagen: %s", err);
            goto out;
        }
        bms_hw_transport(ctx.hw, &ctx.transport);
    }

    if (bms_ipc_create(ctx.global.shm_name, &ctx.shm) != BMS_OK) {
        BMS_LOGE("Shared Memory '%s' nicht anlegbar", ctx.global.shm_name);
        goto out;
    }

    for (uint32_t i = 0; i < ctx.pack_count; i++) {
        bms_runtime_init(&ctx.rt[i]);
        /* Bei 125 ms Poll-Takt gibt es pro 250-ms-Block zwei Stände; dann
         * wird der Grenzstand 4k übersprungen. */
        ctx.rt[i].block_settle_guard = ctx.global.cycle_time_ms <= 125u;
        bms_soc_model_init(&ctx.soc[i], &ctx.cfg[i]);
        bms_strlcpy(ctx.pdo[i].name, ctx.cfg[i].name, BMS_NAME_MAX);
        ctx.pdo[i].id = i + 1;
        ctx.pdo[i].afe_state = BMS_AFE_PROBE;
        ctx.pdo[i].power_state = BMS_POWER_OFF;
        ctx.rt[i].mos_bits_written = 0xFFFFFFFFu;
        ctx.rt[i].balance_mask_written = 0xFFFFFFFFu;

        /* Ohne Balancerwiderstand oder ohne bekannte Leitungswerte bleibt
         * die Messung waehrend des Balancings um den Spannungsabfall zu
         * niedrig. */
        float max_line = 0.0f;
        for (uint32_t k = 0;
             k <= ctx.cfg[i].cell_count && k < BMS_CELL_NODES; k++)
            if (ctx.cfg[i].balancer_line_resistance_ohm[k] > max_line)
                max_line = ctx.cfg[i].balancer_line_resistance_ohm[k];
        if (ctx.cfg[i].balancer_start_voltage > 0.0f &&
            (ctx.cfg[i].balancer_resistance_ohm <= 0.0f || max_line <= 0.0f))
            BMS_LOGW("Pack %u: Balancing ohne Spannungskorrektur "
                     "(Balancer Resistor oder Leitungen = 0)",
                     i + 1);

        if (bms_state_read(ctx.global.state_dir, i, &ctx.persist[i], err,
                           sizeof(err)) == BMS_OK) {
            bms_pack_persist *p = &ctx.persist[i];
            if (!p->initialized ||
                !bms_double_valid(p->soc, -0.5, 100.5) ||
                !bms_double_valid(p->throughput_ah, 0.0, 1.0e12) ||
                !bms_double_valid(p->cycle_count, 0.0, 1.0e8) ||
                !bms_double_valid(p->full_timer_s, 0.0, 1.0e12) ||
                p->full_synced > 1u) {
                BMS_LOGW("Pack %u: Zustand unplausibel - wird neu initialisiert",
                         i + 1);
                memset(p, 0, sizeof(*p));
            } else {
                BMS_LOGI("Pack %u: Zustand geladen (SOC %.1f%%)", i + 1,
                         bms_soc_pack_soc(p));
            }
        }
        if (ctx.persist[i].initialized)
            update_from_persist(&ctx, i);
    }

    if (setup_timer(ctx.global.cycle_time_ms, &timer_fd) != BMS_OK) {
        BMS_LOGE("Timer konnte nicht angelegt werden");
        goto out;
    }
    if (setup_signalfd(&sig_fd) != BMS_OK) {
        BMS_LOGE("Signal-FD konnte nicht angelegt werden");
        goto out;
    }

    /* Erst nach dem Blockieren der Signale starten: Der Thread erbt die
     * Signalmaske. Sonst kann ein prozessgerichtetes SIGTERM im
     * Persistenz-Thread landen und den Daemon ungeordnet beenden. */
    if (persist_start(&ctx) != BMS_OK) {
        BMS_LOGE("Persistenz-Thread nicht startbar");
        goto out;
    }

    ctx.last_cycle_ms = bms_now_ms();
    ctx.last_persist_ms = ctx.last_cycle_ms;
    rc = 0; /* Ab hier ist nur noch ein Laufzeitfehler ein Fehler. */
    publish(&ctx, 1);
    BMS_LOGI("bmsd bereit: %u Packs, Zyklus %u ms, ShMem %s", ctx.pack_count,
             ctx.global.cycle_time_ms, ctx.global.shm_name);

    uint32_t runs = 0;
    while (!g_stop) {
        struct pollfd fds[2];
        fds[0].fd = timer_fd;
        fds[0].events = POLLIN;
        fds[1].fd = sig_fd;
        fds[1].events = POLLIN;

        int pr = poll(fds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            BMS_LOGE("poll fehlgeschlagen: %s", strerror(errno));
            rc = 1;
            break;
        }
        if (fds[1].revents & POLLIN) {
            struct signalfd_siginfo si;
            ssize_t n = read(sig_fd, &si, sizeof(si));
            if (n == (ssize_t)sizeof(si)) {
                if (si.ssi_signo == SIGHUP) {
                    BMS_LOGI("SIGHUP: Zustand sichern");
                    save_states(&ctx);
                    persist_flush(&ctx);
                    BMS_LOGI("SIGHUP: Zustand gesichert");
                } else {
                    BMS_LOGI("Signal %u: fahre herunter", si.ssi_signo);
                    g_stop = 1;
                    break;
                }
            }
        }
        if (!(fds[0].revents & POLLIN))
            continue;

        uint64_t expirations = 0;
        if (read(timer_fd, &expirations, sizeof(expirations)) !=
            (ssize_t)sizeof(expirations)) {
            BMS_LOGE("Timer-FD lesen fehlgeschlagen: %s", strerror(errno));
            rc = 1;
            break;
        }
        uint64_t now = bms_now_ms();
        if (expirations > 1) {
            if (ctx.cycle_overrun_since_ms == 0)
                ctx.cycle_overrun_since_ms = now;
            unsigned long long cycle_ms =
                (unsigned long long)(now - ctx.last_cycle_ms);
            unsigned long long backlog_ms =
                (unsigned long long)(now - ctx.cycle_overrun_since_ms);
            BMS_LOGW("Zyklus ueberzogen (%llu Timer-Auslaeufe, %llu ms, "
                     "Rueckstand %llu ms)",
                     (unsigned long long)expirations, cycle_ms, backlog_ms);
            if (cycle_ms >= BMS_CYCLE_STALL_TIMEOUT_MS ||
                backlog_ms >= BMS_CYCLE_STALL_TIMEOUT_MS) {
                BMS_LOGE("Zyklus haengt seit %llu ms - "
                         "Ausgaenge werden gesperrt", cycle_ms);
                emergency_off(&ctx, "Zyklusueberlauf");
                ctx.cycle_overrun_since_ms = 0;
            }
        } else {
            ctx.cycle_overrun_since_ms = 0;
        }

        float dt = (float)(now - ctx.last_cycle_ms) / 1000.0f;
        if (dt < 0.001f || dt > 10.0f)
            dt = (float)ctx.global.cycle_time_ms / 1000.0f;
        ctx.last_cycle_ms = now;

        run_cycle(&ctx, dt);

        runs++;
        if (ctx.fatal) {
            BMS_LOGE("bmsd beendet sich wegen Hardwarefehler");
            rc = 1;
            break;
        }
        if ((opt->cycles > 0 && (int)runs >= opt->cycles) || opt->run_once)
            break;
    }

    BMS_LOGI("bmsd wird beendet");

    for (uint32_t i = 0; i < ctx.pack_count; i++) {
        int sel_rc = select_pack(&ctx, i);
        if (sel_rc != BMS_OK) {
            BMS_LOGW("Pack %u: CS-Multiplexer nicht umschaltbar (%d) - "
                     "Ausgaenge bleiben ggf. eingeschaltet",
                     i + 1, sel_rc);
        } else if (bms_afe_safe(&ctx.transport, i) == BMS_ERR_IO) {
            BMS_LOGW("Pack %u: Safe-Kommando nicht sendbar - "
                     "Ausgaenge bleiben ggf. eingeschaltet", i + 1);
        }
        ctx.rt[i].mos_bits = 0;
        ctx.rt[i].power_state = BMS_POWER_OFF;
        ctx.rt[i].afe_state = BMS_AFE_DISABLED;
        bms_runtime_to_pdo(&ctx.rt[i], &ctx.pdo[i]);
        ctx.pdo[i].faults = ctx.rt[i].active_faults;
        ctx.pdo[i].latched_faults = ctx.rt[i].latched_faults;
    }
    publish(&ctx, 0);
    save_states(&ctx);
    persist_flush(&ctx);
    persist_shutdown(&ctx);

out:
    if (ctx.persist_started)
        persist_shutdown(&ctx);
    if (sig_fd >= 0)
        close(sig_fd);
    if (timer_fd >= 0)
        close(timer_fd);
    if (ctx.shm)
        bms_ipc_close(ctx.shm);
    if (ctx.hw)
        bms_hw_close(ctx.hw);
#if BMS_WITH_SIM
    if (ctx.sim)
        bms_sim_destroy(ctx.sim);
#endif
    if (lock_fd >= 0)
        close(lock_fd);
    return rc;
}
