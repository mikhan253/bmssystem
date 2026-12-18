#ifndef CONFIG_JSON_H
#define CONFIG_JSON_H

#include <stddef.h>
#include <stdint.h>

#include "bms/config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Liest ein bms.json und erzeugt daraus globale und Pack-Konfigurationen.
 * `packs` wird mit malloc() angelegt und muss vom Aufrufer freigegeben werden.
 */
int bms_json_load(const char *path, bms_global_config *global,
                  bms_pack_config **packs, uint32_t *pack_count, char *err,
                  size_t err_len);

#ifdef __cplusplus
}
#endif

#endif /* CONFIG_JSON_H */
