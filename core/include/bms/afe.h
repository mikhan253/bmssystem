#ifndef BMS_AFE_H
#define BMS_AFE_H

#include <stddef.h>
#include <stdint.h>

#include "bms/common.h"
#include "bms/config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registeradressen des PB7170 (Auszug). */
#define PB7170_REG_TOP_STATUS 0x00
#define PB7170_REG_STATUS_MISC 0x01
#define PB7170_REG_ALRT_FLG0 0x02
#define PB7170_REG_ALRT_FLG1 0x03
#define PB7170_REG_ALRT_STAT0 0x05
#define PB7170_REG_ALRT_STAT1 0x06
#define PB7170_REG_ALRT_OVCELL 0x07
#define PB7170_REG_ALRT_UVCELL 0x08
#define PB7170_REG_BLSWEN 0x0C
#define PB7170_REG_BLSW_CMD 0x0F
#define PB7170_REG_BLSW_STAT 0x10
#define PB7170_REG_WDT_CTRL 0x11
#define PB7170_WDT_CTRL_ACTIVE 0x020Bu /* Watchdog aktiv, ca. 3 s */
#define PB7170_REG_MOS_TRIG 0x13
#define PB7170_REG_LOCK_DEBUG 0x43
#define PB7170_REG_LOCK_USER 0x45
#define PB7170_REG_CC0 0x84
#define PB7170_REG_SUM 0x85
#define PB7170_REG_VBLK 0x86
#define PB7170_REG_CELL1 0x87
#define PB7170_REG_AUXIN1 0x98
#define PB7170_REG_TEMP 0x9E
#define PB7170_REG_CURRENT 0x9F

#define PB7170_MEASUREMENT_COUNT 28u
#define PB7170_STATUS_COUNT 16u
#define PB7170_SPI_MAX_FRAME 68u
#define PB7170_TOP_STATUS_POWERUP 0x6000u

/* ALRT_STAT0[14]: der AFE wurde zurueckgesetzt und hat seine Konfiguration
 * verloren. Write-1-to-Clear; wird beim Neukonfigurieren mit geloescht. */
#define PB7170_ALRT_STAT0_RST 0x4000u

/* ALRT_FLG0[12]: Ladeverbot bei tiefentladener Zelle. Das Flag haelt den
 * Ladepfad gesperrt, bis es quittiert wird - der Daemon loescht es deshalb
 * nicht automatisch mit den uebrigen Ereignis-Flags. */
#define PB7170_ALRT_FLG0_LV 0x1000u

/* Live-Schutzbits in ALRT_STAT0/ALRT_STAT1. Solange eines davon gesetzt ist,
 * fuehrt der AFE eine Schutzbedingung aktiv aus; Ereignis-Flags duerfen dann
 * nicht geloescht werden. Reset/Sleep, der Balancer-Status und reservierte
 * Bits gehoeren nicht dazu. */
#define PB7170_STAT0_PROT_MASK 0x003Fu /* OCC, OCD, SCD, UV, OV, PVDD */
#define PB7170_STAT1_PROT_MASK 0x87FFu /* VREF..BOV (Bits 0..10) und CLK */

/* Ereignis-Flags, deren Fehler selbstheilend ist (Zell-/Pack-Spannungen,
 * Die-Temperatur, Balancer- und Messereignisse). Nur diese darf der Daemon
 * automatisch loeschen. Harte Flags (Ueberstrom, Kurzschluss, Watchdog,
 * externe Schutzausloesung, PVDD, Zellabgleich, AUXIN, SPI, FLG_LV) bleiben
 * bis zur Quittierung stehen. */
#define PB7170_FLG0_AUTO_ACK 0xEC78u /* BLSW_TO/UV, SCHEDULE/TIM_DONE,
                                      * UV, OV, THM, CHGD, LODD */
#define PB7170_FLG1_AUTO_ACK 0x83C0u /* HT, LT, BUV, BOV, MSR_DONE */

typedef struct {
    void *ctx;
    int (*select)(void *ctx, uint32_t pack);
    int (*read)(void *ctx, uint32_t pack, uint8_t addr, uint16_t *out,
                uint8_t count);
    int (*write)(void *ctx, uint32_t pack, uint8_t addr, uint16_t value);
} bms_afe_transport;

typedef struct {
    uint16_t cc0;
    uint16_t sum;
    uint16_t vblk;
    uint16_t cells[BMS_CELLS_PER_PACK];
    uint16_t auxin[BMS_NTC_PER_PACK];
    uint16_t temp;
    uint16_t current;
} bms_afe_raw;

typedef struct {
    float current;
    float fast_current;
    float current_raw;      /* CC0 * Faktor, ohne Kalibrierung */
    float fast_current_raw; /* CURRENT[14:0] * Faktor, ohne Kalibrierung */
    float pack_voltage;
    float cell_sum_voltage;
    float cells[BMS_CELLS_PER_PACK];
    float ntc[BMS_NTC_PER_PACK];
    float die_temperature;
} bms_afe_measurement;

typedef struct {
    uint16_t status_misc;
    uint16_t alert_flags0;
    uint16_t alert_flags1;
    uint16_t alert_state0;
    uint16_t alert_state1;
    uint16_t alert_ovcell;
    uint16_t alert_uvcell;
    uint16_t alert_aux;
    uint16_t balancer_timer;
    uint16_t balancer_status;
} bms_afe_status;

/* --- SPI-Framing (pur, für Unit-Tests) ---------------------------------- */
void bms_pb7170_prepare_read(uint8_t addr, uint8_t count, uint8_t *tx,
                            size_t *tx_len);
int bms_pb7170_decode_read(const uint8_t *tx, const uint8_t *rx,
                           size_t frame_len, uint16_t *out, uint8_t count);
void bms_pb7170_prepare_write(uint8_t addr, uint16_t value, uint8_t *tx,
                              size_t *tx_len);

/* --- AFE-Operationen ---------------------------------------------------- */
int bms_afe_probe(const bms_afe_transport *t, uint32_t pack, uint32_t *top_status);
int bms_afe_safe(const bms_afe_transport *t, uint32_t pack);
int bms_afe_write_config(const bms_afe_transport *t, uint32_t pack,
                         const bms_pack_config *cfg);
int bms_afe_verify_config(const bms_afe_transport *t, uint32_t pack,
                          const bms_pack_config *cfg);
int bms_afe_clear_alerts(const bms_afe_transport *t, uint32_t pack);
/* Quittiert die angegebenen Ereignis-Flags (Write-1-to-Clear). */
int bms_afe_ack_flags(const bms_afe_transport *t, uint32_t pack,
                      uint16_t flags0, uint16_t flags1);
int bms_afe_enable_watchdog(const bms_afe_transport *t, uint32_t pack);
int bms_afe_read_status(const bms_afe_transport *t, uint32_t pack,
                        bms_afe_status *out);
int bms_afe_read_measurements(const bms_afe_transport *t, uint32_t pack,
                              bms_afe_raw *out);
void bms_afe_convert(const bms_afe_raw *raw, const bms_pack_config *cfg,
                     bms_afe_measurement *out);
int bms_afe_set_mos(const bms_afe_transport *t, uint32_t pack, uint32_t bits);
int bms_afe_set_balancing(const bms_afe_transport *t, uint32_t pack,
                          uint16_t mask, uint16_t timer_units);

/* Rohwerte der Kabelbruchdiagnose. Neben den Zellspannungen werden SUM und
 * VBLK mitgelesen, weil AN2022-02 den obersten Abgriff ueber die Differenz
 * VBLK - SUM prueft. */
typedef struct {
    uint16_t sum;
    uint16_t vblk;
    uint16_t cells[BMS_CELLS_PER_PACK];
} bms_afe_diag_raw;

/* Diagnose: Pull-up/Pull-down-Sequenz. Die Schritte müssen über mehrere
 * Messzyklen verteilt werden, weil der AFE pro Zyklus nur einen Satz
 * Messwerte liefert. Ausgewertet wird laut AN2022-02 der Bereich von
 * Zellen, deren Pull-down-Wert deutlich unter dem Pull-up-Wert liegt. */
int bms_afe_diag_unlock(const bms_afe_transport *t, uint32_t pack);
int bms_afe_diag_pullup(const bms_afe_transport *t, uint32_t pack);
int bms_afe_diag_pulldown(const bms_afe_transport *t, uint32_t pack);
int bms_afe_diag_clear(const bms_afe_transport *t, uint32_t pack);
int bms_afe_diag_read(const bms_afe_transport *t, uint32_t pack,
                      bms_afe_diag_raw *out);

/**
 * Wertet Pull-up- und Pull-down-Messung aus (AN2022-02).
 * Rueckgabe: Bitmaske der auffaelligen Zellen, 0 wenn alles plausibel ist.
 * Bei ungueltigen Zeigern 0xFFFF.
 */
uint16_t bms_afe_diag_compare(const bms_afe_diag_raw *pullup,
                              const bms_afe_diag_raw *pulldown,
                              uint32_t cell_count, uint32_t delta_lsb);

#ifdef __cplusplus
}
#endif

#endif /* BMS_AFE_H */
