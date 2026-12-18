#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bms/calib.h"
#include "bms/command.h"
#include "bms/common.h"
#include "bms/config.h"
#include "bms/ipc.h"
#include "bms/model.h"
#include "bms/util.h"

static volatile sig_atomic_t g_stop;

/* --interval pruefen: 0 wuerde beim Warten/ Schlafen einen Busy-Loop
 * ergeben, negative Werte kipperen im uint32_t. */
static int parse_interval(const char *text, uint32_t *out)
{
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 10 || value > 60000)
        return -1;
    *out = (uint32_t)value;
    return 0;
}

static int g_color;
static int g_json;

#define CLR_RESET "\x1b[0m"
#define CLR_BOLD "\x1b[1m"
#define CLR_DIM "\x1b[2m"
#define CLR_RED "\x1b[31m"
#define CLR_GREEN "\x1b[32m"
#define CLR_YELLOW "\x1b[33m"

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static const char *col(const char *code)
{
    return g_color ? code : "";
}

static void usage(FILE *out)
{
    fprintf(out,
            "bmscli - Terminalanzeige und Steuerung des BMS\n\n"
            "Aufruf: bmscli [Optionen] <Befehl> [Argumente]\n\n"
            "Optionen:\n"
            "  -s, --shm NAME       Shared-Memory-Name (Standard: /bmsd_v1)\n"
            "  -c, --config DIR     global.bin für Default-ShMem lesen\n"
            "      --json           JSON statt Text ausgeben\n"
            "      --no-color       keine Farben\n"
            "  -h, --help           diese Hilfe\n\n"
            "Befehle:\n"
            "  status [--watch] [--interval MS]   alle Daten anzeigen\n"
            "  listen [--interval MS]             neue Zyklen fortlaufend anzeigen\n"
            "  charge on|off (--pack N | --all)   Lade-MOSFET freigeben\n"
            "  discharge on|off (--pack N|--all)  Entlade-MOSFET freigeben\n"
            "  clear (--pack N|--all)             Fehler quittieren\n"
            "  restart (--pack N|--all)           AFE neu initialisieren\n"
            "  calib [--pack N] [--samples N]    Strommessung dreipunkt-kalibrieren\n"
            "        [--interval MS]               (AN2022-06)\n\n"
            "Beispiele:\n"
            "  bmscli status\n"
            "  bmscli status --watch\n"
            "  bmscli charge on --pack 2\n"
            "  bmscli discharge off --all\n"
            "  bmscli clear --all\n"
            "  bmscli calib --pack 1\n");
}

static void json_string(const char *s)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':
            fputs("\\\"", stdout);
            break;
        case '\\':
            fputs("\\\\", stdout);
            break;
        case '\n':
            fputs("\\n", stdout);
            break;
        case '\r':
            fputs("\\r", stdout);
            break;
        case '\t':
            fputs("\\t", stdout);
            break;
        default:
            if (*p < 0x20)
                printf("\\u%04x", *p);
            else
                putchar(*p);
            break;
        }
    }
    putchar('"');
}

static void json_bits(uint32_t mask, const char *const *names)
{
    putchar('[');
    int first = 1;
    for (unsigned bit = 0; bit < 32; bit++) {
        if (!(mask & (1u << bit)))
            continue;
        if (!first)
            putchar(',');
        first = 0;
        json_string(names ? names[bit] : "?");
    }
    putchar(']');
}

static const char *fault_name_arr[32];
static const char *warn_name_arr[32];

static void init_names(void)
{
    for (unsigned i = 0; i < 32; i++) {
        fault_name_arr[i] = bms_fault_name(i);
        warn_name_arr[i] = bms_warning_name(i);
    }
}

/* Auslastung des dynamischen Stromlimits in Prozent. Rueckgabe 0, wenn kein
 * Limit bekannt ist. Fliesst Strom in die Gegenrichtung, sind es 0 %. */
static int utilization_pct(float current, float limit, float *out)
{
    if (!out || !isfinite(current) || !isfinite(limit) || limit == 0.0f)
        return 0;
    if (current * limit <= 0.0f) {
        *out = 0.0f;
        return 1;
    }
    *out = fabsf(current) / fabsf(limit) * 100.0f;
    return 1;
}

static const char *util_column(char *buf, size_t len, int valid, float pct)
{
    if (!valid)
        snprintf(buf, len, "    -");
    else
        snprintf(buf, len, "%.1f", pct);
    return buf;
}

static void print_json_pack(const bms_pack_pdo *p)
{
    printf("{\"id\":%u,\"name\":", p->id);
    json_string(p->name);
    printf(",\"valid\":%s,\"afe_state\":%u,\"afe\":", p->valid ? "true" : "false",
           p->afe_state);
    json_string(bms_afe_state_name((bms_afe_state)p->afe_state));
    printf(",\"power_state\":%u,\"power\":", p->power_state);
    json_string(bms_power_state_name((bms_power_state)p->power_state));
    printf(",\"faults\":%u,\"fault_list\":", p->faults);
    json_bits(p->faults, fault_name_arr);
    printf(",\"warnings\":%u,\"warn_list\":", p->warnings);
    json_bits(p->warnings, warn_name_arr);
    printf(",\"charge_req\":%u,\"discharge_req\":%u,\"mos\":%u",
           p->charge_requested, p->discharge_requested, p->mosfet_status);
    printf(",\"balancing\":%u,\"spi_errors\":%u,\"diag_result\":%u",
           p->balancing_mask, p->spi_error_count, p->diag_result);
    printf(",\"alert_line\":%u,\"hw_flags\":%u,\"hw_state\":%u",
           p->hw_alert_line, p->hw_alert_flags, p->hw_alert_state);
    printf(",\"voltage\":%.4f,\"current\":%.4f,\"fast_current\":%.4f",
           p->pack_voltage, p->current, p->fast_current);
    printf(",\"cell_sum\":%.4f,\"die_temp\":%.2f",
           p->cell_sum_voltage, p->die_temperature);
    printf(",\"soc\":%.2f,\"cycles\":%.2f", p->soc, p->cycle_count);
    printf(",\"total_capacity_ah\":%.2f,\"available_capacity_ah\":%.2f",
           p->total_capacity_ah, p->available_capacity_ah);
    printf(",\"available_charge_current\":%.2f,"
           "\"available_discharge_current\":%.2f,\"precharge_i2t\":%.3f",
           p->available_charge_current, p->available_discharge_current,
           p->precharge_i2t);
    float charge_util = 0.0f;
    float discharge_util = 0.0f;
    int has_charge =
        utilization_pct(p->current, p->available_charge_current, &charge_util);
    int has_discharge = utilization_pct(p->current,
                                        p->available_discharge_current,
                                        &discharge_util);
    printf(",\"charge_util\":");
    if (has_charge)
        printf("%.2f", charge_util);
    else
        printf("null");
    printf(",\"discharge_util\":");
    if (has_discharge)
        printf("%.2f", discharge_util);
    else
        printf("null");
    printf(",\"cells\":[");
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        printf("%s%.4f", i ? "," : "", p->cell_voltage[i]);
    printf("],\"temps\":[");
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        printf("%s%.2f", i ? "," : "", p->ntc_temperature[i]);
    printf("]}\n");
}

static void print_json(const bms_snapshot *snap)
{
    printf("{\"cycle\":%u,\"ts\":%u,\"alive\":%s,\"bus_voltage\":%.4f,"
           "\"bus_valid\":%s,\"pack_count\":%u,\"total_current\":%.3f,"
           "\"total_current_valid\":%s,"
           "\"total_soc\":%.2f,\"total_voltage\":%.3f,"
           "\"total_power\":%.2f,\"packs_with_faults\":%u,",
           snap->hdr.cycle, snap->hdr.timestamp_s,
           snap->hdr.alive ? "true" : "false", snap->hdr.bus_voltage,
           snap->hdr.bus_voltage_valid ? "true" : "false",
           snap->hdr.pack_count, snap->hdr.total_current,
           snap->hdr.total_current_valid ? "true" : "false",
           snap->hdr.total_soc, snap->hdr.total_voltage,
           snap->hdr.total_power_w, snap->hdr.packs_with_faults);
    float total_util = 0.0f;
    int has_total_util = utilization_pct(
        snap->hdr.total_current, -snap->hdr.total_discharge_limit_a,
        &total_util);
    float total_discharge = snap->hdr.total_current < 0.0f
                                ? -snap->hdr.total_current
                                : 0.0f;
    printf("\"total_discharge_limit\":%.2f,"
           "\"total_discharge_current\":%.3f,"
           "\"total_discharge_util\":",
           snap->hdr.total_discharge_limit_a, total_discharge);
    if (has_total_util)
        printf("%.2f", total_util);
    else
        printf("null");
    printf(",\"total_discharge_tripped\":%s,\"packs\":[",
           snap->hdr.total_discharge_tripped ? "true" : "false");
    uint32_t packs = snap->hdr.pack_count;
    if (packs > BMS_MAX_PACKS)
        packs = BMS_MAX_PACKS;
    for (uint32_t i = 0; i < packs; i++) {
        if (i)
            putchar(',');
        print_json_pack(&snap->packs[i]);
    }
    printf("]}\n");
}

static const char *mos_state(uint32_t bits, uint32_t mask)
{
    return (bits & mask) ? "EIN" : "aus";
}

static void print_pack_text(const bms_pack_pdo *p)
{
    char faults[192], warns[192];
    bms_format_faults(p->faults, faults, sizeof(faults));
    bms_format_warnings(p->warnings, warns, sizeof(warns));

    printf("\n%sPack %u - %s%s  (AFE %s / Leistung %s / %s)\n", col(CLR_BOLD),
           p->id, p->name, col(CLR_RESET),
           bms_afe_state_name((bms_afe_state)p->afe_state),
           bms_power_state_name((bms_power_state)p->power_state),
           p->valid ? "gueltig" : "KEINE MESSWERTE");

    printf("  Spannung   %8.3f V   Strom %9.2f A   Leistung %9.0f W\n",
           p->pack_voltage, p->current, p->pack_voltage * p->current);
    printf("  SOC        %7.1f %%   Zyklen %.2f\n", p->soc,
           p->cycle_count);
    printf("  Kapazitaet %7.1f Ah  verfuegbar %7.1f Ah\n",
           p->total_capacity_ah, p->available_capacity_ah);
    float charge_util = 0.0f;
    float discharge_util = 0.0f;
    int has_charge =
        utilization_pct(p->current, p->available_charge_current, &charge_util);
    int has_discharge = utilization_pct(p->current,
                                        p->available_discharge_current,
                                        &discharge_util);
    char charge_text[8], discharge_text[8];
    printf("  Grenzen    laden %7.1f A (%5s %%)   entladen %8.1f A (%5s %%)\n",
           p->available_charge_current,
           util_column(charge_text, sizeof(charge_text), has_charge,
                       charge_util),
           p->available_discharge_current,
           util_column(discharge_text, sizeof(discharge_text), has_discharge,
                       discharge_util));
    printf("  MOSFET     Laden %s   Entladen %s   Vorladen %s\n",
           mos_state(p->mosfet_status, BMS_MOS_CHG),
           mos_state(p->mosfet_status, BMS_MOS_DSG),
           mos_state(p->mosfet_status, BMS_MOS_PRE));
    printf("  Wunsch     Laden %s   Entladen %s\n",
           p->charge_requested ? "EIN" : "aus",
           p->discharge_requested ? "EIN" : "aus");
    printf("  Balancing  %s%s%s\n",
           p->balancing_mask ? col(CLR_GREEN) : "",
           p->balancing_mask ? "aktiv" : "aus", col(CLR_RESET));
    if (p->balancing_mask) {
        printf("             Zellen:");
        for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
            if (p->balancing_mask & (1u << i))
                printf(" C%u", i + 1);
        printf("\n");
    }

    if (p->faults)
        printf("  %sFehler     %s%s\n", col(CLR_RED), faults, col(CLR_RESET));
    else
        printf("  Fehler     -\n");
    if (p->warnings)
        printf("  %sWarnungen  %s%s\n", col(CLR_YELLOW), warns, col(CLR_RESET));

    printf("  Zellen [V]:");
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        printf(" %u:%.3f", i + 1, p->cell_voltage[i]);
    printf("\n");
    float vmin = bms_min_array(p->cell_voltage, BMS_CELLS_PER_PACK);
    float vmax = bms_max_array(p->cell_voltage, BMS_CELLS_PER_PACK);
    printf("  Delta      %6.1f mV\n", (vmax - vmin) * 1000.0f);
    printf("  NTC [C]:");
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        printf(" T%u:%.1f", i + 1, p->ntc_temperature[i]);
    printf("   Die:%.1f\n", p->die_temperature);
    printf("  AFE        SPI-Fehler %u (%u in Folge)   Diagnose %u   "
           "Vorlade-I2t %.3f\n",
           p->spi_error_count, p->spi_consecutive_errors, p->diag_result,
           p->precharge_i2t);
    printf("  Rohstatus  HW=0x%08X Flags=0x%08X Status=0x%08X "
           "Balancer=0x%04X/%u\n",
           p->hw_status, p->hw_alert_flags, p->hw_alert_state,
           p->hw_balancer_status, p->hw_balancer_timer);
    printf("  ALERT      %s\n",
           p->hw_alert_line ? "low (Alarm)" : "high (kein Alarm)");
}

static void print_status(const bms_snapshot *snap)
{
    if (g_json) {
        print_json(snap);
        return;
    }
    printf("%sBMS%s  Zyklus %u   Bus %s%.2f V%s   Packs %u\n", col(CLR_BOLD),
           col(CLR_RESET), snap->hdr.cycle,
           snap->hdr.bus_voltage_valid ? col(CLR_GREEN) : col(CLR_RED),
           snap->hdr.bus_voltage,
           snap->hdr.bus_voltage_valid ? col(CLR_RESET) : " (ungueltig)",
           snap->hdr.pack_count);
    printf("  Summe: Strom %8.2f A%s   Leistung %8.0f W   "
           "SOC %5.1f %%   Packs mit Fehler: %u\n",
           snap->hdr.total_current,
           snap->hdr.total_current_valid ? "" : " (unbekannt)",
           snap->hdr.total_power_w, snap->hdr.total_soc,
           snap->hdr.packs_with_faults);
    float total_util = 0.0f;
    int has_total_util = utilization_pct(
        snap->hdr.total_current, -snap->hdr.total_discharge_limit_a,
        &total_util);
    float total_discharge = snap->hdr.total_current < 0.0f
                                ? -snap->hdr.total_current
                                : 0.0f;
    if (snap->hdr.total_discharge_limit_a > 0.0f) {
        char total_text[8];
        printf("  Gesamt: Entladelimit %6.1f A   aktuell %6.1f A (%5s %%)%s\n",
               snap->hdr.total_discharge_limit_a, total_discharge,
               util_column(total_text, sizeof(total_text), has_total_util,
                           total_util),
               snap->hdr.total_discharge_tripped ? "  [ausgeloest]" : "");
    } else {
        printf("  Gesamt: Entladelimit aus       aktuell %6.1f A\n",
               total_discharge);
    }

    printf("\n  %s%-3s %-20s %-9s %-10s %8s %9s %6s %5s %5s %s%s\n",
           col(CLR_DIM), "ID", "Name", "AFE", "Leistung", "V", "A", "SOC",
           "%L", "%E", "Fehler", col(CLR_RESET));
    uint32_t packs = snap->hdr.pack_count;
    if (packs > BMS_MAX_PACKS)
        packs = BMS_MAX_PACKS;
    for (uint32_t i = 0; i < packs; i++) {
        const bms_pack_pdo *p = &snap->packs[i];
        char faults[64];
        bms_format_faults(p->faults, faults, sizeof(faults));
        float charge_util = 0.0f;
        float discharge_util = 0.0f;
        int has_charge = utilization_pct(p->current, p->available_charge_current,
                                         &charge_util);
        int has_discharge = utilization_pct(
            p->current, p->available_discharge_current, &discharge_util);
        char charge_text[8], discharge_text[8];
        printf("  %-3u %-20s %-9s %-10s %8.3f %9.2f %6.1f %5s %5s %s%s%s\n",
               p->id, p->name,
               bms_afe_state_name((bms_afe_state)p->afe_state),
               bms_power_state_name((bms_power_state)p->power_state),
               p->pack_voltage, p->current, p->soc,
               util_column(charge_text, sizeof(charge_text), has_charge,
                           charge_util),
               util_column(discharge_text, sizeof(discharge_text),
                           has_discharge, discharge_util),
               p->faults ? col(CLR_RED) : "", faults, col(CLR_RESET));
    }

    for (uint32_t i = 0; i < packs; i++)
        print_pack_text(&snap->packs[i]);
}

static int command_mode(bms_shm *shm, const char *action, const char *enable_text,
                        const char *pack_text, int all_packs)
{
    if (!pack_text && !all_packs) {
        fprintf(stderr, "Bitte --pack N oder --all angeben\n");
        return 2;
    }
    int enable = 0;
    if (enable_text) {
        if (strcmp(enable_text, "on") == 0 || strcmp(enable_text, "ein") == 0 ||
            strcmp(enable_text, "1") == 0)
            enable = 1;
        else if (strcmp(enable_text, "off") == 0 ||
                 strcmp(enable_text, "aus") == 0 ||
                 strcmp(enable_text, "0") == 0)
            enable = 0;
        else {
            fprintf(stderr, "Ungueltiger Zustand '%s' (on/off)\n", enable_text);
            return 2;
        }
    }

    uint32_t count = bms_ipc_pack_count(shm);
    bms_command cmd;
    if (bms_command_parse(action, enable, all_packs ? "all" : pack_text, count,
                          &cmd) != BMS_OK) {
        fprintf(stderr, "Ungueltiger Befehl oder Pack\n");
        return 2;
    }

    int affected = bms_command_execute(shm, &cmd, 2000);
    if (affected < 0) {
        fprintf(stderr, "Befehl fehlgeschlagen (%d)\n", affected);
        return 3;
    }
    printf("%s: %d Pack(s) bestaetigt\n", action, affected);
    return 0;
}

/* Mittelt mehrere Zyklen des unkalibrierten Strommesswerts. */
static int calib_sample(const bms_shm *shm, uint32_t pack, int samples,
                        uint32_t interval_ms, float *cadc, float *vadc)
{
    double sum_c = 0.0;
    double sum_v = 0.0;
    int got = 0;
    for (int n = 0; n < samples && !g_stop; n++) {
        bms_snapshot snap;
        if (bms_snapshot_read(shm, &snap) == BMS_OK &&
            pack < snap.hdr.pack_count) {
            sum_c += snap.packs[pack].current_raw;
            sum_v += snap.packs[pack].fast_current_raw;
            got++;
        }
        if (n + 1 < samples)
            bms_sleep_ms(interval_ms ? interval_ms : 100u);
    }
    if (got == 0)
        return -1;
    *cadc = (float)(sum_c / (double)got);
    *vadc = (float)(sum_v / (double)got);
    return 0;
}

/* Rueckgabe: 1 = Punkt aufgenommen, 0 = fertig, -1 = Eingabefehler. */
static int calib_prompt(double *ref)
{
    char line[64];
    printf("Referenzstrom in A (leer = 0, q = fertig): ");
    fflush(stdout);
    if (!fgets(line, sizeof(line), stdin))
        return 0;

    char *p = line;
    while (*p == ' ' || *p == '\t')
        p++;
    size_t len = strlen(p);
    while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r' ||
                       p[len - 1] == ' ' || p[len - 1] == '\t'))
        p[--len] = '\0';
    if (len == 0) {
        *ref = 0.0;
        return 1;
    }
    if (p[0] == 'q' || p[0] == 'Q')
        return 0;

    char *end = NULL;
    double value = strtod(p, &end);
    if (end == p) {
        printf("Ungueltige Eingabe.\n");
        return -1;
    }
    *ref = value;
    return 1;
}

static int calib_mode(bms_shm *shm, uint32_t pack, int samples,
                      uint32_t interval_ms)
{
    bms_snapshot snap;
    if (bms_snapshot_read(shm, &snap) != BMS_OK) {
        fprintf(stderr, "Kein konsistenter Snapshot\n");
        return 1;
    }
    if (pack >= snap.hdr.pack_count) {
        fprintf(stderr, "Pack %u gibt es nicht (1..%u)\n", pack + 1,
                snap.hdr.pack_count);
        return 2;
    }
    if (!snap.packs[pack].valid)
        fprintf(stderr,
                "Warnung: Pack %u liefert derzeit keine gueltigen Messwerte\n",
                pack + 1);

    printf("=== Stromkalibrierung Pack %u (%s) ===\n", pack + 1,
           snap.packs[pack].name);
    printf("Drei Punkte anfahren (z. B. -100 mV, 0 mV und +100 mV am Shunt),\n");
    printf("jeweils den Referenzstrom eines kalibrierten Messgeraets eingeben.\n\n");

    bms_calib_point cadc[BMS_CALIB_RECOMMENDED_POINTS];
    bms_calib_point vadc[BMS_CALIB_RECOMMENDED_POINTS];
    size_t count = 0;
    while (count < BMS_CALIB_RECOMMENDED_POINTS && !g_stop) {
        double ref = 0.0;
        int rc = calib_prompt(&ref);
        if (rc == 0)
            break;
        if (rc < 0)
            continue;

        printf("  Punkt %u: Referenz %.3f A, messe %d Werte ... ",
               (unsigned)(count + 1), ref, samples);
        fflush(stdout);
        float c = 0.0f;
        float v = 0.0f;
        if (calib_sample(shm, pack, samples, interval_ms, &c, &v) != 0) {
            printf("keine Daten\n");
            continue;
        }
        printf("CADC %.3f A, VADC %.3f A\n", c, v);
        cadc[count].raw = c;
        cadc[count].ref = ref;
        vadc[count].raw = v;
        vadc[count].ref = ref;
        count++;
    }

    if (count < BMS_CALIB_MIN_POINTS) {
        fprintf(stderr, "Mindestens %d Punkte sind noetig.\n",
                BMS_CALIB_MIN_POINTS);
        return 1;
    }

    double cg = 0.0, co = 0.0, cw = 0.0;
    double vg = 0.0, vo = 0.0, vw = 0.0;
    int rc = bms_calib_fit(cadc, count, &cg, &co, &cw);
    if (rc == BMS_OK)
        rc = bms_calib_fit(vadc, count, &vg, &vo, &vw);
    if (rc != BMS_OK) {
        fprintf(stderr,
                "Ausgleichsgerade nicht berechenbar (%d): liegen die Punkte "
                "weit genug auseinander?\n", rc);
        return 1;
    }

    printf("\nCADC: gain=%.6f offset=%.4f A (max. Abweichung %.3f A)\n", cg,
           co, cw);
    printf("VADC: gain=%.6f offset=%.4f A (max. Abweichung %.3f A)\n", vg,
           vo, vw);
    printf("\nIn die Konfiguration unter \"packs[%u].Calibration\" "
           "uebernehmen:\n",
           pack);
    printf("{\n"
           "  \"Calibration\": {\n"
           "    \"current_gain\": %.6f,\n"
           "    \"current_offset\": %.6f,\n"
           "    \"fast_current_gain\": %.6f,\n"
           "    \"fast_current_offset\": %.6f\n"
           "  }\n"
           "}\n",
           cg, co, vg, vo);
    printf("\nDanach: make config und bmsd neu starten.\n");
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option long_opts[] = {
        {"shm", required_argument, NULL, 's'},
        {"config", required_argument, NULL, 'c'},
        {"json", no_argument, NULL, 'j'},
        {"no-color", no_argument, NULL, 1000},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };

    const char *shm_name = "/bmsd_v1";
    char shm_buf[BMS_SHM_NAME_MAX];
    int shm_given = 0;
    const char *config_dir = NULL;
    int no_color = 0;

    int c;
    while ((c = getopt_long(argc, argv, "+s:c:jh", long_opts, NULL)) != -1) {
        switch (c) {
        case 's':
            shm_name = optarg;
            shm_given = 1;
            break;
        case 'c':
            config_dir = optarg;
            break;
        case 'j':
            g_json = 1;
            break;
        case 1000:
            no_color = 1;
            break;
        case 'h':
            usage(stdout);
            return 0;
        default:
            usage(stderr);
            return 2;
        }
    }

    if (!shm_given && config_dir) {
        bms_global_config global;
        char err[128];
        if (bms_config_read_global(config_dir, &global, err, sizeof(err)) ==
            BMS_OK) {
            bms_strlcpy(shm_buf, global.shm_name, sizeof(shm_buf));
            shm_name = shm_buf;
        }
    }

    g_color = !no_color && isatty(STDOUT_FILENO) && getenv("NO_COLOR") == NULL;
    init_names();

    if (optind >= argc) {
        usage(stderr);
        return 2;
    }
    const char *action = argv[optind++];

    const char *pack_text = NULL;
    int all_packs = 0;
    int watch = 0;
    uint32_t interval_ms = 1000;
    int samples = 20;
    const char *enable_text = NULL;
    for (int i = optind; i < argc; i++) {
        if (strcmp(argv[i], "--pack") == 0 && i + 1 < argc)
            pack_text = argv[++i];
        else if (strncmp(argv[i], "--pack=", 7) == 0)
            pack_text = argv[i] + 7;
        else if (strcmp(argv[i], "--all") == 0)
            all_packs = 1;
        else if (strcmp(argv[i], "--watch") == 0)
            watch = 1;
        else if (strcmp(argv[i], "--json") == 0)
            g_json = 1;
        else if (strcmp(argv[i], "--no-color") == 0)
            g_color = 0;
        else if (strcmp(argv[i], "--interval") == 0 && i + 1 < argc) {
            if (parse_interval(argv[++i], &interval_ms) != 0) {
                fprintf(stderr, "--interval erwartet 10..60000 ms: %s\n",
                        argv[i]);
                return 2;
            }
        } else if (strncmp(argv[i], "--interval=", 11) == 0) {
            if (parse_interval(argv[i] + 11, &interval_ms) != 0) {
                fprintf(stderr, "--interval erwartet 10..60000 ms: %s\n",
                        argv[i] + 11);
                return 2;
            }
        } else if (strcmp(argv[i], "--samples") == 0 && i + 1 < argc)
            samples = (int)strtol(argv[++i], NULL, 10);
        else if (strncmp(argv[i], "--samples=", 10) == 0)
            samples = (int)strtol(argv[i] + 10, NULL, 10);
        else
            enable_text = argv[i];
    }

    if (samples < 1)
        samples = 1;
    if (samples > 1000)
        samples = 1000;

    int is_command = strcmp(action, "charge") == 0 ||
                     strcmp(action, "laden") == 0 ||
                     strcmp(action, "discharge") == 0 ||
                     strcmp(action, "entladen") == 0 ||
                     strcmp(action, "clear") == 0 ||
                     strcmp(action, "restart") == 0;
    if (!is_command && strcmp(action, "status") != 0 &&
        strcmp(action, "packs") != 0 && strcmp(action, "listen") != 0 &&
        strcmp(action, "calib") != 0) {
        fprintf(stderr, "Unbekannter Befehl: %s\n", action);
        usage(stderr);
        return 2;
    }

    int writable = is_command;
    if (is_command) {
        if (strcmp(action, "charge") == 0 || strcmp(action, "laden") == 0) {
            if (!enable_text) {
                fprintf(stderr, "charge braucht on|off\n");
                return 2;
            }
            action = "charge";
        } else if (strcmp(action, "discharge") == 0 ||
                   strcmp(action, "entladen") == 0) {
            if (!enable_text) {
                fprintf(stderr, "discharge braucht on|off\n");
                return 2;
            }
            action = "discharge";
        } else {
            enable_text = NULL;
        }
    }

    bms_shm *shm = NULL;
    int rc = bms_ipc_open(shm_name, writable, &shm);
    if (rc != BMS_OK) {
        fprintf(stderr, "bmsd nicht erreichbar (ShMem %s, Fehler %d)\n",
                shm_name, rc);
        return 1;
    }

    if (is_command) {
        int result = command_mode(shm, action, enable_text, pack_text, all_packs);
        bms_ipc_close(shm);
        return result;
    }

    if (strcmp(action, "calib") == 0) {
        uint32_t pack_index = 0;
        if (pack_text) {
            char *end = NULL;
            unsigned long value = strtoul(pack_text, &end, 10);
            if (end == pack_text || value == 0) {
                fprintf(stderr, "Ungueltige Pack-Nummer '%s'\n", pack_text);
                bms_ipc_close(shm);
                return 2;
            }
            pack_index = (uint32_t)(value - 1u);
        }
        int result = calib_mode(shm, pack_index, samples, interval_ms);
        bms_ipc_close(shm);
        return result;
    }

    if (strcmp(action, "listen") == 0) {
        uint32_t last = 0;
        while (!g_stop) {
            uint32_t now = 0;
            int wr = bms_ipc_wait(shm, last, (int)interval_ms, &now);
            if (wr < 0)
                break;
            last = now;
            if (wr == 1)
                continue;
            bms_snapshot snap;
            if (bms_snapshot_read(shm, &snap) != BMS_OK)
                continue;
            if (g_json) {
                print_json(&snap);
            } else {
                printf("Zyklus %u  Bus %.2f V  Strom %.1f A  SOC %.1f %%  "
                       "Fehlerpacks %u\n",
                       snap.hdr.cycle, snap.hdr.bus_voltage,
                       snap.hdr.total_current, snap.hdr.total_soc,
                       snap.hdr.packs_with_faults);
                fflush(stdout);
            }
        }
        bms_ipc_close(shm);
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    do {
        bms_snapshot snap;
        if (bms_snapshot_read(shm, &snap) != BMS_OK) {
            fprintf(stderr, "Kein konsistenter Snapshot\n");
            bms_ipc_close(shm);
            return 1;
        }
        if (watch && !g_json) {
            printf("\x1b[2J\x1b[H");
        }
        print_status(&snap);
        fflush(stdout);
        if (!watch)
            break;
        bms_sleep_ms(interval_ms);
    } while (!g_stop);

    bms_ipc_close(shm);
    return 0;
}
