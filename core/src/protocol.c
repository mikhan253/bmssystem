#include "bms/protocol.h"

#include <cbor.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static float sanitize(float v)
{
    return isfinite(v) ? v : 0.0f;
}

static int map_add(cbor_item_t *map, const char *key, cbor_item_t *value)
{
    cbor_item_t *key_item;

    if (!map || !value)
        return -1;
    key_item = cbor_build_string(key);
    if (!key_item) {
        cbor_decref(&value);
        return -1;
    }
    if (!cbor_map_add(map, (struct cbor_pair){.key = key_item, .value = value})) {
        cbor_decref(&key_item);
        cbor_decref(&value);
        return -1;
    }
    cbor_decref(&key_item);
    cbor_decref(&value);
    return 0;
}

static int add_u32(cbor_item_t *map, const char *key, uint32_t value)
{
    return map_add(map, key, cbor_build_uint32(value));
}

static int add_f32(cbor_item_t *map, const char *key, float value)
{
    return map_add(map, key, cbor_build_float4(sanitize(value)));
}

static int add_bool(cbor_item_t *map, const char *key, int value)
{
    return map_add(map, key, cbor_build_bool(value != 0));
}

static int add_str(cbor_item_t *map, const char *key, const char *value)
{
    return map_add(map, key, cbor_build_string(value ? value : ""));
}

static cbor_item_t *build_f32_array(const float *values, size_t count)
{
    cbor_item_t *array = cbor_new_definite_array(count);
    if (!array)
        return NULL;
    for (size_t i = 0; i < count; i++) {
        cbor_item_t *item = cbor_build_float4(sanitize(values[i]));
        if (!item || !cbor_array_push(array, item)) {
            if (item)
                cbor_decref(&item);
            cbor_decref(&array);
            return NULL;
        }
        cbor_decref(&item);
    }
    return array;
}

static cbor_item_t *build_bits_array(uint32_t mask)
{
    uint32_t count = 0;
    for (unsigned bit = 0; bit < 32; bit++)
        if (mask & (1u << bit))
            count++;
    cbor_item_t *array = cbor_new_definite_array(count);
    if (!array)
        return NULL;
    for (unsigned bit = 0; bit < 32; bit++) {
        if (!(mask & (1u << bit)))
            continue;
        cbor_item_t *item = cbor_build_uint32(bit);
        if (!item || !cbor_array_push(array, item)) {
            if (item)
                cbor_decref(&item);
            cbor_decref(&array);
            return NULL;
        }
        cbor_decref(&item);
    }
    return array;
}

#define ADD_U32(map, key, value) \
    do { if (add_u32((map), (key), (value)) != 0) goto fail; } while (0)
#define ADD_F32(map, key, value) \
    do { if (add_f32((map), (key), (value)) != 0) goto fail; } while (0)
#define ADD_BOOL(map, key, value) \
    do { if (add_bool((map), (key), (value)) != 0) goto fail; } while (0)
#define ADD_STR(map, key, value) \
    do { if (add_str((map), (key), (value)) != 0) goto fail; } while (0)
#define ADD_ARRAY(map, key, values, count) \
    do { \
        cbor_item_t *arr_ = build_f32_array((values), (count)); \
        if (!arr_) goto fail; \
        if (map_add((map), (key), arr_) != 0) goto fail; \
    } while (0)
#define ADD_BITS(map, key, mask) \
    do { \
        cbor_item_t *arr_ = build_bits_array((mask)); \
        if (!arr_) goto fail; \
        if (map_add((map), (key), arr_) != 0) goto fail; \
    } while (0)

static cbor_item_t *build_pack(const bms_pack_pdo *p)
{
    cbor_item_t *map = cbor_new_definite_map(27);
    if (!map)
        return NULL;

    ADD_U32(map, "id", p->id);
    ADD_STR(map, "name", p->name);
    ADD_BOOL(map, "valid", p->valid);
    ADD_U32(map, "afe_state", p->afe_state);
    ADD_U32(map, "power_state", p->power_state);
    ADD_U32(map, "faults", p->faults);
    ADD_U32(map, "latched", p->latched_faults);
    ADD_U32(map, "warnings", p->warnings);
    ADD_BITS(map, "fault_list", p->faults);
    ADD_BITS(map, "warn_list", p->warnings);
    ADD_BOOL(map, "charge_req", p->charge_requested);
    ADD_BOOL(map, "discharge_req", p->discharge_requested);
    ADD_U32(map, "mos", p->mosfet_status);
    ADD_U32(map, "balancing", p->balancing_mask);
    ADD_U32(map, "spi_errors", p->spi_error_count);
    ADD_U32(map, "diag_result", p->diag_result);
    ADD_ARRAY(map, "cells", p->cell_voltage, BMS_CELLS_PER_PACK);
    ADD_ARRAY(map, "temps", p->ntc_temperature, BMS_NTC_PER_PACK);
    ADD_F32(map, "die_temp", p->die_temperature);
    ADD_F32(map, "voltage", p->pack_voltage);
    ADD_F32(map, "current", p->current);
    ADD_F32(map, "available_charge", p->available_charge_current);
    ADD_F32(map, "available_discharge", p->available_discharge_current);
    ADD_F32(map, "soc", p->soc);
    ADD_F32(map, "cycles", p->cycle_count);
    ADD_F32(map, "total_capacity_ah", p->total_capacity_ah);
    ADD_F32(map, "available_capacity_ah", p->available_capacity_ah);
    return map;

fail:
    cbor_decref(&map);
    return NULL;
}

static cbor_item_t *build_snapshot(const bms_snapshot *snapshot)
{
    cbor_item_t *root = NULL;
    cbor_item_t *total = NULL;
    cbor_item_t *packs = NULL;

    if (!snapshot)
        return NULL;

    uint32_t count = snapshot->hdr.pack_count;
    if (count > BMS_MAX_PACKS)
        count = BMS_MAX_PACKS;

    root = cbor_new_definite_map(7);
    total = cbor_new_definite_map(6);
    if (!root || !total)
        goto fail;

    ADD_U32(root, "v", BMS_CBOR_VERSION);
    ADD_U32(root, "cycle", snapshot->hdr.cycle);
    ADD_U32(root, "pack_count", count);
    ADD_F32(root, "bus_voltage", snapshot->hdr.bus_voltage);
    ADD_BOOL(root, "bus_valid", snapshot->hdr.bus_voltage_valid);

    ADD_F32(total, "current", snapshot->hdr.total_current);
    ADD_F32(total, "soc", snapshot->hdr.total_soc);
    ADD_F32(total, "power", snapshot->hdr.total_power_w);
    ADD_U32(total, "packs_with_faults", snapshot->hdr.packs_with_faults);
    ADD_F32(total, "discharge_limit", snapshot->hdr.total_discharge_limit_a);
    ADD_BOOL(total, "discharge_tripped",
             snapshot->hdr.total_discharge_tripped);
    /* map_add() gibt value in jedem Fall frei (auch im Fehlerfall); der
     * Zeiger darf im fail-Zweig deshalb nicht erneut freigegeben werden. */
    int rc = map_add(root, "total", total);
    total = NULL;
    if (rc != 0)
        goto fail;

    packs = cbor_new_definite_array(count);
    if (!packs)
        goto fail;
    for (uint32_t i = 0; i < count; i++) {
        cbor_item_t *pack = build_pack(&snapshot->packs[i]);
        if (!pack)
            goto fail;
        if (!cbor_array_push(packs, pack)) {
            cbor_decref(&pack);
            goto fail;
        }
        cbor_decref(&pack);
    }
    rc = map_add(root, "packs", packs);
    packs = NULL;
    if (rc != 0)
        goto fail;
    return root;

fail:
    if (total)
        cbor_decref(&total);
    if (packs)
        cbor_decref(&packs);
    if (root)
        cbor_decref(&root);
    return NULL;
}

int bms_cbor_encode_snapshot(const bms_snapshot *snapshot,
                             unsigned char **buffer, size_t *length)
{
    if (!snapshot || !buffer || !length)
        return BMS_ERR_ARG;
    *buffer = NULL;
    *length = 0;

    cbor_item_t *root = build_snapshot(snapshot);
    if (!root)
        return BMS_ERR_NOMEM;

    size_t size = cbor_serialize_alloc(root, buffer, length);
    cbor_decref(&root);
    return size > 0 ? BMS_OK : BMS_ERR_NOMEM;
}

int bms_cbor_encode_snapshot_into(const bms_snapshot *snapshot,
                                  unsigned char *buffer, size_t capacity,
                                  size_t *length)
{
    if (!snapshot || !length || (!buffer && capacity > 0))
        return BMS_ERR_ARG;
    *length = 0;

    cbor_item_t *root = build_snapshot(snapshot);
    if (!root)
        return BMS_ERR_NOMEM;

    size_t need = cbor_serialized_size(root);
    if (need == 0) {
        cbor_decref(&root);
        return BMS_ERR_FORMAT;
    }
    *length = need;
    if (capacity < need) {
        cbor_decref(&root);
        return BMS_ERR_NOMEM;
    }

    size_t written = cbor_serialize(root, buffer, capacity);
    cbor_decref(&root);
    return written == need ? BMS_OK : BMS_ERR_FORMAT;
}
