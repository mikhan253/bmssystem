#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bms/command.h"
#include "bms/ipc.h"
#include "bms_test.h"

TEST(test_parse)
{
    bms_command cmd;
    CHECK_INT(bms_command_parse("charge", 1, "all", 6, &cmd), BMS_OK);
    CHECK_INT(cmd.action, BMS_CMD_CHARGE);
    CHECK_INT(cmd.all_packs, 1);
    CHECK_INT(cmd.enable, 1);

    CHECK_INT(bms_command_parse("laden", 0, "3", 6, &cmd), BMS_OK);
    CHECK_INT(cmd.action, BMS_CMD_CHARGE);
    CHECK_INT(cmd.pack_index, 2);
    CHECK_INT(cmd.enable, 0);

    CHECK_INT(bms_command_parse("entladen", 1, "Pack 4 - EVE", 6, &cmd),
              BMS_OK);
    CHECK_INT(cmd.action, BMS_CMD_DISCHARGE);
    CHECK_INT(cmd.pack_index, 3);

    CHECK_INT(bms_command_parse("clear_errors", 0, "#6", 6, &cmd), BMS_OK);
    CHECK_INT(cmd.action, BMS_CMD_CLEAR);
    CHECK_INT(cmd.pack_index, 5);

    CHECK_INT(bms_command_parse("reset", 0, "1", 6, &cmd), BMS_OK);
    CHECK_INT(cmd.action, BMS_CMD_RESTART);

    CHECK_INT(bms_command_parse("foo", 1, "all", 6, &cmd), BMS_ERR_ARG);
    CHECK_INT(bms_command_parse("charge", 1, "0", 6, &cmd), BMS_ERR_ARG);
    CHECK_INT(bms_command_parse("charge", 1, "7", 6, &cmd), BMS_ERR_ARG);
    CHECK_INT(bms_command_parse("charge", 1, "abc", 6, &cmd), BMS_ERR_ARG);
    CHECK_INT(bms_command_parse("charge", 1, NULL, 6, &cmd), BMS_ERR_ARG);
}

TEST(test_execute)
{
    char name[64];
    snprintf(name, sizeof(name), "/bms_cmd_test_%ld", (long)getpid());
    shm_unlink(name);
    bms_shm *shm = NULL;
    CHECK_INT(bms_ipc_create(name, &shm), BMS_OK);
    shm->hdr.pack_count = 2;

    bms_command cmd;
    bms_cmd_snapshot snap;

    CHECK_INT(bms_command_parse("charge", 1, "all", 2, &cmd), BMS_OK);
    CHECK_INT(bms_command_execute(shm, &cmd, 0), 2);
    bms_cmd_read(shm, 0, &snap);
    CHECK_INT(snap.charge_enable, 1);
    bms_cmd_read(shm, 1, &snap);
    CHECK_INT(snap.charge_enable, 1);

    CHECK_INT(bms_command_parse("discharge", 0, "2", 2, &cmd), BMS_OK);
    CHECK_INT(bms_command_execute(shm, &cmd, 0), 1);
    bms_cmd_read(shm, 1, &snap);
    CHECK_INT(snap.discharge_enable, 0);
    CHECK_INT(snap.charge_enable, 1);

    CHECK_INT(bms_command_parse("clear", 0, "all", 2, &cmd), BMS_OK);
    CHECK_INT(bms_command_execute(shm, &cmd, 0), 2);
    bms_cmd_read(shm, 0, &snap);
    CHECK_INT(snap.clear_request, 1);
    bms_cmd_read(shm, 1, &snap);
    CHECK_INT(snap.clear_request, 1);

    CHECK_INT(bms_command_parse("charge", 1, "3", 2, &cmd), BMS_ERR_ARG);
    memset(&cmd, 0, sizeof(cmd));
    cmd.action = BMS_CMD_CHARGE;
    cmd.enable = 1;
    cmd.pack_index = 2;
    CHECK_INT(bms_command_execute(shm, &cmd, 0), BMS_ERR_RANGE);

    bms_ipc_close(shm);
    shm_unlink(name);
}

static void run_tests(void)
{
    RUN(test_parse);
    RUN(test_execute);
}

TEST_MAIN("command")
