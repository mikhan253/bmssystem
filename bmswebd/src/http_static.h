#ifndef BMSWEB_HTTP_STATIC_H
#define BMSWEB_HTTP_STATIC_H

#include <limits.h>

#include <ulfius.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char root_real[PATH_MAX];
} static_config_t;

int static_init(static_config_t *config, const char *root);
int static_file_cb(const struct _u_request *request,
                   struct _u_response *response, void *user_data);

#ifdef __cplusplus
}
#endif

#endif /* BMSWEB_HTTP_STATIC_H */
