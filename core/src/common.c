#include "bms/common.h"

#include <stdio.h>
#include <string.h>

#include "bms/util.h"

static const char *const s_fault_names[32] = {
#define BMS_X(name, bit) [bit] = #name,
    BMS_FAULT_BITS(BMS_X)
#undef BMS_X
};

static const char *const s_warning_names[32] = {
#define BMS_X(name, bit) [bit] = #name,
    BMS_WARNING_BITS(BMS_X)
#undef BMS_X
};

const char *bms_fault_name(unsigned bit)
{
    return bit < 32 ? s_fault_names[bit] : NULL;
}

const char *bms_warning_name(unsigned bit)
{
    return bit < 32 ? s_warning_names[bit] : NULL;
}

const char *bms_afe_state_name(bms_afe_state state)
{
    switch (state) {
    case BMS_AFE_DISABLED:
        return "DISABLED";
    case BMS_AFE_PROBE:
        return "PROBE";
    case BMS_AFE_CONFIGURE:
        return "CONFIGURE";
    case BMS_AFE_DIAGNOSE:
        return "DIAGNOSE";
    case BMS_AFE_RUN:
        return "RUN";
    case BMS_AFE_FAULT:
        return "FAULT";
    default:
        return "?";
    }
}

const char *bms_power_state_name(bms_power_state state)
{
    switch (state) {
    case BMS_POWER_OFF:
        return "OFF";
    case BMS_POWER_PRECHARGE:
        return "PRECHARGE";
    case BMS_POWER_ON:
        return "ON";
    case BMS_POWER_FAULT:
        return "FAULT";
    default:
        return "?";
    }
}

void bms_format_faults(uint32_t mask, char *buf, size_t len)
{
    bms_format_bits(mask, bms_fault_name, buf, len);
}

void bms_format_warnings(uint32_t mask, char *buf, size_t len)
{
    bms_format_bits(mask, bms_warning_name, buf, len);
}
