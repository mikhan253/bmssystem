#ifndef BMS_PROTOCOL_H
#define BMS_PROTOCOL_H

#include <stddef.h>

#include "bms/model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BMS_CBOR_VERSION 1u

/**
 * Kodiert einen Snapshot als CBOR-Map. Der zurückgegebene Puffer muss mit
 * free() freigegeben werden.
 */
int bms_cbor_encode_snapshot(const bms_snapshot *snapshot,
                             unsigned char **buffer, size_t *length);

/**
 * Kodiert in einen vorhandenen Puffer (kein malloc im Betrieb). Reicht der
 * Platz nicht, wird `*length` auf die benötigte Größe gesetzt und
 * BMS_ERR_NOMEM zurückgegeben; der Aufrufer kann den Puffer vergrößern.
 */
int bms_cbor_encode_snapshot_into(const bms_snapshot *snapshot,
                                  unsigned char *buffer, size_t capacity,
                                  size_t *length);

#ifdef __cplusplus
}
#endif

#endif /* BMS_PROTOCOL_H */
