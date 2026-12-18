#ifndef BMSWEB_HTTP_API_H
#define BMSWEB_HTTP_API_H

#include <ulfius.h>

#ifdef __cplusplus
extern "C" {
#endif

int api_data_cb(const struct _u_request *request,
                struct _u_response *response, void *user_data);
int api_command_cb(const struct _u_request *request,
                   struct _u_response *response, void *user_data);
int api_info_cb(const struct _u_request *request, struct _u_response *response,
                void *user_data);
int api_health_cb(const struct _u_request *request,
                  struct _u_response *response, void *user_data);

#ifdef __cplusplus
}
#endif

#endif /* BMSWEB_HTTP_API_H */
