#ifndef BMS_CONFIG_H
#define BMS_CONFIG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "bms/common.h"
#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Datei-Magic-Werte (Little Endian). */
#define BMS_MAGIC_GLOBAL 0x474D5342u /* "BSMG" */
#define BMS_MAGIC_PACK 0x504D5342u   /* "BSMP" */
#define BMS_MAGIC_STATE 0x54534D42u  /* "BMST" */

/* Gemeinsamer Dateikopf für alle Binärdateien. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t abi_version;
    uint32_t payload_size;
    uint32_t crc32;
} bms_file_header;

typedef struct {
    uint8_t address;
    uint16_t value;
} bms_register_setting;

typedef struct {
    float current_gain;
    float current_offset;
    float fast_current_gain;
    float fast_current_offset;
    float pack_voltage_gain;
    float pack_voltage_offset;
    float cell_sum_gain;
    float cell_sum_offset;
    float die_temp_gain;
    float die_temp_offset;
    float cell_gain[BMS_CELLS_PER_PACK];
    float cell_offset[BMS_CELLS_PER_PACK];
    float ntc_gain[BMS_NTC_PER_PACK];
    float ntc_offset[BMS_NTC_PER_PACK];
} bms_pack_calibration;

typedef struct {
    char name[BMS_NAME_MAX];
    uint32_t cell_count;
    uint32_t ntc_count;
    uint32_t afe_index;         /* Adresse am CS-Multiplexer (0..7) */
    uint32_t register_count;

    /* Batterie/Elektrik */
    float nominal_capacity_ah;
    float nominal_resistance_ohm;
    float balancer_start_voltage;
    float balancer_diff_voltage;
    /* Balancer-Kreis: der Balancerwiderstand ist eine Hardware-Eigenschaft
     * und kann pro String unterschiedlich sein. Die Leitungswiderstaende der
     * Zellabgriffe sind pro Pack und pro Abgriff verschieden; benachbarte
     * Zellen teilen sich einen Abgriff (C0..C<cell_count>). */
    float balancer_resistance_ohm;
    float balancer_line_resistance_ohm[BMS_CELL_NODES];
    float balance_min_temp_c;
    float balance_max_temp_c;
    float balance_max_current_a;

    /* Stromgrenzen (positive Beträge) */
    float max_charge_current_a;
    float max_discharge_current_a;
    float reduced_charge_current_a;
    float reduced_discharge_current_a;

    /* Schutzschwellen */
    float cell_over_voltage_v;
    float cell_over_voltage_clear_v; /* Rueckfallschwelle nach Zell-OV */
    float cell_under_voltage_v;
    float cell_under_voltage_clear_v; /* Rueckfallschwelle nach Zell-UV */
    float pack_over_voltage_v;
    float pack_under_voltage_v;
    float cell_mismatch_warn_v;
    float cell_mismatch_fault_v;
    float temp_mismatch_warn_k;

    /* Warngrenzen, die vor den Abschaltgrenzen greifen */
    float temp_warn_high_c;     /* hoechste NTC-Temperatur */
    float temp_warn_low_c;      /* niedrigste NTC-Temperatur */
    float current_warn_percent; /* Auslastung des dynamischen Limits [%] */

    /* Vorladung */
    float precharge_max_i2t;
    float precharge_decay_per_s;
    float precharge_timeout_s;
    float precharge_delta_voltage_v;

    /* Sensorskalen */
    float cadc_current_factor_a; /* A pro LSB */
    float vadc_current_factor_a; /* A pro LSB */

    /* Temperatur-/Stromtabelle (aufsteigende Temperatur) */
    float current_table_temp_c[BMS_TEMP_TABLE_SIZE];
    float current_table_charge_a[BMS_TEMP_TABLE_SIZE];
    float current_table_discharge_a[BMS_TEMP_TABLE_SIZE];

    /* SOC/OCV-Kennlinie (aufsteigende SOC- und Spannungswerte). Wird nur
     * noch für den Startwert des SOC verwendet, solange kein persistenter
     * Zustand vorliegt. */
    float soc_ocv_soc[BMS_SOC_TABLE_SIZE];
    float soc_ocv_voltage[BMS_SOC_TABLE_SIZE];

    /* Kriterien für den vollen Ladeendpunkt. Wird ein tatsächlich voller
     * Zustand erkannt, wird der SOC auf 100 % neu synchronisiert. */
    float soc_full_cell_voltage_v;   /* mittlere Zellspannung */
    float soc_full_charge_current_a; /* Taperstrom */
    float soc_full_min_temp_c;
    float soc_full_max_temp_c;
    float soc_full_hold_s;           /* Haltezeit der Kriterien */

    /* NTC-Polynom: Koeffizienten 10. Ordnung in Rohcounts. double ist
     * notwendig, weil der führende Koeffizient (~6e-45) in float32 nur
     * denormal und mit rund 9 % Fehler darstellbar ist. */
    double ntc_polynomial[BMS_NTC_POLY_SIZE];

    /* AFE-Register (0x0B..0x3D); Anzahl in register_count. */
    bms_register_setting registers[BMS_MAX_REGISTERS];

    bms_pack_calibration calibration;
} bms_pack_config;

typedef struct {
    uint32_t pack_count;
    uint32_t cycle_time_ms;
    uint32_t persist_interval_s;
    uint32_t max_consecutive_spi_errors;
    uint32_t diag_wire_break_delta_lsb;

    float bus_voltage_gain;
    float bus_voltage_offset;
    float bus_voltage_min;
    float bus_voltage_max;
    float measurement_sum_tolerance_v;
    /* Maximaler Entladestrom aller Strings zusammen (Betrag).
     * 0 = keine globale Begrenzung. Wird ueberschritten, sperrt bmsd alle
     * Strings; die Ausloesung ist latchend und muss quittiert werden. */
    float max_total_discharge_current_a;

    uint32_t spi_speed_hz;
    uint32_t spi_mode;
    uint32_t cs_pin_count;
    uint32_t cs_pins[BMS_MAX_PACKS];

    /* Rueckmeldeleitungen ALERT des AFE, je String eine Leitung. Die
     * Leitungen sind aktiv low (Open-Collector mit Pull-up) und werden als
     * Eingaenge gelesen. alert_pin_count = 0 schaltet die Ueberwachung ab. */
    uint32_t alert_pin_count;
    uint32_t alert_pins[BMS_MAX_PACKS];

    char shm_name[BMS_SHM_NAME_MAX];
    char state_dir[BMS_PATH_MAX];
    char spi_device[BMS_SHM_NAME_MAX];
    char gpio_chip[BMS_SHM_NAME_MAX];
    char alert_chip[BMS_SHM_NAME_MAX];
    char iio_path[BMS_PATH_MAX];
    char monitor_socket[BMS_PATH_MAX];

    /* MQTT-Publisher (bmsmonitord, QoS 0, Klartext-TCP). */
    uint32_t mqtt_enabled;
    uint32_t mqtt_port;
    uint32_t mqtt_interval_s;
    uint32_t mqtt_timeout_ms;
    uint32_t mqtt_reconnect_s;
    uint32_t mqtt_batch_rows;
    char mqtt_host[BMS_MQTT_HOST_MAX];
    char mqtt_client_id[BMS_MQTT_CLIENT_ID_MAX];
    char mqtt_topic[BMS_MQTT_TOPIC_MAX];
    char mqtt_user[BMS_MQTT_USER_MAX];
    char mqtt_password[BMS_MQTT_PASSWORD_MAX];
} bms_global_config;

/* Setzt sinnvolle Standardwerte. */
void bms_config_global_defaults(bms_global_config *cfg);
void bms_config_pack_defaults(bms_pack_config *cfg);
void bms_config_pack_calibration_identity(bms_pack_calibration *cal);

/* Prüft die Konfiguration; schreibt bei Fehler eine Meldung nach err. */
int bms_config_validate_global(const bms_global_config *cfg, char *err,
                               size_t err_len);
int bms_config_validate_pack(const bms_pack_config *cfg, char *err,
                             size_t err_len);

/* Prüft das Zusammenspiel von Balancerwiderstand und den
 * Leitungswiderständen je Pack (0 = Korrektur aus). Jeder Pack darf einen
 * eigenen Balancerwiderstand haben. */
int bms_config_validate_balancing(const bms_pack_config *packs,
                                  uint32_t pack_count, char *err,
                                  size_t err_len);

/* Binärdateien lesen/schreiben (inkl. Header, Version und CRC32). */
int bms_config_write(const char *path, uint32_t magic,
                     const void *payload, size_t payload_size);
int bms_config_read(const char *path, uint32_t magic, void *payload,
                    size_t payload_size, char *err, size_t err_len);

/* Liest nur global.bin aus `dir` (ohne Pack-Dateien und ohne Validierung).
 * Praktisch für Clients, die lediglich den Shared-Memory-Namen brauchen. */
int bms_config_read_global(const char *dir, bms_global_config *global,
                           char *err, size_t err_len);

/* Lädt global.bin und pack0.bin..packN-1.bin aus einem Verzeichnis.
 * Rückgabe ist die Anzahl der Packs oder ein negativer Fehlercode. */
int bms_config_load_dir(const char *dir, bms_global_config *global,
                        bms_pack_config *packs, uint32_t max_packs,
                        uint32_t *pack_count, char *err, size_t err_len);

/* Persistenter SOC-Zustand pro String. */
int bms_state_read(const char *dir, uint32_t pack_index,
                   bms_pack_persist *persist, char *err, size_t err_len);
int bms_state_write(const char *dir, uint32_t pack_index,
                    const bms_pack_persist *persist);

/* Anzahl der 62,5-ms-Basisframes pro vollständigem AFE-Messsatz. Wird aus
 * dem Scheduler-Register 0x3A (SCAN Period) abgeleitet; ohne dieses Register
 * gilt der Standardwert 4 (250 ms). */
uint32_t bms_config_measurement_frames(const bms_pack_config *cfg);

/* Nur für Tests/Anzeigen: Konfiguration als Text ausgeben. */
void bms_config_dump_pack(const bms_pack_config *cfg, FILE *out);

#ifdef __cplusplus
}
#endif

#endif /* BMS_CONFIG_H */
