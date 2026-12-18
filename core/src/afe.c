#include "bms/afe.h"

#include <math.h>
#include <string.h>

#include "bms/util.h"

void bms_pb7170_prepare_read(uint8_t addr, uint8_t count, uint8_t *tx,
                            size_t *tx_len)
{
    if (!tx || !tx_len)
        return;
    if (count == 0)
        count = 1;
    if (count > 32)
        count = 32;
    tx[0] = (uint8_t)((addr & 0x7Fu) << 1);
    tx[1] = (uint8_t)(((count - 1u) & 0x1Fu) | (addr & 0x80u));
    *tx_len = 2u + (size_t)count * 2u + 1u;
}

int bms_pb7170_decode_read(const uint8_t *tx, const uint8_t *rx,
                           size_t frame_len, uint16_t *out, uint8_t count)
{
    uint8_t frame[PB7170_SPI_MAX_FRAME];

    if (!tx || !rx || !out || count == 0 || count > 32)
        return BMS_ERR_ARG;
    if (frame_len != 2u + (size_t)count * 2u + 1u ||
        frame_len > sizeof(frame))
        return BMS_ERR_ARG;

    memcpy(frame, rx, frame_len);
    /* Das AFE spiegelt den Kommandokopf nicht zwingend; für die CRC zählen
     * laut Datenblatt die gesendeten Headerbytes. */
    frame[0] = tx[0];
    frame[1] = tx[1];
    if (bms_crc8(frame, frame_len) != 0)
        return BMS_ERR_CRC;

    for (uint8_t i = 0; i < count; i++) {
        out[i] = (uint16_t)(((uint16_t)rx[2u + (size_t)i * 2u] << 8) |
                            rx[3u + (size_t)i * 2u]);
    }
    return BMS_OK;
}

void bms_pb7170_prepare_write(uint8_t addr, uint16_t value, uint8_t *tx,
                              size_t *tx_len)
{
    if (!tx || !tx_len)
        return;
    tx[0] = (uint8_t)(((addr & 0x7Fu) << 1) | 1u);
    tx[1] = (uint8_t)(value >> 8);
    tx[2] = (uint8_t)(value & 0xFFu);
    tx[3] = bms_crc8(tx, 3);
    *tx_len = 4;
}

/* Lesetransaktion mit Wiederholung: Ein CRC- oder Formatfehler bedeutet,
 * dass der Frame unterwegs beschaedigt wurde - ein erneuter Transfer liefert
 * meist saubere Daten. Kernel-Fehler (BMS_ERR_IO) werden nicht wiederholt,
 * sie sind kein Uebertragungsproblem. */
#define AFE_READ_ATTEMPTS 3u

static int afe_read(const bms_afe_transport *t, uint32_t pack, uint8_t addr,
                    uint16_t *out, uint8_t count)
{
    int rc = BMS_ERR_CRC;
    for (unsigned attempt = 0; attempt < AFE_READ_ATTEMPTS; attempt++) {
        rc = t->read(t->ctx, pack, addr, out, count);
        if (rc != BMS_ERR_CRC && rc != BMS_ERR_FORMAT)
            break;
    }
    return rc;
}

int bms_afe_probe(const bms_afe_transport *t, uint32_t pack,
                  uint32_t *top_status)
{
    uint16_t value = 0;
    if (!t || !t->read)
        return BMS_ERR_ARG;
    if (t->select && t->select(t->ctx, pack) != 0)
        return BMS_ERR_IO;
    int rc = afe_read(t, pack, PB7170_REG_TOP_STATUS, &value, 1);
    if (rc != BMS_OK)
        return rc;
    if (top_status)
        *top_status = value;
    /* TOP_STATUS[14:13] = PWR_STATE: 0x2 = Selbsttest laeuft, 0x3 = fertig.
     * Die uebrigen Bits (u. a. CHIP_STATE) duerfen variieren. */
    return ((value >> 13) & 0x3u) == 0x3u ? BMS_OK : BMS_ERR_UNAVAILABLE;
}

int bms_afe_safe(const bms_afe_transport *t, uint32_t pack)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    /* Alle drei Sperren unabhaengig schreiben: Scheitert ein Zugriff, muss
     * der Balancer trotzdem abgeschaltet werden. Gemeldet wird der erste
     * Fehler. */
    int rc = t->write(t->ctx, pack, PB7170_REG_MOS_TRIG, 0);
    int rc_bal = t->write(t->ctx, pack, PB7170_REG_BLSWEN, 0);
    int rc_cmd = t->write(t->ctx, pack, PB7170_REG_BLSW_CMD, 0);
    if (rc == BMS_OK)
        rc = rc_bal;
    if (rc == BMS_OK)
        rc = rc_cmd;
    return rc;
}

int bms_afe_write_config(const bms_afe_transport *t, uint32_t pack,
                         const bms_pack_config *cfg)
{
    if (!t || !t->write || !cfg)
        return BMS_ERR_ARG;
    int rc = t->write(t->ctx, pack, PB7170_REG_LOCK_USER, 0x95);
    if (rc != BMS_OK)
        return rc;
    for (uint32_t i = 0; i < cfg->register_count; i++) {
        rc = t->write(t->ctx, pack, cfg->registers[i].address,
                      cfg->registers[i].value);
        if (rc != BMS_OK)
            break;
    }
    int lock_rc = t->write(t->ctx, pack, PB7170_REG_LOCK_USER, 0x00);
    return rc != BMS_OK ? rc : lock_rc;
}

int bms_afe_verify_config(const bms_afe_transport *t, uint32_t pack,
                          const bms_pack_config *cfg)
{
    if (!t || !t->read || !cfg)
        return BMS_ERR_ARG;
    for (uint32_t i = 0; i < cfg->register_count; i++) {
        uint16_t value = 0;
        int rc = afe_read(t, pack, cfg->registers[i].address, &value, 1);
        if (rc != BMS_OK)
            return rc;
        if (value != cfg->registers[i].value)
            return BMS_ERR_FORMAT;
    }
    return BMS_OK;
}

int bms_afe_clear_alerts(const bms_afe_transport *t, uint32_t pack)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    int rc = t->write(t->ctx, pack, PB7170_REG_ALRT_FLG0, 0xFFFF);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, PB7170_REG_ALRT_FLG1, 0xFFFF);
    /* ALRT_STAT0[15] (SLP) und [14] (RST) sind Write-1-to-Clear. Die
     * Schutz-Zustandsbits [5:0] (PVDD, OV, UV, SCD, OCD, OCC) haben ebenfalls
     * Write-1-to-Clear: Laut Datenblatt (10.8) verlaesst der AFE einen
     * Schutz-Zustand erst, wenn die Software ihn zuruecknimmt; das Loeschen
     * hier ist diese Ruecknahme. */
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, PB7170_REG_ALRT_STAT0,
                      0xC000u | (uint16_t)PB7170_STAT0_PROT_MASK);
    /* ALRT_STAT1[15] (Taktfehler) ist ebenfalls Write-1-to-Clear; die
     * uebrigen STAT1-Bits sind schreibgeschuetzt. */
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, PB7170_REG_ALRT_STAT1, 0x8000);
    return rc;
}

int bms_afe_ack_flags(const bms_afe_transport *t, uint32_t pack,
                      uint16_t flags0, uint16_t flags1)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    int rc = BMS_OK;
    if (flags0 != 0)
        rc = t->write(t->ctx, pack, PB7170_REG_ALRT_FLG0, flags0);
    if (rc == BMS_OK && flags1 != 0)
        rc = t->write(t->ctx, pack, PB7170_REG_ALRT_FLG1, flags1);
    return rc;
}

int bms_afe_enable_watchdog(const bms_afe_transport *t, uint32_t pack)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    return t->write(t->ctx, pack, PB7170_REG_WDT_CTRL,
                    PB7170_WDT_CTRL_ACTIVE);
}

int bms_afe_read_status(const bms_afe_transport *t, uint32_t pack,
                        bms_afe_status *out)
{
    uint16_t data[PB7170_STATUS_COUNT];
    if (!t || !t->read || !out)
        return BMS_ERR_ARG;
    int rc = afe_read(t, pack, PB7170_REG_STATUS_MISC, data,
                      PB7170_STATUS_COUNT);
    if (rc != BMS_OK)
        return rc;
    out->status_misc = data[0];       /* 0x01 */
    out->alert_flags0 = data[1];      /* 0x02 */
    out->alert_flags1 = data[2];      /* 0x03 */
    out->alert_state0 = data[4];      /* 0x05 */
    out->alert_state1 = data[5];      /* 0x06 */
    out->alert_ovcell = data[6];      /* 0x07 */
    out->alert_uvcell = data[7];      /* 0x08 */
    out->alert_aux = data[9];         /* 0x0A */
    out->balancer_timer = data[14];   /* 0x0F */
    out->balancer_status = data[15];  /* 0x10 */
    return BMS_OK;
}

int bms_afe_read_measurements(const bms_afe_transport *t, uint32_t pack,
                              bms_afe_raw *out)
{
    uint16_t data[PB7170_MEASUREMENT_COUNT];
    if (!t || !t->read || !out)
        return BMS_ERR_ARG;
    int rc = afe_read(t, pack, PB7170_REG_CC0, data,
                      PB7170_MEASUREMENT_COUNT);
    if (rc != BMS_OK)
        return rc;

    memset(out, 0, sizeof(*out));
    out->cc0 = data[0];
    out->sum = data[1];
    out->vblk = data[2];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        out->cells[i] = data[3 + i];
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        out->auxin[i] = data[20 + i];
    out->temp = data[26];
    out->current = data[27];
    return BMS_OK;
}

static double ntc_to_temperature(double value, const double *poly,
                                 size_t len)
{
    double result = poly[0];
    for (size_t i = 1; i < len; i++)
        result = result * value + poly[i];
    return result;
}

static float finite_or_zero(float value)
{
    return isfinite(value) ? value : 0.0f;
}

/* Zellrohwerte sind 16 Bit mit 100 uV/LSB. Werte ab 0xE000 sind negativ
 * (Zweierkomplement), darunter liegen positive Werte bis 5,73 V. */
static int32_t pb7170_cell_raw(uint16_t raw)
{
    return raw >= 0xE000u ? (int32_t)raw - 65536 : (int32_t)raw;
}

void bms_afe_convert(const bms_afe_raw *raw, const bms_pack_config *cfg,
                     bms_afe_measurement *out)
{
    const bms_pack_calibration *cal;

    if (!raw || !cfg || !out)
        return;
    cal = &cfg->calibration;

    float current = (float)(int16_t)raw->cc0 * cfg->cadc_current_factor_a;
    out->current_raw = current;
    out->current = current * cal->current_gain + cal->current_offset;

    out->cell_sum_voltage =
        (float)raw->sum * 1.6e-3f * cal->cell_sum_gain + cal->cell_sum_offset;
    out->pack_voltage =
        (float)raw->vblk * 2.5e-3f * cal->pack_voltage_gain +
        cal->pack_voltage_offset;

    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
        /* Negative Zellspannungen sind physikalisch unmoeglich und deuten
         * auf eine offene Messleitung. Sie werden als 0 V (Unterspannung)
         * behandelt, damit kein unsinniger Overvoltage-Alarm entsteht. */
        float v = (float)pb7170_cell_raw(raw->cells[i]) * 100e-6f;
        if (v < 0.0f)
            v = 0.0f;
        out->cells[i] = v * cal->cell_gain[i] + cal->cell_offset[i];
    }
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++) {
        double t = ntc_to_temperature((double)raw->auxin[i],
                                      cfg->ntc_polynomial,
                                      BMS_NTC_POLY_SIZE);
        out->ntc[i] = (float)(t * (double)cal->ntc_gain[i] +
                              (double)cal->ntc_offset[i]);
    }

    float die = (25437.0f - (float)raw->temp) / 59.17f - 64.5f;
    out->die_temperature = die * cal->die_temp_gain + cal->die_temp_offset;

    /* Bit 15 = Laderichtung (1 = laden), Bits 14:0 = Betrag.
     * CURRENT[14:12] == 0b111 kennzeichnet "kein Strom". */
    float fast = 0.0f;
    if ((raw->current & 0x7000u) != 0x7000u) {
        fast = (float)(raw->current & 0x7FFFu) * cfg->vadc_current_factor_a;
        if ((raw->current & 0x8000u) == 0)
            fast = -fast;
    }
    out->fast_current_raw = fast;
    out->fast_current = fast * cal->fast_current_gain + cal->fast_current_offset;

    out->current = finite_or_zero(out->current);
    out->fast_current = finite_or_zero(out->fast_current);
    out->current_raw = finite_or_zero(out->current_raw);
    out->fast_current_raw = finite_or_zero(out->fast_current_raw);
    out->pack_voltage = finite_or_zero(out->pack_voltage);
    out->cell_sum_voltage = finite_or_zero(out->cell_sum_voltage);
    out->die_temperature = finite_or_zero(out->die_temperature);
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        out->cells[i] = finite_or_zero(out->cells[i]);
    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
        out->ntc[i] = finite_or_zero(out->ntc[i]);
}

int bms_afe_set_mos(const bms_afe_transport *t, uint32_t pack, uint32_t bits)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    return t->write(t->ctx, pack, PB7170_REG_MOS_TRIG,
                    (uint16_t)(bits & (BMS_MOS_PRE | BMS_MOS_CHG | BMS_MOS_DSG)));
}

int bms_afe_set_balancing(const bms_afe_transport *t, uint32_t pack,
                          uint16_t mask, uint16_t timer_units)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    int rc = t->write(t->ctx, pack, PB7170_REG_BLSWEN, mask);
    if (rc != BMS_OK)
        return rc;
    return t->write(t->ctx, pack, PB7170_REG_BLSW_CMD, timer_units);
}

int bms_afe_diag_unlock(const bms_afe_transport *t, uint32_t pack)
{
    return (t && t->write) ? t->write(t->ctx, pack, PB7170_REG_LOCK_DEBUG, 0xA8)
                           : BMS_ERR_ARG;
}

int bms_afe_diag_pullup(const bms_afe_transport *t, uint32_t pack)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    /* C15..C0 ueber CFG0, C17/C16 ueber CFG2[3:2]. Fuer 16s sind beide
     * oberen Pins aktiviert (C17 ist per AUX_EN[8]=0 abgeschaltet). */
    int rc = t->write(t->ctx, pack, 0x50, 0xFFFF);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, 0x51, 0x0000);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, 0x52, 0x000C);
    return rc;
}

int bms_afe_diag_pulldown(const bms_afe_transport *t, uint32_t pack)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    int rc = t->write(t->ctx, pack, 0x50, 0x0000);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, 0x51, 0xFFFF);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, 0x52, 0x0003);
    return rc;
}

int bms_afe_diag_clear(const bms_afe_transport *t, uint32_t pack)
{
    if (!t || !t->write)
        return BMS_ERR_ARG;
    int rc = t->write(t->ctx, pack, 0x50, 0x0000);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, 0x51, 0x0000);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, 0x52, 0x0000);
    if (rc == BMS_OK)
        rc = t->write(t->ctx, pack, PB7170_REG_LOCK_DEBUG, 0x0000);
    return rc;
}

/* AN2022-02: Liegt VBLK (2,5 mV/LSB) um mehr als 100 mV ueber der Summe
 * der Zellmessungen (1,6 mV/LSB), ist der oberste Abgriff zusaetzlich
 * unterbrochen. */
#define PB7170_DIAG_VBLK_SUM_THRESHOLD_UV 100000

int bms_afe_diag_read(const bms_afe_transport *t, uint32_t pack,
                      bms_afe_diag_raw *out)
{
    /* 0x84..0x96: CC0, SUM, VBLK, CELL1..CELL16 in einem Zug. */
    uint16_t data[3 + BMS_CELLS_PER_PACK];
    if (!t || !t->read || !out)
        return BMS_ERR_ARG;
    int rc = afe_read(t, pack, PB7170_REG_CC0, data,
                      (uint8_t)(3 + BMS_CELLS_PER_PACK));
    if (rc != BMS_OK)
        return rc;
    out->sum = data[1];
    out->vblk = data[2];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        out->cells[i] = data[3 + i];
    return BMS_OK;
}

uint16_t bms_afe_diag_compare(const bms_afe_diag_raw *pullup,
                              const bms_afe_diag_raw *pulldown,
                              uint32_t cell_count, uint32_t delta_lsb)
{
    uint16_t result = 0;
    if (!pullup || !pulldown)
        return 0xFFFFu;
    if (cell_count > BMS_CELLS_PER_PACK)
        cell_count = BMS_CELLS_PER_PACK;
    if (delta_lsb == 0)
        delta_lsb = 1;

    /* AN2022-02: DATA = Pull-down - Pull-up. Ein gebrochener Abgriff laesst
     * den Pull-down-Wert deutlich unter dem Pull-up-Wert liegen (DATA stark
     * negativ). Die Zelle oberhalb zeigt dann einen positiven Ausschlag.
     * Ausgewertet wird daher ein Bereich und nicht jedes Bit einzeln. */
    int32_t data[BMS_CELLS_PER_PACK];
    for (uint32_t i = 0; i < cell_count; i++)
        data[i] = pb7170_cell_raw(pulldown->cells[i]) -
                  pb7170_cell_raw(pullup->cells[i]);

    const int32_t thr = (int32_t)delta_lsb;
    uint32_t i = 0;
    while (i < cell_count) {
        if (data[i] >= -thr) {
            i++;
            continue;
        }
        result |= (uint16_t)(1u << i);
        uint32_t m = i + 1;
        while (m < cell_count) {
            if (data[m] > 0) {
                /* Endbedingung: die naechste Zelle ist entweder normal oder
                 * selbst stark negativ (naechster Bruchbereich). */
                if (m + 1u >= cell_count)
                    break;
                int32_t next = data[m + 1u];
                if ((next > -thr && next < thr) || next < -thr)
                    break;
            }
            result |= (uint16_t)(1u << m);
            m++;
        }
        i = m + 1u;
    }

    /* Zusatzbedingung fuer den obersten Abgriff (C17 bzw. C16 bei 16s). */
    int32_t diff_uv = (int32_t)pulldown->vblk * 2500 -
                      (int32_t)pulldown->sum * 1600;
    if (diff_uv > PB7170_DIAG_VBLK_SUM_THRESHOLD_UV && cell_count > 0)
        result |= (uint16_t)(1u << (cell_count - 1u));

    return result;
}
