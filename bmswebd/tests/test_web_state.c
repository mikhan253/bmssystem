#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cbor.h>

#include "bms/ipc.h"
#include "bms/model.h"
#include "bms/util.h"
#include "bms_test.h"
#include "web_state.h"

static cbor_item_t *map_get(cbor_item_t *map, const char *key)
{
    size_t n = cbor_map_size(map);
    struct cbor_pair *pairs = cbor_map_handle(map);
    for (size_t i = 0; i < n; i++) {
        if (!cbor_isa_string(pairs[i].key))
            continue;
        if (cbor_string_length(pairs[i].key) == strlen(key) &&
            memcmp(cbor_string_handle(pairs[i].key), key, strlen(key)) == 0)
            return pairs[i].value;
    }
    return NULL;
}

typedef struct {
    uint32_t cycle;
    uint64_t updated;
    size_t length;
    int pack_count;
    char name[8];
} sink_probe;

static void probe_sink(void *ctx, const unsigned char *data, size_t length,
                       uint32_t cycle, uint64_t updated)
{
    sink_probe *p = ctx;
    p->cycle = cycle;
    p->updated = updated;
    p->length = length;

    struct cbor_load_result result;
    /* libcbor 0.8 erwartet einen veränderbaren Puffer. */
    unsigned char *copy = malloc(length);
    if (!copy)
        return;
    memcpy(copy, data, length);
    cbor_item_t *root = cbor_load(copy, length, &result);
    free(copy);
    if (!root)
        return;
    cbor_item_t *packs = map_get(root, "packs");
    if (packs) {
        p->pack_count = (int)cbor_array_size(packs);
        if (p->pack_count > 0) {
            cbor_item_t *pack0 = cbor_array_handle(packs)[0];
            cbor_item_t *name_item = map_get(pack0, "name");
            if (name_item) {
                size_t n = cbor_string_length(name_item);
                if (n > sizeof(p->name) - 1)
                    n = sizeof(p->name) - 1;
                memcpy(p->name, cbor_string_handle(name_item), n);
                p->name[n] = '\0';
            }
        }
    }
    cbor_decref(&root);
}

TEST(test_publisher_and_command)
{
    char name[64];
    snprintf(name, sizeof(name), "/bms_web_test_%ld", (long)getpid());
    shm_unlink(name);
    bms_shm *shm = NULL;
    CHECK_INT(bms_ipc_create(name, &shm), BMS_OK);
    shm->hdr.pack_count = 1;
    shm->hdr.cycle = 7;
    shm->hdr.alive = 1;
    shm->hdr.bus_voltage = 51.3f;
    shm->hdr.bus_voltage_valid = 1;
    shm->packs[0].id = 1;
    bms_strlcpy(shm->packs[0].name, "Test", BMS_NAME_MAX);
    shm->packs[0].valid = 1;
    shm->packs[0].soc = 55.0f;
    bms_ipc_publish(shm);

    web_state *state = web_state_create(name);
    CHECK(state != NULL);
    if (!state) {
        bms_ipc_close(shm);
        shm_unlink(name);
        return;
    }
    CHECK_INT(web_state_start(state), BMS_OK);

    int valid = 0;
    uint32_t cycle = 0;
    uint64_t age = 0;
    for (int i = 0; i < 100 && !valid; i++) {
        web_state_status(state, &cycle, &age, &valid);
        if (!valid)
            bms_sleep_ms(20);
    }
    CHECK_INT(valid, 1);
    CHECK_INT(cycle, 7);
    CHECK_INT(web_state_pack_count(state), 1);
    CHECK_STREQ(web_state_shm_name(state), name);

    sink_probe probe;
    memset(&probe, 0, sizeof(probe));
    CHECK_INT(web_state_read(state, probe_sink, &probe), BMS_OK);
    CHECK(probe.length > 0);
    CHECK_INT(probe.cycle, 7);
    CHECK(probe.updated > 0);
    CHECK_INT(probe.pack_count, 1);
    CHECK_STREQ(probe.name, "Test");

    int affected = 0;
    CHECK_INT(web_state_command(state, "charge", 1, "all", 0, &affected),
              BMS_OK);
    CHECK_INT(affected, 1);
    bms_cmd_snapshot cmd;
    bms_cmd_read(shm, 0, &cmd);
    CHECK_INT(cmd.charge_enable, 1);

    CHECK_INT(web_state_command(state, "clear", 0, "1", 0, &affected),
              BMS_OK);
    CHECK_INT(affected, 1);
    bms_cmd_read(shm, 0, &cmd);
    CHECK_INT(cmd.clear_request, 1);

    CHECK_INT(web_state_command(state, "charge", 1, "9", 0, &affected),
              BMS_ERR_ARG);

    web_state_destroy(state);
    bms_ipc_close(shm);
    shm_unlink(name);
}

static void run_tests(void)
{
    RUN(test_publisher_and_command);
}

TEST_MAIN("webd/state")
