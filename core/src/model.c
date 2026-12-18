#include "bms/model.h"

#include <math.h>
#include <string.h>

/* Ein String trägt nur dann zum Summenstrom bei, wenn seine Messung gültig
 * ist und der Leistungspfad tatsächlich geschlossen ist. Ohne diese Prüfung
 * zählen eingefrorene Ströme aus Probe/Konfiguration/Diagnose oder aus einem
 * bereits abgeschalteten String mit und lösen das Gesamtentladelimit
 * fälschlich aus. */
static int pack_carries_current(const bms_pack_pdo *p)
{
    if (!p->valid || !isfinite(p->current))
        return 0;
    if (p->afe_state != BMS_AFE_RUN)
        return 0;
    if (p->power_state == BMS_POWER_OFF || p->power_state == BMS_POWER_FAULT)
        return 0;
    return (p->mosfet_status & (BMS_MOS_DSG | BMS_MOS_CHG | BMS_MOS_PRE)) != 0;
}

/* Ein String, der nicht OFF ist, aber keine gueltige Messung liefert, laesst
 * seinen Leistungspfad nicht mehr sicher schliessen und oeffnen: nach einem
 * Kommunikationsfehler bleiben die MOS bis zum AFE-Watchdog (~3 s) offen.
 * Sein Strom ist dann unbekannt und darf nicht als 0 in die Summe eingehen. */
static int pack_current_known(const bms_pack_pdo *p)
{
    if (p->power_state == BMS_POWER_OFF)
        return 1; /* Ausgaenge aus: kein Strompfad, exakt 0 A. */
    return p->valid && isfinite(p->current);
}

int bms_model_current_known(const bms_pack_pdo *packs, uint32_t pack_count)
{
    if (!packs)
        return 1;
    if (pack_count > BMS_MAX_PACKS)
        pack_count = BMS_MAX_PACKS;
    for (uint32_t i = 0; i < pack_count; i++) {
        if (!pack_current_known(&packs[i]))
            return 0;
    }
    return 1;
}

void bms_model_aggregate(bms_shm_header *hdr, const bms_pack_pdo *packs,
                         uint32_t pack_count)
{
    float capacity_sum = 0.0f;
    float soc_weighted = 0.0f;
    float voltage_sum = 0.0f;
    float current_sum = 0.0f;
    float power_sum = 0.0f;
    uint32_t faulted = 0;
    uint32_t valid = 0;

    if (!hdr)
        return;
    if (pack_count > BMS_MAX_PACKS)
        pack_count = BMS_MAX_PACKS;

    for (uint32_t i = 0; i < pack_count; i++) {
        const bms_pack_pdo *p = &packs[i];
        if (!p->valid)
            continue;
        float cap = p->total_capacity_ah > 0.0f ? p->total_capacity_ah
                                                : p->available_capacity_ah;
        if (cap <= 0.0f)
            cap = 1.0f;
        capacity_sum += cap;
        soc_weighted += p->soc * cap;
        voltage_sum += p->pack_voltage;
        if (pack_carries_current(p)) {
            current_sum += p->current;
            power_sum += p->pack_voltage * p->current;
        }
        valid++;
        if (p->faults)
            faulted++;
    }

    hdr->pack_count = pack_count;
    hdr->total_current = current_sum;
    hdr->total_current_valid = (uint32_t)bms_model_current_known(packs, pack_count);
    hdr->total_voltage = valid ? voltage_sum / (float)valid : 0.0f;
    hdr->total_soc = capacity_sum > 0.0f ? soc_weighted / capacity_sum : 0.0f;
    hdr->total_power_w = power_sum;
    hdr->packs_with_faults = faulted;
}

float bms_model_total_discharge_current(const bms_pack_pdo *packs,
                                        uint32_t pack_count)
{
    float net_current = 0.0f;

    if (!packs)
        return 0.0f;
    if (pack_count > BMS_MAX_PACKS)
        pack_count = BMS_MAX_PACKS;

    /* Nur Strings mit geschlossenem Leistungspfad zählen; das entspricht der
     * Summenbildung in bms_model_aggregate(). Ein String in Probe,
     * Konfiguration, Diagnose oder FAULT hat keinen Strompfad, auch wenn
     * sein letzter Messwert noch im PDO steht. */
    for (uint32_t i = 0; i < pack_count; i++) {
        const bms_pack_pdo *p = &packs[i];
        if (pack_carries_current(p))
            net_current += p->current;
    }

    return net_current < 0.0f ? -net_current : 0.0f;
}
