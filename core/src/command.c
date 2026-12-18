#include "bms/command.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bms/util.h"

static int parse_action(const char *text, bms_action *out)
{
    if (!text)
        return BMS_ERR_ARG;
    if (strcasecmp(text, "charge") == 0 || strcasecmp(text, "laden") == 0)
        *out = BMS_CMD_CHARGE;
    else if (strcasecmp(text, "discharge") == 0 ||
             strcasecmp(text, "entladen") == 0)
        *out = BMS_CMD_DISCHARGE;
    else if (strcasecmp(text, "clear") == 0 ||
             strcasecmp(text, "clear_errors") == 0 ||
             strcasecmp(text, "quittieren") == 0)
        *out = BMS_CMD_CLEAR;
    else if (strcasecmp(text, "restart") == 0 || strcasecmp(text, "reset") == 0)
        *out = BMS_CMD_RESTART;
    else
        return BMS_ERR_ARG;
    return BMS_OK;
}

int bms_command_parse(const char *action, int enable, const char *pack,
                      uint32_t pack_count, bms_command *out)
{
    if (!action || !out || pack_count == 0)
        return BMS_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (parse_action(action, &out->action) != BMS_OK)
        return BMS_ERR_ARG;
    out->enable = enable ? 1 : 0;

    if (!pack || strcasecmp(pack, "all") == 0 || strcmp(pack, "*") == 0) {
        if (!pack)
            return BMS_ERR_ARG;
        out->all_packs = 1;
        out->pack_index = 0;
        return BMS_OK;
    }

    /* "Pack 3 - Name", "#3" oder "3" akzeptieren. */
    const char *p = pack;
    if (strncasecmp(p, "pack", 4) == 0)
        p += 4;
    while (*p && !isdigit((unsigned char)*p))
        p++;
    if (!isdigit((unsigned char)*p))
        return BMS_ERR_ARG;

    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(p, &end, 10);
    if (errno != 0 || end == p || value == 0 || value > pack_count)
        return BMS_ERR_ARG;

    out->pack_index = (uint32_t)(value - 1);
    return BMS_OK;
}

static int submit_one(bms_shm *shm, uint32_t pack, const bms_command *cmd,
                      int timeout_ms)
{
    bms_cmd_token token;
    int rc;

    switch (cmd->action) {
    case BMS_CMD_CHARGE:
        rc = bms_cmd_submit(shm, pack, 1, cmd->enable, 0, 0, 0, 0, &token);
        break;
    case BMS_CMD_DISCHARGE:
        rc = bms_cmd_submit(shm, pack, 0, 0, 1, cmd->enable, 0, 0, &token);
        break;
    case BMS_CMD_CLEAR:
        rc = bms_cmd_submit(shm, pack, 0, 0, 0, 0, 1, 0, &token);
        break;
    case BMS_CMD_RESTART:
        rc = bms_cmd_submit(shm, pack, 0, 0, 0, 0, 0, 1, &token);
        break;
    default:
        return BMS_ERR_ARG;
    }
    if (rc != BMS_OK)
        return rc;

    if (timeout_ms <= 0)
        return BMS_OK;

    rc = bms_cmd_wait_ack(shm, pack, token.seq, timeout_ms);
    if (rc != BMS_OK)
        return rc;

    if (cmd->action == BMS_CMD_CLEAR && token.clear_request)
        rc = bms_cmd_wait_clear(shm, pack, token.clear_request, timeout_ms);
    else if (cmd->action == BMS_CMD_RESTART && token.restart_request)
        rc = bms_cmd_wait_restart(shm, pack, token.restart_request, timeout_ms);
    return rc;
}

int bms_command_execute(bms_shm *shm, const bms_command *command,
                        int timeout_ms)
{
    uint32_t count;
    uint32_t first;
    uint32_t last;
    uint32_t affected = 0;

    if (!shm || !command)
        return BMS_ERR_ARG;
    count = bms_ipc_pack_count(shm);
    if (count == 0)
        return BMS_ERR_UNAVAILABLE;

    if (command->all_packs) {
        first = 0;
        last = count;
    } else {
        if (command->pack_index >= count)
            return BMS_ERR_RANGE;
        first = command->pack_index;
        last = first + 1;
    }

    for (uint32_t i = first; i < last; i++) {
        int rc = submit_one(shm, i, command, timeout_ms);
        if (rc != BMS_OK)
            return rc;
        affected++;
    }
    return (int)affected;
}
