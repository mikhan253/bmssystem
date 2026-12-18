#ifndef BMSMON_CHECKS_H
#define BMSMON_CHECKS_H

#include <stdint.h>

#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BMS_MON_INFO = 0,
    BMS_MON_WARNING,
    BMS_MON_ERROR
} bms_mon_severity;

typedef struct {
    bms_mon_severity severity;
    char key[48];
    char text[224];
} bms_mon_event;

#define BMS_MON_MAX_EVENTS 16

typedef struct {
    unsigned count;
    bms_mon_event events[BMS_MON_MAX_EVENTS];
} bms_mon_report;

typedef struct {
    uint32_t last_cycle;
    uint64_t last_cycle_ms;
    uint32_t previous_faults[BMS_MAX_PACKS];
    uint32_t previous_afe_state[BMS_MAX_PACKS];
    uint32_t previous_power_state[BMS_MAX_PACKS];
    uint32_t previous_spi_errors[BMS_MAX_PACKS];
    uint32_t previous_bus_valid;
    uint32_t previous_packs_with_faults;
    int have_previous;
} bms_monitor_state;

void bms_monitor_init(bms_monitor_state *state);
void bms_monitor_check(bms_monitor_state *state, const bms_snapshot *snapshot,
                       uint64_t now_ms, uint32_t stale_ms,
                       bms_mon_report *report);

#ifdef __cplusplus
}
#endif

#endif /* BMSMON_CHECKS_H */
