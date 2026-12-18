#ifndef BMS_MODEL_H
#define BMS_MODEL_H

#include <stdint.h>

#include "bms/common.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Prozessdaten eines Strings (PDO). Die Struktur wird ausschließlich vom
 * bmsd beschrieben und von den anderen Prozessen über Shared Memory gelesen.
 * Sie enthält keine Zeiger und keine Atomare, damit sie als Ganzes kopiert
 * werden kann.
 */
typedef struct {
    uint32_t id;                  /* 1-basiert */
    uint32_t valid;               /* Messwerte gültig */
    uint32_t afe_state;           /* bms_afe_state */
    uint32_t power_state;         /* bms_power_state */

    uint32_t faults;              /* aktive + latchende Fehler */
    uint32_t latched_faults;      /* bis zur Quittierung */
    uint32_t warnings;

    uint32_t charge_requested;    /* Nutzerwunsch */
    uint32_t discharge_requested;
    uint32_t mosfet_status;       /* tatsächlich gesetzte BMS_MOS_*-Bits */
    uint32_t balancing_mask;      /* Zellen mit aktivem Balancer */
    uint32_t spi_error_count;
    uint32_t spi_consecutive_errors;
    uint32_t diag_result;         /* 0 = ok, sonst Schritt/Bit */

    uint32_t hw_status;           /* PB7170 STATUS_MISC */
    uint32_t hw_alert_flags;      /* ALRT_FLG0/1 */
    uint32_t hw_alert_state;      /* ALRT_STAT0/1 */
    uint32_t hw_alert_cells;      /* ALRT_OVCELL/UVCELL */
    uint32_t hw_alert_aux;        /* ALRT_AUX */
    uint32_t hw_alert_line;       /* 1 = ALERT-Leitung low (Alarm) */
    uint32_t hw_balancer_timer;   /* BLSW_CMD */
    uint32_t hw_balancer_status;  /* BLSW_STAT */

    float cell_voltage[BMS_CELLS_PER_PACK];
    float ntc_temperature[BMS_NTC_PER_PACK];
    float die_temperature;
    float pack_voltage;           /* VBLK */
    float cell_sum_voltage;       /* SUM */
    float current;                /* positiv = laden (kalibriert) */
    float fast_current;           /* VADC-Schnellmessung (kalibriert) */
    float current_raw;            /* unkalibriert, fuer die Kalibrierung */
    float fast_current_raw;
    float precharge_i2t;
    float available_charge_current;
    float available_discharge_current;
    float soc;                    /* [%], pro String (Coulomb-Zählung) */
    float cycle_count;
    float total_capacity_ah;      /* Nennkapazität [Ah] */
    float available_capacity_ah;  /* SOC × Nennkapazität [Ah] */

    char name[BMS_NAME_MAX];
} bms_pack_pdo;

/* Persistenter SOC-Zustand eines Strings, wird regelmäßig und beim
 * Herunterfahren atomar auf Platte gesichert. Der SOC wird pro String
 * geführt, nicht pro Zelle. */
typedef struct {
    uint32_t initialized;
    uint32_t version;
    double soc;              /* [%] */
    double throughput_ah;    /* Durchsatz |I|dt [Ah] */
    double cycle_count;      /* äquivalente Vollzyklen */
    double full_timer_s;     /* Verweildauer in den Voll-Kriterien [s] */
    uint32_t full_synced;    /* 1 = im laufenden Voll-Abschnitt synchronisiert */
} bms_pack_persist;

/* Kopf des Shared-Memory-Bereichs. */
typedef struct {
    uint32_t magic;
    uint32_t abi_version;
    uint32_t struct_size;       /* sizeof(bms_shm) beim Schreiber */
    uint32_t pack_capacity;     /* BMS_MAX_PACKS */
    uint32_t pack_count;
    uint32_t sync;              /* Seqlock: ungerade = schreibt */
    uint32_t doorbell;          /* Futex-Wort */
    uint32_t alive;             /* bmsd läuft */
    uint32_t cycle;
    uint32_t timestamp_s;
    uint32_t timestamp_ns;
    uint32_t bus_voltage_valid;
    uint32_t packs_with_faults;
    float bus_voltage;
    float total_current;
    float total_soc;
    float total_voltage;
    float total_power_w;
    /* Konfiguriertes Gesamtentladelimit (0 = aus) und ob es ausgeloest hat. */
    float total_discharge_limit_a;
    uint32_t total_discharge_tripped;
    /* 0 = mindestens ein String liefert keinen gueltigen Strom, obwohl sein
     * Leistungspfad offen sein kann; total_current ist dann unvollstaendig. */
    uint32_t total_current_valid;
    /* Padding auf 8 Byte: bms_pack_cmd beginnt mit einem 64-Bit-Wort und muss
     * ohne Luecke an diesen Kopf anschliessen (siehe _Static_assert in
     * core/src/ipc.c). Nicht als Nutzfeld verwenden. */
    uint32_t reserved;
} bms_shm_header;

/* Konsistente Kopie für Verbraucher. */
typedef struct {
    bms_shm_header hdr;
    bms_pack_pdo packs[BMS_MAX_PACKS];
} bms_snapshot;

/* Befehlskanal pro String: lockfrei über Atomare und Sequenznummern. */
#define BMS_CMD_FLAG_CHARGE ((uint64_t)1u << 32)
#define BMS_CMD_FLAG_DISCHARGE ((uint64_t)1u << 33)
#define BMS_CMD_SEQ_MASK ((uint64_t)0xFFFFFFFFu)
typedef struct {
    /* Sequenz und Freigaben in EINEM 64-Bit-Wort: [31:0] seq, [32] Laden,
     * [33] Entladen. Getrennte Felder koennten zwischen zwei gleichzeitigen
     * Schreibern auseinanderfallen (Sequenz vom einen, Freigabe vom anderen).
     * Jeder Submit erhoeht die Sequenz per CAS; ack bestätigt alle
     * Sequenznummern <= ack. */
    uint64_t flags_seq;
    uint32_t ack;
    uint32_t clear_request;   /* Zähler */
    uint32_t clear_ack;
    uint32_t restart_request; /* Zähler: AFE neu initialisieren */
    uint32_t restart_ack;
} bms_pack_cmd;

/* Vollständiger Shared-Memory-Bereich (feste Größe, ABI-stabil).
 * Persistente Filterzustände bleiben bewusst prozessintern: kein Leser
 * braucht sie, und sie würden den Snapshot nur vergrößern. */
typedef struct {
    bms_shm_header hdr;
    bms_pack_pdo packs[BMS_MAX_PACKS];
    bms_pack_cmd cmd[BMS_MAX_PACKS];
} bms_shm;

/* Vom bmsd gelesener Befehlssatz eines Strings. */
typedef struct {
    uint32_t seq;
    uint32_t charge_enable;
    uint32_t discharge_enable;
    uint32_t clear_request;
    uint32_t restart_request;
} bms_cmd_snapshot;

/* Aggregierte Kennzahlen für Anzeigen. */
void bms_model_aggregate(bms_shm_header *hdr, const bms_pack_pdo *packs,
                         uint32_t pack_count);

/**
 * Summe des Entladestroms aller Strings mit geschlossenem Leistungspfad als
 * positiver Betrag in A. Es zählt nur der Netto-Strom (Vorzeichen wie in
 * total_current): Laden auf einem String reduziert den Entladestrom eines
 * anderen. Strings nicht in RUN oder ohne geschlossenen Leistungspfad bleiben
 * außen vor; 0 bedeutet keine Entladung.
 */
float bms_model_total_discharge_current(const bms_pack_pdo *packs,
                                        uint32_t pack_count);

/**
 * 1, wenn der Strom jedes Strings bekannt ist. Ein String ohne gueltige
 * Messung (z. B. nach einem Kommunikationsfehler in FAULT) kann seine Ausgaenge
 * nicht mehr schalten; der AFE haelt sie bis zum Watchdog geschlossen, sein
 * Strom ist dann unbekannt und darf nicht als 0 in die Summe eingehen. Ein
 * String in OFF fuehrt dagegen keinen Strom und gilt als bekannt.
 */
int bms_model_current_known(const bms_pack_pdo *packs, uint32_t pack_count);

#ifdef __cplusplus
}
#endif

#endif /* BMS_MODEL_H */
