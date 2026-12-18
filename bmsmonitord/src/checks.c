#include "checks.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bms/common.h"
#include "bms/util.h"

static void add_event(bms_mon_report *report, bms_mon_severity severity,
                      const char *key, const char *fmt, ...)
{
    if (!report || report->count >= BMS_MON_MAX_EVENTS)
        return;
    bms_mon_event *ev = &report->events[report->count++];
    ev->severity = severity;
    bms_strlcpy(ev->key, key, sizeof(ev->key));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ev->text, sizeof(ev->text), fmt, ap);
    va_end(ap);
}

void bms_monitor_init(bms_monitor_state *state)
{
    if (state)
        memset(state, 0, sizeof(*state));
}

void bms_monitor_check(bms_monitor_state *state, const bms_snapshot *snapshot,
                       uint64_t now_ms, uint32_t stale_ms,
                       bms_mon_report *report)
{
    if (!state || !snapshot || !report)
        return;
    memset(report, 0, sizeof(*report));

    const bms_shm_header *hdr = &snapshot->hdr;
    uint32_t packs = hdr->pack_count;
    if (packs > BMS_MAX_PACKS)
        packs = BMS_MAX_PACKS;

    if (!hdr->alive) {
        add_event(report, BMS_MON_ERROR, "alive",
                  "bmsd meldet alive=0 (beendet oder startet)");
    } else if (hdr->cycle == state->last_cycle &&
               state->last_cycle_ms > 0) {
        if (now_ms - state->last_cycle_ms > stale_ms)
            add_event(report, BMS_MON_ERROR, "stale",
                      "keine neuen Daten seit %llu ms",
                      (unsigned long long)(now_ms - state->last_cycle_ms));
    }

    if (hdr->cycle != state->last_cycle || !state->have_previous) {
        state->last_cycle = hdr->cycle;
        state->last_cycle_ms = now_ms;
    }

    if (packs == 0) {
        add_event(report, BMS_MON_ERROR, "packs", "keine Packs im Shared Memory");
        return;
    }

    if (hdr->bus_voltage_valid != state->previous_bus_valid) {
        if (!hdr->bus_voltage_valid)
            add_event(report, BMS_MON_ERROR, "bus",
                      "Busspannung ungueltig - Verbindung gesperrt");
        else
            add_event(report, BMS_MON_INFO, "bus", "Busspannung wieder gueltig");
    }
    if (!hdr->bus_voltage_valid)
        add_event(report, BMS_MON_WARNING, "bus-invalid",
                  "Busspannung ungueltig (%.2f V)", hdr->bus_voltage);

    if (state->have_previous &&
        hdr->packs_with_faults != state->previous_packs_with_faults)
        add_event(report,
                  hdr->packs_with_faults ? BMS_MON_WARNING : BMS_MON_INFO,
                  "fault-count", "%u Pack(s) mit Fehlern",
                  hdr->packs_with_faults);

    for (uint32_t i = 0; i < packs; i++) {
        const bms_pack_pdo *p = &snapshot->packs[i];
        if (!p->id)
            continue;

        if (!state->have_previous && p->faults) {
            char names[192];
            bms_format_faults(p->faults, names, sizeof(names));
            add_event(report, BMS_MON_ERROR, "fault-initial",
                      "Pack %u: aktiver Fehler %s", p->id, names);
        }

        if (state->have_previous && p->faults != state->previous_faults[i]) {
            uint32_t added = p->faults & ~state->previous_faults[i];
            uint32_t cleared = state->previous_faults[i] & ~p->faults;
            if (added) {
                char names[192];
                bms_format_faults(added, names, sizeof(names));
                add_event(report, BMS_MON_ERROR, "fault-new",
                          "Pack %u: neuer Fehler %s", p->id, names);
            }
            if (cleared) {
                char names[192];
                bms_format_faults(cleared, names, sizeof(names));
                add_event(report, BMS_MON_INFO, "fault-clear",
                          "Pack %u: Fehler quittiert %s", p->id, names);
            }
        }

        if (state->have_previous &&
            p->afe_state != state->previous_afe_state[i]) {
            if (p->afe_state == BMS_AFE_FAULT)
                add_event(report, BMS_MON_ERROR, "afe-fault",
                          "Pack %u: AFE-Zustand FAULT (%s)", p->id,
                          bms_afe_state_name((bms_afe_state)p->afe_state));
            else
                add_event(report, BMS_MON_INFO, "afe-state",
                          "Pack %u: AFE-Zustand %s", p->id,
                          bms_afe_state_name((bms_afe_state)p->afe_state));
        }

        if (state->have_previous &&
            p->power_state != state->previous_power_state[i])
            add_event(report,
                      p->power_state == BMS_POWER_FAULT ? BMS_MON_ERROR
                                                        : BMS_MON_INFO,
                      "power-state", "Pack %u: Leistungsstufe %s", p->id,
                      bms_power_state_name((bms_power_state)p->power_state));

        if (state->have_previous &&
            p->spi_error_count > state->previous_spi_errors[i])
            add_event(report, BMS_MON_WARNING, "spi-errors",
                      "Pack %u: SPI-Fehler %u (gesamt %u)", p->id,
                      p->spi_consecutive_errors, p->spi_error_count);

        if (!p->valid) {
            if (p->afe_state == BMS_AFE_RUN)
                add_event(report, BMS_MON_WARNING, "invalid",
                          "Pack %u: keine gueltigen Messwerte", p->id);
        } else {
            uint32_t cells = 0;
            float vmin = 0.0f, vmax = 0.0f;
            for (uint32_t c = 0; c < BMS_CELLS_PER_PACK; c++) {
                float v = p->cell_voltage[c];
                if (!bms_float_valid(v, BMS_CELL_VOLTAGE_MIN_V,
                                     BMS_CELL_VOLTAGE_MAX_V)) {
                    add_event(report, BMS_MON_ERROR, "cell-invalid",
                              "Pack %u: Zelle %u unplausibel (%.3f V)",
                              p->id, c + 1, v);
                    continue;
                }
                if (cells == 0 || v < vmin)
                    vmin = v;
                if (cells == 0 || v > vmax)
                    vmax = v;
                cells++;
            }
            if (cells && vmax - vmin > 0.3f)
                add_event(report, BMS_MON_WARNING, "cell-spread",
                          "Pack %u: Zellspreizung %.0f mV", p->id,
                          (vmax - vmin) * 1000.0f);

            float tmin = 0.0f, tmax = 0.0f;
            int temps = 0;
            for (uint32_t t = 0; t < BMS_NTC_PER_PACK; t++) {
                float v = p->ntc_temperature[t];
                if (!bms_float_valid(v, BMS_NTC_TEMPERATURE_MIN_C,
                                     BMS_NTC_TEMPERATURE_MAX_C)) {
                    add_event(report, BMS_MON_ERROR, "temp-invalid",
                              "Pack %u: NTC %u unplausibel (%.1f °C)",
                              p->id, t + 1, v);
                    continue;
                }
                if (!temps || v < tmin)
                    tmin = v;
                if (!temps || v > tmax)
                    tmax = v;
                temps++;
            }
            if (temps && tmax - tmin > 10.0f)
                add_event(report, BMS_MON_WARNING, "temp-spread",
                          "Pack %u: Temperaturspreizung %.1f K", p->id,
                          tmax - tmin);

            if (p->current > p->available_charge_current + 5.0f ||
                p->current < p->available_discharge_current - 5.0f)
                add_event(report, BMS_MON_WARNING, "current-limit",
                          "Pack %u: Strom %.1f A ausserhalb der Limits "
                          "(%.1f / %.1f A)",
                          p->id, p->current, p->available_charge_current,
                          p->available_discharge_current);

            if (!bms_float_valid(p->soc, 0.0f, 100.0f))
                add_event(report, BMS_MON_ERROR, "soc",
                          "Pack %u: SOC unplausibel (%.1f%%)", p->id, p->soc);

            if (fabsf(p->pack_voltage - p->cell_sum_voltage) > 2.0f)
                add_event(report, BMS_MON_WARNING, "sum-mismatch",
                          "Pack %u: VBLK %.2f V vs. Zellsumme %.2f V", p->id,
                          p->pack_voltage, p->cell_sum_voltage);
        }

        state->previous_faults[i] = p->faults;
        state->previous_afe_state[i] = p->afe_state;
        state->previous_power_state[i] = p->power_state;
        state->previous_spi_errors[i] = p->spi_error_count;
    }

    state->previous_bus_valid = hdr->bus_voltage_valid;
    state->previous_packs_with_faults = hdr->packs_with_faults;
    state->have_previous = 1;
}
