#ifndef BMS_IPC_H
#define BMS_IPC_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BMS_SHM_MAGIC 0x314D5342u /* "BSM1" */
#define BMS_SHM_READ_ATTEMPTS 16

/**
 * Legt das Shared-Memory-Objekt neu an (nur bmsd). Ein bereits vorhandenes
 * Objekt wird entfernt. Der Bereich ist vollständig genullt.
 */
int bms_ipc_create(const char *name, bms_shm **out);

/**
 * Öffnet ein vorhandenes Objekt. `writable` erlaubt das Senden von Befehlen.
 * Prüft Magic, ABI-Version und Strukturgröße.
 */
int bms_ipc_open(const char *name, int writable, bms_shm **out);

void bms_ipc_close(bms_shm *shm);

/**
 * Ermittelt Geraet und Inode des Shared-Memory-Objekts. Damit erkennen
 * Leser, dass bmsd neu gestartet wurde: Der Name bleibt gleich, das Objekt
 * ist aber ein anderes. 0 = Erfolg, -1 = Name ungueltig oder Objekt fehlt.
 */
int bms_ipc_identity(const char *name, dev_t *dev, ino_t *ino);

/* --- Schreiber (bmsd) --------------------------------------------------- */

void bms_ipc_publish_begin(bms_shm *shm);
void bms_ipc_publish_end(bms_shm *shm);
/* Beide Aufrufe zusammen: konsistenter Snapshot + Doorbell. */
void bms_ipc_publish(bms_shm *shm);

/* --- Leser -------------------------------------------------------------- */

/** Kopiert einen konsistenten Snapshot. 0 = Erfolg, -1 = kein stabiler
 *  Zustand innerhalb von BMS_SHM_READ_ATTEMPTS Versuchen. */
int bms_snapshot_read(const bms_shm *shm, bms_snapshot *out);

uint32_t bms_ipc_doorbell(const bms_shm *shm);

/**
 * Wartet per Futex, bis sich die Doorbell gegenüber `last` geändert hat.
 * timeout_ms < 0 bedeutet unendlich.
 * Rückgabe: 0 = geändert, 1 = Timeout, -1 = Fehler.
 */
int bms_ipc_wait(const bms_shm *shm, uint32_t last, int timeout_ms,
                 uint32_t *new_value);

/* --- Befehlskanal ------------------------------------------------------- */

typedef struct {
    uint32_t seq;
    uint32_t clear_request;
    uint32_t restart_request;
} bms_cmd_token;

/**
 * Setzt die gewünschten Freigaben und/oder Quittungen. Nicht gesetzte
 * Optionen bleiben unverändert. `out` (optional) erhält die Sequenznummer
 * und die Zählerstände der ausgelösten Quittungen.
 */
int bms_cmd_submit(bms_shm *shm, uint32_t pack, int set_charge,
                   int charge_enable, int set_discharge, int discharge_enable,
                   int clear_errors, int restart_afe, bms_cmd_token *out);

/** Befehl für den Daemon lesen (nicht blockierend). */
void bms_cmd_read(const bms_shm *shm, uint32_t pack, bms_cmd_snapshot *out);

/** Bestätigt die verarbeitete Sequenznummer und Quittungszähler. */
void bms_cmd_ack(bms_shm *shm, uint32_t pack, uint32_t seq,
                 uint32_t clear_request, uint32_t restart_request);

/** Wartet (pollend, max. timeout_ms) auf die Bestätigung. */
int bms_cmd_wait_ack(const bms_shm *shm, uint32_t pack, uint32_t seq,
                     int timeout_ms);

/** Wartet, bis eine Quittung mit dem Zählerstand `request` verarbeitet ist. */
int bms_cmd_wait_clear(const bms_shm *shm, uint32_t pack, uint32_t request,
                       int timeout_ms);
int bms_cmd_wait_restart(const bms_shm *shm, uint32_t pack, uint32_t request,
                         int timeout_ms);

/* Hilfsfunktion: Anzahl der Packs laut Header (begrenzt auf BMS_MAX_PACKS). */
uint32_t bms_ipc_pack_count(const bms_shm *shm);

#ifdef __cplusplus
}
#endif

#endif /* BMS_IPC_H */
