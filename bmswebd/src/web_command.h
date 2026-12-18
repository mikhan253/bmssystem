#ifndef BMSWEB_COMMAND_H
#define BMSWEB_COMMAND_H

#include <stddef.h>

#include "bms/common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char action[24];
    int enable;
    char pack[64];
} web_command_request;

/**
 * Parst den JSON-Body der Web-API:
 *   {"action":"charge","enable":true,"pack":"all"|3}
 * `pack` darf fehlen (Default "all") und eine Zahl oder Zeichenkette sein.
 * Rückgabe 0 = OK, sonst negativer Fehlercode.
 */
int web_command_parse(const char *body, size_t length, web_command_request *out,
                      char *err, size_t err_len);

#ifdef __cplusplus
}
#endif

#endif /* BMSWEB_COMMAND_H */
