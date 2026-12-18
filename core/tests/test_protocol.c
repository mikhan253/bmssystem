#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cbor.h>

#include "bms/ipc.h"
#include "bms/model.h"
#include "bms/protocol.h"
#include "bms/util.h"
#include "bms_test.h"

static cbor_item_t *map_get(cbor_item_t *map, const char *key)
{
    size_t n = cbor_map_size(map);
    struct cbor_pair *pairs = cbor_map_handle(map);
    for (size_t i = 0; i < n; i++) {
        cbor_item_t *k = pairs[i].key;
        if (!cbor_isa_string(k))
            continue;
        if (cbor_string_length(k) == strlen(key) &&
            memcmp(cbor_string_handle(k), key, strlen(key)) == 0)
            return pairs[i].value;
    }
    return NULL;
}

static void fill_snapshot(bms_snapshot *snap)
{
    memset(snap, 0, sizeof(*snap));
    snap->hdr.magic = BMS_SHM_MAGIC;
    snap->hdr.abi_version = BMS_ABI_VERSION;
    snap->hdr.pack_count = 2;
    snap->hdr.cycle = 42;
    snap->hdr.timestamp_s = 1700000000;
    snap->hdr.alive = 1;
    snap->hdr.bus_voltage = 51.2f;
    snap->hdr.bus_voltage_valid = 1;
    snap->hdr.total_voltage = 51.1f;
    snap->hdr.total_current = -12.5f;
    snap->hdr.total_soc = 63.5f;
    snap->hdr.total_power_w = -640.0f;
    snap->hdr.packs_with_faults = 1;
    snap->hdr.total_discharge_limit_a = 300.0f;
    snap->hdr.total_discharge_tripped = 1;

    for (uint32_t p = 0; p < 2; p++) {
        bms_pack_pdo *pdo = &snap->packs[p];
        pdo->id = p + 1;
        snprintf(pdo->name, BMS_NAME_MAX, "String %u", p + 1);
        pdo->valid = 1;
        pdo->afe_state = BMS_AFE_RUN;
        pdo->power_state = BMS_POWER_ON;
        pdo->charge_requested = 1;
        pdo->discharge_requested = 1;
        pdo->mosfet_status = BMS_MOS_CHG | BMS_MOS_DSG;
        pdo->current = -6.25f;
        pdo->pack_voltage = 51.1f;
        pdo->soc = 63.5f;
        pdo->precharge_i2t = 1.25f;
        for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
            pdo->cell_voltage[i] = 3.19f + 0.001f * (float)i;
        for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
            pdo->ntc_temperature[i] = 24.0f + (float)i;
        pdo->faults = p == 1 ? BMS_FAULT_CELL_MISMATCH : 0;
        pdo->latched_faults = pdo->faults;
    }
    /* NaN muss sanitisiert werden. */
    snap->packs[0].die_temperature = NAN;
}

TEST(test_encode_decode)
{
    bms_snapshot snap;
    fill_snapshot(&snap);
    unsigned char *buffer = NULL;
    size_t length = 0;
    CHECK_INT(bms_cbor_encode_snapshot(&snap, &buffer, &length), BMS_OK);
    CHECK(buffer != NULL);
    CHECK(length > 100);

    struct cbor_load_result result;
    cbor_item_t *root = cbor_load(buffer, length, &result);
    CHECK(root != NULL);
    CHECK(cbor_isa_map(root));

    cbor_item_t *v = map_get(root, "v");
    CHECK(v && cbor_isa_uint(v));
    CHECK_INT(cbor_get_uint32(v), BMS_CBOR_VERSION);
    cbor_item_t *cycle = map_get(root, "cycle");
    CHECK_INT(cbor_get_uint32(cycle), 42);
    cbor_item_t *bus = map_get(root, "bus_voltage");
    CHECK(bus && cbor_is_float(bus));
    CHECK_NEAR(cbor_float_get_float4(bus), 51.2f, 1e-4f);

    cbor_item_t *total = map_get(root, "total");
    CHECK(total && cbor_isa_map(total));
    cbor_item_t *soc = map_get(total, "soc");
    CHECK_NEAR(cbor_float_get_float4(soc), 63.5f, 1e-4f);
    cbor_item_t *faulted = map_get(total, "packs_with_faults");
    CHECK_INT(cbor_get_uint32(faulted), 1);
    cbor_item_t *discharge_limit = map_get(total, "discharge_limit");
    CHECK(discharge_limit && cbor_is_float(discharge_limit));
    CHECK_NEAR(cbor_float_get_float4(discharge_limit), 300.0f, 1e-4f);
    cbor_item_t *discharge_tripped = map_get(total, "discharge_tripped");
    CHECK(discharge_tripped && cbor_is_bool(discharge_tripped));
    CHECK_INT(cbor_get_bool(discharge_tripped), 1);
    CHECK(map_get(total, "soh") == NULL);

    /* Felder ohne Verbraucher gehoeren nicht ins Protokoll. */
    CHECK(map_get(root, "alive") == NULL);
    CHECK(map_get(root, "ts") == NULL);
    CHECK(map_get(total, "voltage") == NULL);

    cbor_item_t *packs = map_get(root, "packs");
    CHECK(packs && cbor_isa_array(packs));
    CHECK_INT(cbor_array_size(packs), 2);
    cbor_item_t *pack0 = cbor_array_handle(packs)[0];
    cbor_item_t *id = map_get(pack0, "id");
    CHECK_INT(cbor_get_uint32(id), 1);
    cbor_item_t *name = map_get(pack0, "name");
    CHECK(cbor_isa_string(name));
    CHECK_INT(cbor_string_length(name), strlen("String 1"));
    CHECK(memcmp(cbor_string_handle(name), "String 1", 8) == 0);
    cbor_item_t *cells = map_get(pack0, "cells");
    CHECK_INT(cbor_array_size(cells), BMS_CELLS_PER_PACK);
    cbor_item_t *cell0 = cbor_array_handle(cells)[0];
    CHECK_NEAR(cbor_float_get_float4(cell0), 3.19f, 1e-4f);
    cbor_item_t *die = map_get(pack0, "die_temp");
    CHECK_NEAR(cbor_float_get_float4(die), 0.0f, 1e-6f);
    cbor_item_t *mos = map_get(pack0, "mos");
    CHECK_INT(cbor_get_uint32(mos), BMS_MOS_CHG | BMS_MOS_DSG);
    cbor_item_t *bal = map_get(pack0, "balancing");
    CHECK_INT(cbor_get_uint32(bal), 0);

    /* Nur die vom Dashboard genutzten Messfelder sind enthalten. */
    CHECK(map_get(pack0, "cycle") == NULL);
    CHECK(map_get(pack0, "cell_sum") == NULL);
    CHECK(map_get(pack0, "pvdd") == NULL);
    CHECK(map_get(pack0, "fast_current") == NULL);
    CHECK(map_get(pack0, "precharge_i2t") == NULL);
    CHECK(map_get(pack0, "soh") == NULL);
    CHECK(map_get(pack0, "cell_soc") == NULL);
    CHECK(map_get(pack0, "hw_alert_flags") == NULL);
    CHECK(map_get(pack0, "hw_alert_state") == NULL);
    CHECK(map_get(pack0, "hw_balancer_status") == NULL);

    cbor_item_t *pack1 = cbor_array_handle(packs)[1];
    cbor_item_t *faults = map_get(pack1, "faults");
    CHECK_INT(cbor_get_uint32(faults), BMS_FAULT_CELL_MISMATCH);
    cbor_item_t *list = map_get(pack1, "fault_list");
    CHECK_INT(cbor_array_size(list), 1);
    cbor_item_t *bit = cbor_array_handle(list)[0];
    CHECK_INT(cbor_get_uint32(bit), 7);

    cbor_decref(&root);
    free(buffer);
}

TEST(test_empty_and_invalid)
{
    bms_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.hdr.pack_count = 0;
    unsigned char *buffer = NULL;
    size_t length = 0;
    CHECK_INT(bms_cbor_encode_snapshot(&snap, &buffer, &length), BMS_OK);
    CHECK(length > 0);
    struct cbor_load_result result;
    cbor_item_t *root = cbor_load(buffer, length, &result);
    CHECK(root != NULL);
    cbor_item_t *packs = map_get(root, "packs");
    CHECK_INT(cbor_array_size(packs), 0);
    cbor_decref(&root);
    free(buffer);

    CHECK_INT(bms_cbor_encode_snapshot(NULL, &buffer, &length), BMS_ERR_ARG);

    /* Kodierung in einen vorhandenen Puffer ohne malloc. */
    memset(&snap, 0, sizeof(snap));
    snap.hdr.pack_count = 1;
    snap.packs[0].id = 1;
    unsigned char small[8];
    size_t needed = 0;
    CHECK_INT(bms_cbor_encode_snapshot_into(&snap, small, sizeof(small),
                                            &needed),
              BMS_ERR_NOMEM);
    CHECK(needed > sizeof(small));

    unsigned char *heap = malloc(needed);
    CHECK(heap != NULL);
    if (heap) {
        CHECK_INT(bms_cbor_encode_snapshot_into(&snap, heap, needed, &length),
                  BMS_OK);
        CHECK_INT(length, needed);
        free(heap);
    }
}

static void run_tests(void)
{
    RUN(test_encode_decode);
    RUN(test_empty_and_invalid);
}

TEST_MAIN("protocol/cbor")
