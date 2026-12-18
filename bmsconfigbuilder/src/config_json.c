#include "config_json.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <json-c/json.h>

#include "bms/common.h"
#include "bms/util.h"

typedef struct {
    char *err;
    size_t err_len;
    int failed;
} bctx;

static void fail(bctx *ctx, const char *fmt, ...)
{
    if (!ctx || ctx->failed)
        return;
    ctx->failed = 1;
    if (ctx->err && ctx->err_len) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(ctx->err, ctx->err_len, fmt, ap);
        va_end(ap);
    }
}

static json_object *req_obj(bctx *ctx, json_object *root, const char *key)
{
    json_object *value = NULL;
    if (!root || json_object_get_type(root) != json_type_object) {
        fail(ctx, "'%s': JSON-Objekt erwartet", key);
        return NULL;
    }
    if (!json_object_object_get_ex(root, key, &value)) {
        fail(ctx, "Schluessel '%s' fehlt", key);
        return NULL;
    }
    return value;
}

static json_object *opt_obj(bctx *ctx, json_object *root, const char *key)
{
    json_object *value = NULL;
    if (!root || json_object_get_type(root) != json_type_object)
        return NULL;
    if (!json_object_object_get_ex(root, key, &value))
        return NULL;
    if (json_object_get_type(value) != json_type_object) {
        fail(ctx, "'%s' muss ein Objekt sein", key);
        return NULL;
    }
    return value;
}

static json_object *req_array(bctx *ctx, json_object *root, const char *key)
{
    json_object *value = req_obj(ctx, root, key);
    if (!value)
        return NULL;
    if (json_object_get_type(value) != json_type_array) {
        fail(ctx, "'%s' muss ein Array sein", key);
        return NULL;
    }
    return value;
}

static double get_double_req(bctx *ctx, json_object *root, const char *key)
{
    json_object *value = req_obj(ctx, root, key);
    if (!value)
        return 0.0;
    if (json_object_get_type(value) != json_type_double &&
        json_object_get_type(value) != json_type_int) {
        fail(ctx, "'%s' muss eine Zahl sein", key);
        return 0.0;
    }
    return json_object_get_double(value);
}

static double get_double_opt(bctx *ctx, json_object *root, const char *key,
                             double def)
{
    json_object *value = NULL;
    if (!root || json_object_object_get_ex(root, key, &value)) {
        if (!value)
            return def;
        if (json_object_get_type(value) != json_type_double &&
            json_object_get_type(value) != json_type_int) {
            fail(ctx, "'%s' muss eine Zahl sein", key);
            return def;
        }
        return json_object_get_double(value);
    }
    return def;
}

static int get_int_req(bctx *ctx, json_object *root, const char *key)
{
    json_object *value = req_obj(ctx, root, key);
    if (!value)
        return 0;
    if (json_object_get_type(value) != json_type_int) {
        fail(ctx, "'%s' muss eine Ganzzahl sein", key);
        return 0;
    }
    return json_object_get_int(value);
}

static int get_int_opt(bctx *ctx, json_object *root, const char *key, int def)
{
    json_object *value = NULL;
    if (!root || !json_object_object_get_ex(root, key, &value) || !value)
        return def;
    if (json_object_get_type(value) != json_type_int) {
        fail(ctx, "'%s' muss eine Ganzzahl sein", key);
        return def;
    }
    return json_object_get_int(value);
}

static int get_bool_req(bctx *ctx, json_object *root, const char *key)
{
    json_object *value = req_obj(ctx, root, key);
    if (!value)
        return 0;
    if (json_object_get_type(value) != json_type_boolean) {
        fail(ctx, "'%s' muss true/false sein", key);
        return 0;
    }
    return json_object_get_boolean(value) ? 1 : 0;
}

static int get_bool_opt(bctx *ctx, json_object *root, const char *key, int def)
{
    json_object *value = NULL;
    if (!root || !json_object_object_get_ex(root, key, &value) || !value)
        return def;
    if (json_object_get_type(value) != json_type_boolean) {
        fail(ctx, "'%s' muss true/false sein", key);
        return def;
    }
    return json_object_get_boolean(value) ? 1 : 0;
}

static const char *get_string_opt(bctx *ctx, json_object *root, const char *key,
                                  const char *def)
{
    json_object *value = NULL;
    if (!root || !json_object_object_get_ex(root, key, &value) || !value)
        return def;
    if (json_object_get_type(value) != json_type_string) {
        fail(ctx, "'%s' muss eine Zeichenkette sein", key);
        return def;
    }
    return json_object_get_string(value);
}

static double arr_dbl(bctx *ctx, json_object *arr, size_t idx, const char *name)
{
    if (!arr || idx >= json_object_array_length(arr)) {
        fail(ctx, "'%s': Array zu kurz", name);
        return 0.0;
    }
    json_object *item = json_object_array_get_idx(arr, idx);
    if (!item || (json_object_get_type(item) != json_type_double &&
                  json_object_get_type(item) != json_type_int)) {
        fail(ctx, "'%s[%zu]' muss eine Zahl sein", name, idx);
        return 0.0;
    }
    return json_object_get_double(item);
}

static int arr_contains(json_object *arr, const char *text)
{
    size_t n = json_object_array_length(arr);
    for (size_t i = 0; i < n; i++) {
        json_object *item = json_object_array_get_idx(arr, i);
        if (item && json_object_get_type(item) == json_type_string &&
            strcmp(json_object_get_string(item), text) == 0)
            return 1;
    }
    return 0;
}

static uint32_t setbits(json_object *values, const char *const *allowed,
                        int count, int start)
{
    uint32_t result = 0;
    for (int i = 0; i < count; i++)
        if (arr_contains(values, allowed[i]))
            result |= (1u << (i + start));
    return result;
}

static int calcvalue(bctx *ctx, double value, double factor, int maxbits,
                     const char *name)
{
    double tmp = round((value / factor) * 1000.0) / 1000.0;
    if (!isfinite(tmp) || tmp != floor(tmp)) {
        fail(ctx, "%s muss ganzzahlig sein (ist %.6f)", name, tmp);
        return 0;
    }
    long long v = (long long)tmp;
    if (v < 0 || v > ((1LL << maxbits) - 1)) {
        fail(ctx, "%s ausserhalb des Bereichs (%lld)", name, v);
        return 0;
    }
    return (int)v;
}

/* Wie calcvalue, rundet den Wert aber auf das naechste LSB. Sinnvoll fuer
 * Schwellen, bei denen die letzte Stelle keine Rolle spielt (AUXIN). */
static int calcvalue_lsb(bctx *ctx, double value, double factor, int maxbits,
                         const char *name)
{
    return calcvalue(ctx, round(value / factor) * factor, factor, maxbits,
                     name);
}

static int getelement_int(bctx *ctx, const int *allowed, int count, int value,
                          const char *name)
{
    for (int i = 0; i < count; i++)
        if (value == allowed[i])
            return i;
    fail(ctx, "%s: ungueltiger Wert %d", name, value);
    return 0;
}

static int getelement_double(bctx *ctx, const double *allowed, int count,
                             double value, const char *name)
{
    for (int i = 0; i < count; i++)
        if (value == allowed[i])
            return i;
    fail(ctx, "%s: ungueltiger Wert %f", name, value);
    return 0;
}

static void append_reg(bctx *ctx, bms_pack_config *cfg, int addr, int value)
{
    if (ctx->failed)
        return;
    if (cfg->register_count >= BMS_MAX_REGISTERS) {
        fail(ctx, "zu viele AFE-Register (max. %u)", BMS_MAX_REGISTERS);
        return;
    }
    if (addr < 0x0B || addr > 0x3D) {
        fail(ctx, "AFE-Register 0x%02X ausserhalb 0x0B..0x3D", addr);
        return;
    }
    /* Die Register sind 16 Bit breit; ein stilles Abschneiden wuerde eine
     * falsche Konfiguration schreiben. */
    if (value < 0 || value > 0xFFFF) {
        fail(ctx, "AFE-Register 0x%02X: Wert %d ausserhalb 0..65535", addr,
             value);
        return;
    }
    cfg->registers[cfg->register_count].address = (uint8_t)addr;
    cfg->registers[cfg->register_count].value = (uint16_t)value;
    cfg->register_count++;
}

static void build_userconf(bctx *ctx, json_object *user, json_object *hw,
                           bms_pack_config *cfg)
{
    cfg->register_count = 0;

    /* MOS_CTRL 0x14 */
    {
        static const char *const allowed[] = {
            "Watchdog", "Cell Overvoltage", "Cell Undervoltage",
            "External Protection", "Discharge Overcurrent", "Short Circuit",
            "Charge Overcurrent", "Pack Low Voltage"
        };
        json_object *pre = req_array(ctx, user, "Precharge Mosfet");
        if (ctx->failed)
            return;
        uint32_t data = (uint32_t)get_bool_req(ctx, user, "Charger Detection")
                        << 11;
        data |= (uint32_t)get_bool_req(ctx, user, "Load Detection") << 2;
        data |= setbits(pre, allowed, 8, 3);
        append_reg(ctx, cfg, 0x14, (int)data);
    }

    /* MOS_SHUT_EN 0x15 */
    {
        static const char *const charge[] = {
            "Watchdog", "Cell Overvoltage", "External Protection",
            "Charge Overcurrent", "Pack Low Voltage"
        };
        static const char *const discharge[] = {
            "Watchdog", "Cell Undervoltage", "External Protection",
            "Discharge Overcurrent", "Short Circuit"
        };
        json_object *chg = req_array(ctx, user, "Charge Mosfet");
        json_object *dsg = req_array(ctx, user, "Discharge Mosfet");
        if (ctx->failed)
            return;
        uint32_t data = setbits(chg, charge, 5, 0);
        data |= setbits(dsg, discharge, 5, 5);
        append_reg(ctx, cfg, 0x15, (int)data);
    }

    /* ALRT_EN0/1 0x16/0x17 */
    {
        static const char *const allowed[] = {
            "Charge Overcurrent", "Discharge Overcurrent", "Short Circuit",
            "Balancer Timeout", "Balancer Undervoltage", "Schedule done",
            "Timer done", "Watchdog", "External Protection",
            "PVDD Under/Overvoltage", "Cell Undervoltage", "Cell Overvoltage",
            "Pack Low Voltage", "reserved_0", "Charge Detection",
            "Load Detection", "SPI CRC error", "Cell Mismatch", "reserved_1",
            "reserved_2", "reserved_3", "reserved_4", "Die Overtemperature",
            "Die Undertemperature", "Pack Undervoltage", "Pack Overvoltage",
            "reserved_5", "reserved_6", "AUXIN Undervoltage",
            "AUXIN Overvoltage", "reserved_7", "Measurement done"
        };
        json_object *alerts = req_array(ctx, user, "Alert");
        if (ctx->failed)
            return;
        uint32_t tmp = setbits(alerts, allowed, 32, 0);
        append_reg(ctx, cfg, 0x16, (int)(tmp & 0xFFFFu));
        append_reg(ctx, cfg, 0x17, (int)((tmp >> 16) & 0xFFFFu));
    }

    /* Zellschwellen */
    {
        json_object *ov = req_array(ctx, user, "Cell Overvoltage Set/Clear [V]");
        json_object *uv = req_array(ctx, user, "Cell Undervoltage Set/Clear [V]");
        if (ctx->failed)
            return;
        append_reg(ctx, cfg, 0x1A,
                   calcvalue(ctx, arr_dbl(ctx, ov, 1, "Cell OV"), 0.8e-3, 13,
                             "THR_OVCLR"));
        append_reg(ctx, cfg, 0x1B,
                   calcvalue(ctx, arr_dbl(ctx, ov, 0, "Cell OV"), 0.8e-3, 13,
                             "THR_OVSET"));
        append_reg(ctx, cfg, 0x1C,
                   calcvalue(ctx, arr_dbl(ctx, uv, 1, "Cell UV"), 0.8e-3, 13,
                             "THR_UVCLR"));
        append_reg(ctx, cfg, 0x1D,
                   calcvalue(ctx, arr_dbl(ctx, uv, 0, "Cell UV"), 0.8e-3, 13,
                             "THR_UVSET"));
        cfg->cell_over_voltage_v =
            (float)arr_dbl(ctx, ov, 0, "Cell OV");
        cfg->cell_over_voltage_clear_v =
            (float)arr_dbl(ctx, ov, 1, "Cell OV Clear");
        cfg->cell_under_voltage_v =
            (float)arr_dbl(ctx, uv, 0, "Cell UV");
        cfg->cell_under_voltage_clear_v =
            (float)arr_dbl(ctx, uv, 1, "Cell UV Clear");
    }

    /* Packschwellen */
    {
        json_object *pv = req_array(ctx, user, "Pack Under/Overvoltage [V]");
        if (ctx->failed)
            return;
        float under = (float)arr_dbl(ctx, pv, 0, "Pack UV");
        float over = (float)arr_dbl(ctx, pv, 1, "Pack OV");
        cfg->pack_under_voltage_v = under;
        cfg->pack_over_voltage_v = over;
        append_reg(ctx, cfg, 0x1E,
                   calcvalue(ctx, under, 40e-3, 12, "THR_VBLKL"));
        append_reg(ctx, cfg, 0x1F,
                   calcvalue(ctx, over, 40e-3, 12, "THR_VBLKH"));
    }

    append_reg(ctx, cfg, 0x20,
               calcvalue(ctx, get_double_req(ctx, user,
                                             "Max Cell Mismatch Voltage [V]"),
                         1.6e-3, 12, "THR_MSMTCH"));

    /* DLY_OVUV 0x21 */
    {
        static const int allowed[] = {1, 2, 3, 4, 5, 6, 7, 8};
        int value = get_int_req(
            ctx, user, "Cell Overvoltage/Undervoltage protection delay [cnt]");
        int t = getelement_int(ctx, allowed, 8, value, "DLY_OVUV");
        append_reg(ctx, cfg, 0x21, (t << 9) | (t << 3));
    }

    /* Die-Temperatur 0x22/0x23 */
    {
        json_object *dt = req_array(ctx, user,
                                    "Die Under/Overtemperature [degC]");
        if (ctx->failed)
            return;
        append_reg(ctx, cfg, 0x22,
                   calcvalue(ctx,
                             round((25437.0 - 59.17 *
                                    (arr_dbl(ctx, dt, 1, "Die temp") + 64.5)) /
                                   16.0),
                             1.0, 12, "THR_TSH"));
        append_reg(ctx, cfg, 0x23,
                   calcvalue(ctx,
                             round((25437.0 - 59.17 *
                                    (arr_dbl(ctx, dt, 0, "Die temp") + 64.5)) /
                                   16.0),
                             1.0, 12, "THR_TSL"));
    }

    /* AUXIN-Bereiche 0x24..0x2B */
    {
        json_object *aux = req_array(ctx, user, "AUXIN Voltage Range [V]");
        for (int idx = 0; idx < 4 && !ctx->failed; idx++) {
            json_object *range = json_object_array_get_idx(aux, (size_t)idx);
            if (!range ||
                json_object_get_type(range) != json_type_array ||
                json_object_array_length(range) < 2) {
                fail(ctx, "'AUXIN Voltage Range [V]' braucht 4 Paare");
                return;
            }
            append_reg(ctx, cfg, 0x24 + idx * 2,
                       calcvalue_lsb(ctx, arr_dbl(ctx, range, 1, "AUXIN"),
                                     1.6e-3, 12, "THR_AUXINxOV"));
            append_reg(ctx, cfg, 0x25 + idx * 2,
                       calcvalue_lsb(ctx, arr_dbl(ctx, range, 0, "AUXIN"),
                                     1.6e-3, 12, "THR_AUXINxUV"));
        }
    }

    /* THR_CD 0x2C */
    {
        double shunt = get_double_req(ctx, hw, "Shunt Resistance");
        double dis_a = get_double_req(ctx, user, "Discharge Overcurrent [A]");
        double shc_a = get_double_req(ctx, user, "Short Circuit Current [A]");
        double chg_a = get_double_req(ctx, user, "Charge Overcurrent [A]");
        int dis = (int)llround(dis_a * shunt * 1e3);
        int shc = (int)llround(shc_a * shunt * 1e3);
        int chg = (int)llround(chg_a * shunt * 1e3);

        int cd_discharge[20], cd_short[20];
        for (int i = 0; i < 20; i++) {
            cd_discharge[i] = 10 * (i + 1);
            cd_short[i] = 20 * (i + 1);
        }
        /* Der Array-Index ist bereits der Registerwert: 0 -> 10 mV (bzw.
         * 20 mV beim Kurzschluss), 1 -> 20 mV usw. */
        uint32_t data =
            (uint32_t)getelement_int(ctx, cd_discharge, 20, dis, "THR_CD");
        data |= (uint32_t)getelement_int(ctx, cd_short, 20, shc, "THR_CD")
                << 5;
        data |= (uint32_t)getelement_int(ctx, cd_discharge, 20, chg, "THR_CD")
                << 10;
        append_reg(ctx, cfg, 0x2C, (int)data);
    }

    /* PROT_AUTO 0x2D: CD_SIG_CFG muss laut Datenblatt 0x2 sein,
     * Schwellwert 2 mV (CMPCD_VTHSEL=3), Erkennung optional aus. */
    {
        int detection = get_bool_req(
            ctx, user, "Charge and Discharge Detection and Protection");
        uint32_t data = (2u << 3) | 3u;
        if (!detection)
            data |= (1u << 2); /* CD_SIG_PD */
        append_reg(ctx, cfg, 0x2D, (int)data);
    }

    /* PROT_CTRL 0x2E: TOCD[10:7], TSCD[6:3], TOCC[2:0] */
    {
        static const int dis_delay[] = {10, 20, 40, 80, 160, 320, 640, 1280};
        static const int short_delay[] = {0, 4, 8, 12, 16, 20, 24, 28,
                                          32, 64, 128, 129, 256, 320, 384, 448};
        static const int chg_delay[] = {10, 20, 40, 80, 160, 320, 640, 1280};
        int dis = get_int_req(
            ctx, user, "Discharge overcurrent protection delay time [ms]");
        int shc = get_int_req(
            ctx, user, "Discharge Short protection delay time [us]");
        int chg = get_int_req(
            ctx, user, "Charge overcurrent protection delay time [ms]");
        uint32_t data =
            (uint32_t)getelement_int(ctx, dis_delay, 8, dis, "PROT_CTRL")
            << 7;
        data |= (uint32_t)getelement_int(ctx, short_delay, 16, shc,
                                         "PROT_CTRL")
                << 3;
        data |= (uint32_t)getelement_int(ctx, chg_delay, 8, chg, "PROT_CTRL");
        append_reg(ctx, cfg, 0x2E, (int)data);
    }

    /* THR_3 0x33 */
    append_reg(ctx, cfg, 0x33,
               calcvalue(ctx,
                         get_double_req(ctx, user,
                                        "Cell Low Voltage Prohibit Charge [V]") -
                             1.6384,
                         25.6e-3, 6, "THR_3")
                   << 4);

    append_reg(ctx, cfg, 0x36, 0xFFFF); /* CELL_EN */
    append_reg(ctx, cfg, 0x37, 0x000F); /* AUX_EN: AUXIN1-4, kein CELL17 */

    /* VADC_MSR 0x38 */
    {
        static const int shunt_amp[] = {16, 20, 32, 40};
        static const int vadc_speed[] = {-1, -1, 4096, 2048, 1024, 512, 256,
                                         128};
        int amp = get_int_req(ctx, user, "Shunt amplification fast current");
        int speed = get_int_req(ctx, user, "VADC Conversion Speed");
        uint32_t data =
            (uint32_t)getelement_int(ctx, shunt_amp, 4, amp, "VADC_MSR")
            << 11;
        data |= (uint32_t)getelement_int(ctx, vadc_speed, 8, speed, "VADC_MSR");
        append_reg(ctx, cfg, 0x38, (int)data);
    }

    /* CADC_MSR 0x39 */
    {
        static const double cadc_period[] = {0.0, 62.5, 125.0, 250.0};
        double period = get_double_req(ctx, user, "CADC Period [ms]");
        uint32_t data =
            (uint32_t)getelement_double(ctx, cadc_period, 4, period,
                                        "CADC_MSR");
        data |= (6u << 2);
        append_reg(ctx, cfg, 0x39, (int)data);
    }

    /* SCHEDULE 0x3A */
    {
        json_object *sched = req_obj(ctx, user, "Scheduler");
        if (ctx->failed)
            return;
        static const int period4[] = {0, 1, 2, 4};
        static const int scan[] = {0, 1, 2, 4, 8, 16, 32};
        uint32_t data = (uint32_t)get_bool_req(ctx, sched, "Enable");
        data |= (uint32_t)getelement_int(
                    ctx, period4, 4,
                    get_int_req(ctx, sched, "Current Measurement Period"),
                    "SCHEDULE")
                << 14;
        data |= (uint32_t)getelement_int(
                    ctx, period4, 4,
                    get_int_req(ctx, sched, "AUXIN Measurement Period"),
                    "SCHEDULE")
                << 12;
        data |= (uint32_t)getelement_int(
                    ctx, period4, 4,
                    get_int_req(ctx, sched,
                                "Die Temperature Measurement Period"),
                    "SCHEDULE")
                << 10;
        data |= (uint32_t)getelement_int(
                    ctx, period4, 4,
                    get_int_req(ctx, sched, "VPDD Measurement Period"),
                    "SCHEDULE")
                << 8;
        data |= (uint32_t)getelement_int(
                    ctx, scan, 7, get_int_req(ctx, sched, "SCAN Period"),
                    "SCHEDULE")
                << 1;
        append_reg(ctx, cfg, 0x3A, (int)data);
    }

    append_reg(ctx, cfg, 0x3B, (1 << 4));                    /* SLEEP_CTRL */
    /* ANA_CTRL: PVDD-Warnungen an, DRIVE-Ausgang aus (auf der PCB nicht
     * beschaltet). */
    append_reg(ctx, cfg, 0x3C, (1 << 3) | (1 << 2) | (1 << 1) | 1);
    append_reg(ctx, cfg, 0x3D, (3 << 5) | (3 << 2));         /* GPIO */

    /* BLSW_CTRL 0x0D: BLSW_OVRD_EN(7)=1, BLSW_UV_EN(5)=1,
     * BLSW_PWM_DUTY(4:2)=7 (8/8), BLSW_MODE(1:0)=2 (Fixed Channel).
     * Der Timer (BLSW_CMD) wird zur Laufzeit gesetzt. */
    append_reg(ctx, cfg, 0x0D, (1u << 7) | (1u << 5) | (7u << 2) | 2u);
}

static int reg_cmp(const void *a, const void *b)
{
    const bms_register_setting *ra = a;
    const bms_register_setting *rb = b;
    return (int)ra->address - (int)rb->address;
}

static void build_raw_registers(bctx *ctx, json_object *obj,
                                bms_pack_config *cfg)
{
    cfg->register_count = 0;
    json_object_object_foreach(obj, key, value)
    {
        char *end = NULL;
        errno = 0;
        unsigned long addr = strtoul(key, &end, 0);
        if (errno != 0 || end == key || *end != '\0' || addr > 0xFF) {
            fail(ctx, "ungueltige AFE-Registeradresse '%s'", key);
            return;
        }
        if (json_object_get_type(value) != json_type_int) {
            fail(ctx, "AFE-Register '%s' muss eine Ganzzahl sein", key);
            return;
        }
        append_reg(ctx, cfg, (int)addr, json_object_get_int(value));
    }
    qsort(cfg->registers, cfg->register_count, sizeof(cfg->registers[0]),
          reg_cmp);
}

static void copy_fill_array(bctx *ctx, json_object *arr, float *dst,
                            size_t capacity, const char *name)
{
    if (!arr || json_object_get_type(arr) != json_type_array) {
        fail(ctx, "'%s' fehlt oder ist kein Array", name);
        return;
    }
    size_t count = json_object_array_length(arr);
    if (count == 0 || count > capacity) {
        fail(ctx, "'%s' muss 1..%zu Elemente haben", name, capacity);
        return;
    }
    for (size_t i = 0; i < capacity; i++) {
        size_t idx = i < count ? i : count - 1;
        dst[i] = (float)arr_dbl(ctx, arr, idx, name);
    }
}

static void copy_float_array_opt(bctx *ctx, json_object *root, const char *key,
                                 float *dst, size_t capacity)
{
    json_object *arr = NULL;
    if (!root || !json_object_object_get_ex(root, key, &arr) || !arr)
        return;
    copy_fill_array(ctx, arr, dst, capacity, key);
}

static void copy_exact_float_array(bctx *ctx, json_object *arr, float *dst,
                                   size_t count, const char *name)
{
    if (!arr || json_object_get_type(arr) != json_type_array) {
        fail(ctx, "'%s' fehlt oder ist kein Array", name);
        return;
    }
    if (json_object_array_length(arr) != count) {
        fail(ctx, "'%s' muss genau %zu Werte haben (Zellen + 1)", name, count);
        return;
    }
    for (size_t i = 0; i < count; i++)
        dst[i] = (float)arr_dbl(ctx, arr, i, name);
}

static void parse_calibration(bctx *ctx, json_object *root,
                              bms_pack_calibration *cal)
{
    bms_config_pack_calibration_identity(cal);
    if (!root)
        return;
    cal->current_gain =
        (float)get_double_opt(ctx, root, "current_gain", 1.0);
    cal->current_offset =
        (float)get_double_opt(ctx, root, "current_offset", 0.0);
    cal->fast_current_gain =
        (float)get_double_opt(ctx, root, "fast_current_gain", 1.0);
    cal->fast_current_offset =
        (float)get_double_opt(ctx, root, "fast_current_offset", 0.0);
    cal->pack_voltage_gain =
        (float)get_double_opt(ctx, root, "pack_voltage_gain", 1.0);
    cal->pack_voltage_offset =
        (float)get_double_opt(ctx, root, "pack_voltage_offset", 0.0);
    cal->cell_sum_gain =
        (float)get_double_opt(ctx, root, "cell_sum_gain", 1.0);
    cal->cell_sum_offset =
        (float)get_double_opt(ctx, root, "cell_sum_offset", 0.0);
    cal->die_temp_gain =
        (float)get_double_opt(ctx, root, "die_temp_gain", 1.0);
    cal->die_temp_offset =
        (float)get_double_opt(ctx, root, "die_temp_offset", 0.0);

    copy_float_array_opt(ctx, root, "cell_gain", cal->cell_gain,
                         BMS_CELLS_PER_PACK);
    copy_float_array_opt(ctx, root, "cell_offset", cal->cell_offset,
                         BMS_CELLS_PER_PACK);
    copy_float_array_opt(ctx, root, "ntc_gain", cal->ntc_gain,
                         BMS_NTC_PER_PACK);
    copy_float_array_opt(ctx, root, "ntc_offset", cal->ntc_offset,
                         BMS_NTC_PER_PACK);
}

static void merge_json(json_object *dst, json_object *src)
{
    if (!dst || !src || json_object_get_type(src) != json_type_object)
        return;
    json_object_object_foreach(src, key, value)
    {
        json_object *existing = NULL;
        if (json_object_object_get_ex(dst, key, &existing) &&
            existing && json_object_get_type(existing) == json_type_object &&
            value && json_object_get_type(value) == json_type_object) {
            merge_json(existing, value);
        } else {
            json_object_object_add(dst, key, json_object_get(value));
        }
    }
}

static void parse_battery(bctx *ctx, json_object *batt, bms_pack_config *cfg)
{
    cfg->nominal_capacity_ah =
        (float)get_double_req(ctx, batt, "Nominal Capacity [Ah]");
    cfg->nominal_resistance_ohm =
        (float)get_double_req(ctx, batt, "Internal Resistance [Ohm]");
    cfg->balancer_start_voltage =
        (float)get_double_req(ctx, batt, "Balancer Cell Startvoltage [V]");
    cfg->balancer_diff_voltage =
        (float)get_double_req(ctx, batt, "Balancer Cell max Deltavoltage [V]");
    cfg->balance_min_temp_c =
        (float)get_double_opt(ctx, batt, "Balancer Min Temperature [degC]",
                              0.0);
    cfg->balance_max_temp_c =
        (float)get_double_opt(ctx, batt, "Balancer Max Temperature [degC]",
                              45.0);
    cfg->balance_max_current_a =
        (float)get_double_opt(ctx, batt, "Balancer Max Current [A]", 20.0);
    cfg->cell_count = (uint32_t)get_int_opt(ctx, batt, "Cell Count",
                                            (int)BMS_CELLS_PER_PACK);
    if (cfg->cell_count < 1 || cfg->cell_count > BMS_CELLS_PER_PACK) {
        fail(ctx, "'Cell Count' muss 1..%u sein", BMS_CELLS_PER_PACK);
        return;
    }
    cfg->ntc_count = (uint32_t)get_int_opt(ctx, batt, "NTC Count",
                                           (int)BMS_NTC_PER_PACK);

    /* Leitungswiderstaende der Zellabgriffe C0..C<cell_count>. Benachbarte
     * Zellen teilen sich einen Abgriff, daher ein Wert mehr als Zellen. */
    json_object *line = NULL;
    if (json_object_object_get_ex(batt, "Balancer Line Resistance [Ohm]",
                                  &line) && line)
        copy_exact_float_array(ctx, line, cfg->balancer_line_resistance_ohm,
                               cfg->cell_count + 1,
                               "Balancer Line Resistance [Ohm]");
    cfg->cell_mismatch_warn_v =
        (float)get_double_opt(ctx, batt, "Cell Mismatch Warning [V]", 0.150);
    cfg->cell_mismatch_fault_v =
        (float)get_double_opt(ctx, batt, "Cell Mismatch Fault [V]", 0.300);
    cfg->temp_mismatch_warn_k =
        (float)get_double_opt(ctx, batt, "Temperature Mismatch Warning [K]",
                              10.0);
    cfg->temp_warn_high_c = (float)get_double_opt(
        ctx, batt, "Temperature Warning High [degC]", 50.0);
    cfg->temp_warn_low_c = (float)get_double_opt(
        ctx, batt, "Temperature Warning Low [degC]", 0.0);
    cfg->current_warn_percent = (float)get_double_opt(
        ctx, batt, "Current Warning [% of limit]", 90.0);

    json_object *temp = req_array(ctx, batt, "Temperature CurrentTable [dC]");
    json_object *chg = req_array(ctx, batt, "Max Charge CurrentTable [A]");
    json_object *dis = req_array(ctx, batt, "Max Discharge CurrentTable [A]");
    json_object *soc = req_array(ctx, batt, "SOC OCV-Table");
    json_object *ocv = req_array(ctx, batt, "Voltage OCV-Table [V]");
    if (ctx->failed)
        return;

    copy_fill_array(ctx, temp, cfg->current_table_temp_c,
                    BMS_TEMP_TABLE_SIZE, "Temperature CurrentTable [dC]");
    copy_fill_array(ctx, chg, cfg->current_table_charge_a,
                    BMS_TEMP_TABLE_SIZE, "Max Charge CurrentTable [A]");
    copy_fill_array(ctx, dis, cfg->current_table_discharge_a,
                    BMS_TEMP_TABLE_SIZE, "Max Discharge CurrentTable [A]");
    copy_fill_array(ctx, soc, cfg->soc_ocv_soc, BMS_SOC_TABLE_SIZE,
                    "SOC OCV-Table");
    copy_fill_array(ctx, ocv, cfg->soc_ocv_voltage, BMS_SOC_TABLE_SIZE,
                    "Voltage OCV-Table [V]");

    /* Kriterien für den vollen Ladeendpunkt. */
    cfg->soc_full_cell_voltage_v = (float)get_double_opt(
        ctx, batt, "SOC Full Cell Voltage [V]", BMS_SOC_FULL_CELL_VOLTAGE_V);
    cfg->soc_full_charge_current_a = (float)get_double_opt(
        ctx, batt, "SOC Full Charge Current [A]",
        cfg->nominal_capacity_ah * BMS_SOC_FULL_CHARGE_CURRENT_RATIO);
    cfg->soc_full_hold_s = (float)get_double_opt(
        ctx, batt, "SOC Full Hold Time [s]", BMS_SOC_FULL_HOLD_S);
    json_object *soc_temp = NULL;
    if (json_object_object_get_ex(batt, "SOC Full Temperature Range [degC]",
                                  &soc_temp) && soc_temp) {
        if (json_object_get_type(soc_temp) != json_type_array ||
            json_object_array_length(soc_temp) != 2) {
            fail(ctx, "'SOC Full Temperature Range [degC]' braucht 2 Werte");
            return;
        }
        cfg->soc_full_min_temp_c = (float)arr_dbl(
            ctx, soc_temp, 0, "SOC Full Temperature Range [degC]");
        cfg->soc_full_max_temp_c = (float)arr_dbl(
            ctx, soc_temp, 1, "SOC Full Temperature Range [degC]");
    } else {
        cfg->soc_full_min_temp_c = BMS_SOC_FULL_MIN_TEMP_C;
        cfg->soc_full_max_temp_c = BMS_SOC_FULL_MAX_TEMP_C;
    }
}

static void parse_hardware(bctx *ctx, json_object *hw, json_object *user,
                           bms_pack_config *cfg)
{
    double max_current = get_double_req(ctx, hw, "Max Current [A]");
    double reduced = get_double_req(ctx, hw, "Max Current reduced [A]");
    cfg->max_charge_current_a = (float)get_double_opt(
        ctx, hw, "Max Charge Current [A]", max_current);
    cfg->max_discharge_current_a = (float)get_double_opt(
        ctx, hw, "Max Discharge Current [A]", max_current);
    cfg->reduced_charge_current_a = (float)get_double_opt(
        ctx, hw, "Reduced Charge Current [A]", reduced);
    cfg->reduced_discharge_current_a = (float)get_double_opt(
        ctx, hw, "Reduced Discharge Current [A]", reduced);
    cfg->precharge_max_i2t =
        (float)get_double_req(ctx, hw, "Precharge Resistor I2t");
    cfg->precharge_decay_per_s =
        (float)get_double_req(ctx, hw, "Precharge Resistor I2t Decay");
    cfg->precharge_timeout_s =
        (float)get_double_opt(ctx, hw, "Precharge Timeout [s]", 30.0);
    cfg->precharge_delta_voltage_v =
        (float)get_double_opt(ctx, hw, "Precharge Delta Voltage [V]", 1.0);
    cfg->balancer_resistance_ohm =
        (float)get_double_opt(ctx, hw, "Balancer Resistor [Ohm]", 0.0);

    json_object *ntc = req_array(ctx, hw, "NTC Polynom");
    if (ctx->failed)
        return;
    if (json_object_array_length(ntc) != BMS_NTC_POLY_SIZE) {
        fail(ctx, "'NTC Polynom' muss %u Koeffizienten haben",
             BMS_NTC_POLY_SIZE);
        return;
    }
    for (unsigned i = 0; i < BMS_NTC_POLY_SIZE; i++)
        cfg->ntc_polynomial[i] = arr_dbl(ctx, ntc, i, "NTC Polynom");

    double shunt = get_double_req(ctx, hw, "Shunt Resistance");
    double period = get_double_req(ctx, user, "CADC Period [ms]");
    int amp = get_int_req(ctx, user, "Shunt amplification fast current");
    if (ctx->failed)
        return;
    if (shunt <= 0.0f ||
        (period != 62.5 && period != 125.0 && period != 250.0) || amp <= 0) {
        fail(ctx, "Shunt/CADC-Parameter ungueltig");
        return;
    }
    double divisor = (period / 62.5) * 8000.0;
    cfg->cadc_current_factor_a =
        (float)((250.0 / divisor) * 1e-3 / shunt);
    cfg->vadc_current_factor_a =
        (float)(200e-6 / (double)amp / shunt);
}

static void parse_pack(bctx *ctx, json_object *pack_json,
                       bms_pack_config *cfg, uint32_t index)
{
    bms_config_pack_defaults(cfg);

    json_object *batt = req_obj(ctx, pack_json, "Battery Configuration");
    json_object *user = req_obj(ctx, pack_json, "User Configuration");
    json_object *hw = req_obj(ctx, pack_json, "Hardware Configuration");
    if (ctx->failed)
        return;

    const char *name = get_string_opt(ctx, pack_json, "name", NULL);
    if (name)
        bms_strlcpy(cfg->name, name, sizeof(cfg->name));
    else
        snprintf(cfg->name, sizeof(cfg->name), "String %u", index + 1);
    cfg->afe_index = (uint32_t)get_int_opt(ctx, pack_json, "afe_index",
                                           (int)index);

    parse_battery(ctx, batt, cfg);
    if (ctx->failed)
        return;
    parse_hardware(ctx, hw, user, cfg);
    if (ctx->failed)
        return;

    json_object *raw = opt_obj(ctx, pack_json, "AFE Registers");
    if (raw)
        build_raw_registers(ctx, raw, cfg);
    else
        build_userconf(ctx, user, hw, cfg);

    parse_calibration(ctx, opt_obj(ctx, pack_json, "Calibration"),
                      &cfg->calibration);
}

static void parse_system(bctx *ctx, json_object *root, bms_global_config *global)
{
    bms_config_global_defaults(global);
    json_object *sys = opt_obj(ctx, root, "system");
    if (!sys)
        return;

    global->cycle_time_ms = (uint32_t)get_int_opt(
        ctx, sys, "cycle_time_ms", (int)global->cycle_time_ms);
    global->persist_interval_s = (uint32_t)get_int_opt(
        ctx, sys, "persist_interval_s", (int)global->persist_interval_s);
    global->max_consecutive_spi_errors = (uint32_t)get_int_opt(
        ctx, sys, "max_consecutive_spi_errors",
        (int)global->max_consecutive_spi_errors);
    global->measurement_sum_tolerance_v = (float)get_double_opt(
        ctx, sys, "measurement_sum_tolerance_v",
        global->measurement_sum_tolerance_v);
    global->max_total_discharge_current_a = (float)get_double_opt(
        ctx, sys, "max_total_discharge_current_a",
        global->max_total_discharge_current_a);

    const char *state_dir = get_string_opt(ctx, sys, "state_dir", NULL);
    if (state_dir)
        bms_strlcpy(global->state_dir, state_dir, sizeof(global->state_dir));
    const char *shm = get_string_opt(ctx, sys, "shm_name", NULL);
    if (shm)
        bms_strlcpy(global->shm_name, shm, sizeof(global->shm_name));
    const char *mon = get_string_opt(ctx, sys, "monitor_socket", NULL);
    if (mon)
        bms_strlcpy(global->monitor_socket, mon,
                    sizeof(global->monitor_socket));

    json_object *spi = opt_obj(ctx, sys, "spi");
    if (spi) {
        const char *dev = get_string_opt(ctx, spi, "device", NULL);
        if (dev)
            bms_strlcpy(global->spi_device, dev, sizeof(global->spi_device));
        global->spi_speed_hz = (uint32_t)get_int_opt(
            ctx, spi, "speed_hz", (int)global->spi_speed_hz);
        global->spi_mode = (uint32_t)get_int_opt(ctx, spi, "mode",
                                                 (int)global->spi_mode);
    }

    json_object *gpio = opt_obj(ctx, sys, "gpio");
    if (gpio) {
        const char *chip = get_string_opt(ctx, gpio, "chip", NULL);
        if (chip)
            bms_strlcpy(global->gpio_chip, chip, sizeof(global->gpio_chip));
        const char *alert_chip = get_string_opt(ctx, gpio, "alert_chip", NULL);
        if (alert_chip)
            bms_strlcpy(global->alert_chip, alert_chip,
                        sizeof(global->alert_chip));
        json_object *pins = NULL;
        if (json_object_object_get_ex(gpio, "cs_pins", &pins) && pins) {
            if (json_object_get_type(pins) != json_type_array) {
                fail(ctx, "'gpio.cs_pins' muss ein Array sein");
                return;
            }
            size_t n = json_object_array_length(pins);
            if (n > BMS_MAX_PACKS) {
                fail(ctx, "zu viele CS-Pins");
                return;
            }
            global->cs_pin_count = (uint32_t)n;
            for (size_t i = 0; i < n; i++) {
                json_object *item = json_object_array_get_idx(pins, i);
                if (!item || json_object_get_type(item) != json_type_int) {
                    fail(ctx, "gpio.cs_pins[%zu] muss eine Ganzzahl sein", i);
                    return;
                }
                global->cs_pins[i] =
                    (uint32_t)json_object_get_int(item);
            }
        }
        json_object *alert = NULL;
        if (json_object_object_get_ex(gpio, "alert_pins", &alert) && alert) {
            if (json_object_get_type(alert) != json_type_array) {
                fail(ctx, "'gpio.alert_pins' muss ein Array sein");
                return;
            }
            size_t n = json_object_array_length(alert);
            if (n > BMS_MAX_PACKS) {
                fail(ctx, "zu viele ALERT-Pins");
                return;
            }
            global->alert_pin_count = (uint32_t)n;
            for (size_t i = 0; i < n; i++) {
                json_object *item = json_object_array_get_idx(alert, i);
                if (!item || json_object_get_type(item) != json_type_int) {
                    fail(ctx, "gpio.alert_pins[%zu] muss eine Ganzzahl sein", i);
                    return;
                }
                global->alert_pins[i] =
                    (uint32_t)json_object_get_int(item);
            }
        }
    }

    json_object *adc = opt_obj(ctx, sys, "bus_adc");
    if (adc) {
        const char *path = get_string_opt(ctx, adc, "iio_path", NULL);
        if (path)
            bms_strlcpy(global->iio_path, path, sizeof(global->iio_path));
        global->bus_voltage_gain = (float)get_double_opt(
            ctx, adc, "gain", global->bus_voltage_gain);
        global->bus_voltage_offset = (float)get_double_opt(
            ctx, adc, "offset", global->bus_voltage_offset);
        global->bus_voltage_min = (float)get_double_opt(
            ctx, adc, "min_voltage", global->bus_voltage_min);
        global->bus_voltage_max = (float)get_double_opt(
            ctx, adc, "max_voltage", global->bus_voltage_max);
    }

    json_object *diag = opt_obj(ctx, sys, "diagnostics");
    if (diag) {
        global->diag_wire_break_delta_lsb = (uint32_t)get_int_opt(
            ctx, diag, "wire_break_delta",
            (int)global->diag_wire_break_delta_lsb);
    }

    json_object *mqtt = opt_obj(ctx, sys, "mqtt");
    if (mqtt) {
        global->mqtt_enabled = (uint32_t)get_bool_opt(
            ctx, mqtt, "enabled", (int)global->mqtt_enabled);
        global->mqtt_port = (uint32_t)get_int_opt(
            ctx, mqtt, "port", (int)global->mqtt_port);
        global->mqtt_interval_s = (uint32_t)get_int_opt(
            ctx, mqtt, "interval_s", (int)global->mqtt_interval_s);
        global->mqtt_timeout_ms = (uint32_t)get_int_opt(
            ctx, mqtt, "timeout_ms", (int)global->mqtt_timeout_ms);
        global->mqtt_reconnect_s = (uint32_t)get_int_opt(
            ctx, mqtt, "reconnect_s", (int)global->mqtt_reconnect_s);
        global->mqtt_batch_rows = (uint32_t)get_int_opt(
            ctx, mqtt, "batch_rows", (int)global->mqtt_batch_rows);

        const char *s = get_string_opt(ctx, mqtt, "host", NULL);
        if (s)
            bms_strlcpy(global->mqtt_host, s, sizeof(global->mqtt_host));
        s = get_string_opt(ctx, mqtt, "client_id", NULL);
        if (s)
            bms_strlcpy(global->mqtt_client_id, s,
                        sizeof(global->mqtt_client_id));
        s = get_string_opt(ctx, mqtt, "topic", NULL);
        if (s)
            bms_strlcpy(global->mqtt_topic, s, sizeof(global->mqtt_topic));
        s = get_string_opt(ctx, mqtt, "user", NULL);
        if (s)
            bms_strlcpy(global->mqtt_user, s, sizeof(global->mqtt_user));
        s = get_string_opt(ctx, mqtt, "password", NULL);
        if (s)
            bms_strlcpy(global->mqtt_password, s,
                        sizeof(global->mqtt_password));
    }
}

int bms_json_load(const char *path, bms_global_config *global,
                  bms_pack_config **packs, uint32_t *pack_count, char *err,
                  size_t err_len)
{
    bctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.err = err;
    ctx.err_len = err_len;

    if (!path || !global || !packs || !pack_count)
        return BMS_ERR_ARG;
    *packs = NULL;
    *pack_count = 0;
    if (err && err_len)
        err[0] = '\0';

    json_object *root = json_object_from_file(path);
    if (!root) {
        snprintf(err, err_len, "'%s' nicht lesbar oder kein gueltiges JSON",
                 path);
        return BMS_ERR_IO;
    }

    parse_system(&ctx, root, global);

    json_object *pack_arr = req_array(&ctx, root, "packs");
    if (ctx.failed) {
        json_object_put(root);
        return BMS_ERR_FORMAT;
    }
    size_t n = json_object_array_length(pack_arr);
    if (n == 0 || n > BMS_MAX_PACKS) {
        fail(&ctx, "1..%u Packs erforderlich", BMS_MAX_PACKS);
        json_object_put(root);
        return BMS_ERR_RANGE;
    }

    bms_pack_config *result = calloc(BMS_MAX_PACKS, sizeof(*result));
    if (!result) {
        json_object_put(root);
        snprintf(err, err_len, "Speicher fehlt");
        return BMS_ERR_NOMEM;
    }

    json_object *defaults = opt_obj(&ctx, root, "pack_defaults");
    for (size_t i = 0; i < n && !ctx.failed; i++) {
        json_object *entry = json_object_array_get_idx(pack_arr, i);
        if (!entry || json_object_get_type(entry) != json_type_object) {
            fail(&ctx, "packs[%zu] muss ein Objekt sein", i);
            break;
        }
        json_object *merged = NULL;
        if (defaults) {
            if (json_object_deep_copy(defaults, &merged, NULL) != 0) {
                fail(&ctx, "pack_defaults nicht kopierbar");
                break;
            }
        } else {
            merged = json_object_new_object();
        }
        merge_json(merged, entry);
        parse_pack(&ctx, merged, &result[i], (uint32_t)i);
        json_object_put(merged);
        if (ctx.failed)
            break;
        char verr[192];
        if (bms_config_validate_pack(&result[i], verr, sizeof(verr)) !=
            BMS_OK) {
            fail(&ctx, "Pack %zu ('%s'): %s", i + 1, result[i].name, verr);
            break;
        }
    }

    global->pack_count = (uint32_t)n;
    if (!ctx.failed) {
        char verr[192];
        if (bms_config_validate_global(global, verr, sizeof(verr)) != BMS_OK)
            fail(&ctx, "globale Konfiguration: %s", verr);
        else if (bms_config_validate_balancing(result, (uint32_t)n, verr,
                                               sizeof(verr)) != BMS_OK)
            fail(&ctx, "Balancing-Konfiguration: %s", verr);
    }

    json_object_put(root);
    if (ctx.failed) {
        free(result);
        return BMS_ERR_FORMAT;
    }

    *packs = result;
    *pack_count = (uint32_t)n;
    return BMS_OK;
}
