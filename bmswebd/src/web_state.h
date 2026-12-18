#ifndef BMSWEB_STATE_H
#define BMSWEB_STATE_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct web_state web_state;

web_state *web_state_create(const char *shm_name);
void web_state_destroy(web_state *state);

int web_state_start(web_state *state);
void web_state_stop(web_state *state);

/**
 * Liefert den zuletzt kodierten CBOR-Snapshot an einen Callback. Der Puffer
 * bleibt nur während des Aufrufs gültig; es wird nichts kopiert und nichts
 * alloziert. Der Callback muss die Daten synchron verarbeiten (ulfius kopiert
 * den Response-Body). Rückgabe 0 = Daten vorhanden.
 */
typedef void (*web_state_data_fn)(void *ctx, const unsigned char *data,
                                  size_t length, uint32_t cycle,
                                  uint64_t updated_ms);

int web_state_read(web_state *state, web_state_data_fn fn, void *ctx);

uint32_t web_state_pack_count(web_state *state);
uint64_t web_state_started_ms(web_state *state);
const char *web_state_shm_name(web_state *state);

/** Status ohne Kopie des CBOR-Puffers. */
int web_state_status(web_state *state, uint32_t *cycle, uint64_t *age_ms,
                     int *valid);

int web_state_command(web_state *state, const char *action, int enable,
                      const char *pack, int timeout_ms, int *affected);

#ifdef __cplusplus
}
#endif

#endif /* BMSWEB_STATE_H */
