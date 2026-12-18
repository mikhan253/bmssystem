/*
 * common.h - gemeinsame Konstanten, ABI-Versionen und Fehlercodes
 *
 * Alle Programme (bmsd, bmswebd, bmsmonitord, bmscli, bmsconfigbuilder)
 * werden gegen diesen Header gebaut. Aenderungen an den Shared-Memory-
 * Strukturen erfordern eine Erhoehung von BMS_ABI_VERSION.
 */
#ifndef BMS_COMMON_H
#define BMS_COMMON_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BMS_MAX_PACKS 8u
#define BMS_CELLS_PER_PACK 16u
/* Zellabgriffe C0..C16: Zellen teilen sich benachbarte Abgriffe. */
#define BMS_CELL_NODES (BMS_CELLS_PER_PACK + 1u)
#define BMS_NTC_PER_PACK 4u
#define BMS_SOC_TABLE_SIZE 11u
#define BMS_TEMP_TABLE_SIZE 10u
#define BMS_NTC_POLY_ORDER 10u
#define BMS_NTC_POLY_SIZE (BMS_NTC_POLY_ORDER + 1u)
#define BMS_MAX_REGISTERS 64u
#define BMS_NAME_MAX 32u

/* MQTT-Anbindung (bmsmonitord) */
#define BMS_MQTT_HOST_MAX 64u
#define BMS_MQTT_CLIENT_ID_MAX 64u
#define BMS_MQTT_TOPIC_MAX 128u
#define BMS_MQTT_USER_MAX 32u
#define BMS_MQTT_PASSWORD_MAX 64u
#define BMS_MQTT_MAX_ROWS 512u

/* 2: bms_pack_pdo enthaelt hw_alert_line (ALERT-Leitung je String).
 * 3: bms_shm_header enthaelt total_current_valid; Befehlskanal traegt
 *    Freigaben und Sequenz in einem 64-Bit-Wort (flags_seq). */
#define BMS_ABI_VERSION 3u
#define BMS_CONFIG_VERSION 2u
#define BMS_STATE_VERSION 2u

/* Standardwerte für die SOC-Neusynchronisation am vollen Ladeendpunkt.
 * Der Taperstrom ist ein Anteil der Nennkapazität (0,02 C). */
#define BMS_SOC_FULL_CELL_VOLTAGE_V 3.45f
#define BMS_SOC_FULL_CHARGE_CURRENT_RATIO 0.02f
#define BMS_SOC_FULL_MIN_TEMP_C 5.0f
#define BMS_SOC_FULL_MAX_TEMP_C 45.0f
#define BMS_SOC_FULL_HOLD_S 60.0f

/*
 * Build-Schalter (siehe mk/config.mk).
 *
 * BMS_WITH_SIM=1 : Simulationsbackend, `bmsd --simulate` und die
 *                  Simulationsfehler sind enthalten (Host-Standard).
 * BMS_WITH_SIM=0 : schlanker Produktionsbuild ohne bms_sim_*; `make` setzt
 *                  das fuer MODE=target automatisch.
 *
 * Der Default hier haelt direkte Uebersetzungen ohne Build-System lauffaehig.
 */
#ifndef BMS_WITH_SIM
#define BMS_WITH_SIM 1
#endif

#define BMS_SHM_NAME_MAX 64u
#define BMS_PATH_MAX 160u

/* Rückgabewerte. 0 = Erfolg, negative Werte = Fehler. */
enum {
    BMS_OK = 0,
    BMS_ERR = -1,
    BMS_ERR_ARG = -2,
    BMS_ERR_IO = -3,
    BMS_ERR_FORMAT = -4,
    BMS_ERR_VERSION = -5,
    BMS_ERR_CRC = -6,
    BMS_ERR_RANGE = -7,
    BMS_ERR_TIMEOUT = -8,
    BMS_ERR_UNAVAILABLE = -9,
    BMS_ERR_NOMEM = -10
};

/* AFE-Lebenszyklus (eine Instanz pro String). */
typedef enum {
    BMS_AFE_DISABLED = 0,
    BMS_AFE_PROBE,
    BMS_AFE_CONFIGURE,
    BMS_AFE_DIAGNOSE,
    BMS_AFE_RUN,
    BMS_AFE_FAULT
} bms_afe_state;

/* Lade-/Entladepfad (eine Instanz pro String). */
typedef enum {
    BMS_POWER_OFF = 0,
    BMS_POWER_PRECHARGE,
    BMS_POWER_ON,
    BMS_POWER_FAULT
} bms_power_state;

/* MOS_TRIG-Bits des PB7170 (0x13). */
enum {
    BMS_MOS_DSG = 1u << 0,
    BMS_MOS_CHG = 1u << 1,
    BMS_MOS_PRE = 1u << 2
};

/*
 * Plausibilitaetsgrenzen der Messwerte. Dieselben Grenzen gelten im Daemon
 * und im Monitor, damit ein Wert nicht an einer Stelle als gueltig und an
 * der anderen als unplausibel gilt.
 */
#define BMS_CELL_VOLTAGE_MIN_V 0.5f
#define BMS_CELL_VOLTAGE_MAX_V 5.0f
#define BMS_NTC_TEMPERATURE_MIN_C (-60.0f)
#define BMS_NTC_TEMPERATURE_MAX_C 150.0f

/*
 * Fehlerbits. Latchende Fehler bleiben bis zur Quittierung stehen,
 * selbstheilende Fehler verschwinden, sobald die Ursache weg ist.
 * Die Zuordnung steht in bms_evaluate_faults(): Zell-/Pack-Spannungen,
 * Temperaturen und Software-Stromgrenzen heilen selbst aus, alles andere
 * wird gelatcht. Unbekannte Bits gelten standardmaessig als hart.
 */
#define BMS_FAULT_BITS(X)                     \
    X(HW_OC_CHARGE,        0)                 \
    X(HW_OC_DISCHARGE,     1)                 \
    X(HW_SHORT,            2)                 \
    X(CELL_OVER_VOLTAGE,   3)                 \
    X(CELL_UNDER_VOLTAGE,  4)                 \
    X(PACK_OVER_VOLTAGE,   5)                 \
    X(PACK_UNDER_VOLTAGE,  6)                 \
    X(CELL_MISMATCH,       7)                 \
    X(PACK_OVER_TEMP,      8)                 \
    X(PACK_UNDER_TEMP,     9)                 \
    X(DIE_OVER_TEMP,       10)                \
    X(DIE_UNDER_TEMP,      11)                \
    X(HW_OVER_TEMP,        12)                \
    X(COMM_ERROR,          13)                \
    X(AFE_STATE_ERROR,     14)                \
    X(DIAG_ERROR,          15)                \
    X(CONFIG_ERROR,        16)                \
    X(WATCHDOG,            17)                \
    X(CHIP_SUPPLY,         18)                \
    X(BUS_VOLTAGE_INVALID, 19)                \
    X(PRECHARGE_TIMEOUT,   20)                \
    X(PRECHARGE_I2T,       21)                \
    X(SW_OC_CHARGE,        22)                \
    X(SW_OC_DISCHARGE,     23)                \
    X(EXTERNAL_PROTECTION, 24)                \
    X(SYSTEM_ERROR,        25)                \
    X(MEASUREMENT_INVALID, 26)                \
    /* Gesamtentladestrom aller Strings ueberschritten (global, latchend). */ \
    X(TOTAL_OC_DISCHARGE,  27)

enum {
#define BMS_X(name, bit) BMS_FAULT_##name = (1u << (bit)),
    BMS_FAULT_BITS(BMS_X)
#undef BMS_X
    BMS_FAULT_NONE = 0u
};

/* Warnungen (nicht abschaltend). */
#define BMS_WARNING_BITS(X)                   \
    X(CELL_DELTA_HIGH,     0)                 \
    X(TEMP_DELTA_HIGH,     1)                 \
    X(SOC_LOW,             2)                 \
    X(BALANCING_ACTIVE,    3)                 \
    X(SPI_RETRY,           4)                 \
    X(DERATING_TEMPERATURE, 5)                \
    X(PACK_TEMP_HIGH,      6)                 \
    X(PACK_TEMP_LOW,       7)                 \
    X(CURRENT_NEAR_LIMIT,  8)                 \
    /* ALRT_FLG0[12] (FLG_LV): der AFE verbietet das Laden, weil die\
     * Zellspannung zu niedrig ist. Sperrt nur den Ladepfad. */\
    X(CHARGE_PROHIBIT_LV,  9)                 \
    /* VBLK und Zellsumme weichen voneinander ab (Messproblem). */\
    X(MEASUREMENT_SUM_MISMATCH, 10) \
    /* Zellspannung im Bereich zwischen Clear- und Set-Schwelle: \
     * Ladestrom wird linear reduziert. */ \
    X(DERATING_VOLTAGE,    11) \
    /* Die ALERT-Leitung des Strings ist aktiv, der AFE meldet in seinen \
     * Alarmregistern aber nichts. Das deutet auf eine falsche Alarm- \
     * Zuordnung oder eine defekte Leitung hin. */ \
    X(ALERT_LINE,         12)

enum {
#define BMS_X(name, bit) BMS_WARN_##name = (1u << (bit)),
    BMS_WARNING_BITS(BMS_X)
#undef BMS_X
    BMS_WARN_NONE = 0u
};

/* Namen für Logs, Web-UI und CLI. */
const char *bms_fault_name(unsigned bit);
const char *bms_warning_name(unsigned bit);
const char *bms_afe_state_name(bms_afe_state state);
const char *bms_power_state_name(bms_power_state state);

/* Setzt alle Bits aus mask als lesbare Liste in buf. */
void bms_format_faults(uint32_t mask, char *buf, size_t len);
void bms_format_warnings(uint32_t mask, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BMS_COMMON_H */
