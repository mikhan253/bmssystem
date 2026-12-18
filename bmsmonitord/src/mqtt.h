#ifndef BMSMON_MQTT_H
#define BMSMON_MQTT_H

#include <stddef.h>
#include <stdint.h>

#include "bms/common.h"
#include "bms/config.h"
#include "bms/ipc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ein Zyklus mit allen Packs passt bequem in 16 KiB. */
#define BMS_MQTT_PAYLOAD_CAPACITY (16u * 1024u)

/** Eine Messzeile eines Packs im Puffer. */
typedef struct {
    int64_t ts_ms;
    uint32_t cycle;
    uint32_t pack_id;
    float bus_voltage;
    uint32_t bus_valid;
    float voltage;
    float current;
    float cell_sum;
    float soc;
    float available_charge_current;
    float available_discharge_current;
    uint32_t power_state;
    uint32_t afe_state;
    uint32_t faults;
    uint32_t warnings;
    uint32_t mos_bits;
    uint32_t balancing_mask;
    uint32_t valid;
    float cell_voltage[BMS_CELLS_PER_PACK];
    float ntc_temperature[BMS_NTC_PER_PACK];
} bms_mqtt_row;

/**
 * Puffer und Verbindungsdaten. Alle Speicherbereiche werden einmalig in
 * bms_mqtt_init() angelegt; im Betrieb wird nicht mehr allokiert.
 */
typedef struct {
    int enabled;
    char host[BMS_MQTT_HOST_MAX];
    uint32_t port;
    char client_id[BMS_MQTT_CLIENT_ID_MAX];
    char topic[BMS_MQTT_TOPIC_MAX];
    char user[BMS_MQTT_USER_MAX];
    char password[BMS_MQTT_PASSWORD_MAX];
    uint32_t interval_s;
    uint32_t timeout_ms;
    uint32_t reconnect_s;
    uint32_t batch_rows;

    bms_mqtt_row *rows;
    uint32_t row_count;
    char *payload;
    size_t payload_capacity;
    int fd;
    int connected;
    uint64_t next_flush_ms;
    uint64_t next_reconnect_ms;
    uint64_t last_tx_ms;
    uint64_t last_error_ms;
} bms_mqtt_writer;

int bms_mqtt_init(bms_mqtt_writer *w, const bms_global_config *cfg,
                  char *err, size_t err_len);
void bms_mqtt_free(bms_mqtt_writer *w);

/** Hängt alle Packs eines Snapshots an den Puffer an (keine Allokation). */
void bms_mqtt_add(bms_mqtt_writer *w, const bms_snapshot *snapshot);

/** 1, wenn Daten vorliegen und das Sendeintervall abgelaufen ist. */
int bms_mqtt_due(const bms_mqtt_writer *w, uint64_t now_ms);

/**
 * Haelt die Verbindung am Leben: versucht bei Verlust eine Wiederverbindung
 * (hoechstens alle reconnect_s Sekunden) und sendet bei langer Stille einen
 * PINGREQ. Wird im Hauptloop aufgerufen.
 */
void bms_mqtt_service(bms_mqtt_writer *w, uint64_t now_ms);

/**
 * Publiziert die gepufferten Zyklen auf der bestehenden Verbindung. Ist
 * keine Verbindung vorhanden, wird sofort ein Verbindungsversuch gemacht.
 * Bei Fehlern wird der Puffer verworfen; die naechste Wiederverbindung
 * erfolgt nach reconnect_s.
 */
int bms_mqtt_flush(bms_mqtt_writer *w, uint64_t now_ms);

/**
 * Baut die JSON-Nachricht für die Zeilen [start, end) eines Zyklus.
 * Rückgabe: Länge, 0 bei leerem Bereich, -1 bei Pufferüberlauf.
 */
int bms_mqtt_build_cycle(const bms_mqtt_writer *w, uint32_t start,
                         uint32_t end, char *dst, size_t dst_size);

#ifdef __cplusplus
}
#endif

#endif /* BMSMON_MQTT_H */
