#ifndef BMS_COMMAND_H
#define BMS_COMMAND_H

#include <stdint.h>

#include "bms/ipc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BMS_CMD_CHARGE = 0,
    BMS_CMD_DISCHARGE,
    BMS_CMD_CLEAR,
    BMS_CMD_RESTART
} bms_action;

typedef struct {
    bms_action action;
    uint32_t pack_index; /* 0-basiert, nur gültig wenn all_packs == 0 */
    int all_packs;
    int enable;
} bms_command;

/**
 * Parst eine textuelle Aktion ("charge", "discharge", "clear", "restart")
 * und eine Packangabe ("all", "3", "Pack 3 - ..."). `pack_count` ist die
 * Anzahl der vorhandenen Strings.
 */
int bms_command_parse(const char *action, int enable, const char *pack,
                      uint32_t pack_count, bms_command *out);

/**
 * Führt einen Befehl aus und wartet auf die Bestätigung durch bmsd.
 * Rückgabe: Anzahl der angesprochenen Packs oder negativer Fehlercode.
 */
int bms_command_execute(bms_shm *shm, const bms_command *command,
                        int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* BMS_COMMAND_H */
