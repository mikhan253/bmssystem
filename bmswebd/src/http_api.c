#include "http_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/protocol.h"
#include "bms/util.h"
#include "web_command.h"
#include "web_state.h"

static int respond_json(struct _u_response *response, unsigned int status,
                        const char *body)
{
    ulfius_add_header_to_response(response, "Content-Type",
                                  "application/json; charset=utf-8");
    ulfius_add_header_to_response(response, "Cache-Control", "no-store");
    ulfius_set_string_body_response(response, status, body);
    return U_CALLBACK_COMPLETE;
}

typedef struct {
    const struct _u_request *request;
    struct _u_response *response;
} data_reply;

/* Wird mit gehaltenem Daten-Lock aufgerufen; der CBOR-Puffer bleibt gültig,
 * solange der Callback läuft. Ulfius kopiert den Body. */
static void data_sink(void *ctx, const unsigned char *data, size_t length,
                      uint32_t cycle, uint64_t updated_ms)
{
    data_reply *reply = ctx;
    struct _u_response *response = reply->response;
    uint64_t age = bms_now_ms() - updated_ms;

    if (age > 10000) {
        char body[128];
        snprintf(body, sizeof(body),
                 "{\"error\":\"Daten veraltet\",\"age_ms\":%llu}",
                 (unsigned long long)age);
        respond_json(response, 503, body);
        return;
    }

    char etag[48];
    snprintf(etag, sizeof(etag), "\"%u-%llu\"", cycle,
             (unsigned long long)updated_ms);
    const char *if_none =
        reply->request->map_header
            ? u_map_get(reply->request->map_header, "If-None-Match")
            : NULL;
    if (if_none && strcmp(if_none, etag) == 0) {
        ulfius_add_header_to_response(response, "ETag", etag);
        ulfius_set_empty_body_response(response, 304);
        return;
    }

    char age_header[32];
    snprintf(age_header, sizeof(age_header), "%llu",
             (unsigned long long)age);
    char cycle_header[16];
    snprintf(cycle_header, sizeof(cycle_header), "%u", cycle);
    ulfius_add_header_to_response(response, "Content-Type", "application/cbor");
    ulfius_add_header_to_response(response, "Cache-Control", "no-store");
    ulfius_add_header_to_response(response, "ETag", etag);
    ulfius_add_header_to_response(response, "X-BMS-Cycle", cycle_header);
    ulfius_add_header_to_response(response, "X-BMS-Age-Ms", age_header);
    ulfius_add_header_to_response(response, "X-Content-Type-Options", "nosniff");

    if (ulfius_set_binary_body_response(response, 200, (const char *)data,
                                       length) != U_OK)
        respond_json(response, 500, "{\"error\":\"Antwort zu gross\"}");
}

int api_data_cb(const struct _u_request *request,
                struct _u_response *response, void *user_data)
{
    web_state *state = user_data;
    data_reply reply = {.request = request, .response = response};

    if (web_state_read(state, data_sink, &reply) != BMS_OK)
        return respond_json(response, 503,
                            "{\"error\":\"bmsd nicht erreichbar\"}");
    return U_CALLBACK_COMPLETE;
}

int api_command_cb(const struct _u_request *request,
                   struct _u_response *response, void *user_data)
{
    web_state *state = user_data;
    if (!request->binary_body || request->binary_body_length == 0)
        return respond_json(response, 400, "{\"error\":\"Body fehlt\"}");

    web_command_request command;
    char err[128];
    if (web_command_parse((const char *)request->binary_body,
                          request->binary_body_length, &command, err,
                          sizeof(err)) != BMS_OK) {
        char body[192];
        snprintf(body, sizeof(body), "{\"error\":\"%s\"}", err);
        return respond_json(response, 400, body);
    }

    int affected = 0;
    int rc = web_state_command(state, command.action, command.enable,
                               command.pack, 2000, &affected);

    if (rc == BMS_ERR_UNAVAILABLE)
        return respond_json(response, 503,
                            "{\"error\":\"bmsd nicht erreichbar\"}");
    if (rc == BMS_ERR_ARG || rc == BMS_ERR_RANGE)
        return respond_json(response, 400,
                            "{\"error\":\"Befehl oder Pack ungueltig\"}");
    if (rc != BMS_OK) {
        char body[96];
        snprintf(body, sizeof(body),
                 "{\"error\":\"Befehl fehlgeschlagen\",\"code\":%d}", rc);
        return respond_json(response, 500, body);
    }

    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":true,\"affected\":%d}", affected);
    return respond_json(response, 200, body);
}

/* Maskiert die JSON-Sonderzeichen eines Strings. Der SHM-Name stammt aus der
 * Konfiguration und ist nur auf fuehrenden '/' geprueft, kann also Quotes
 * enthalten. */
static void json_escape(char *dst, size_t dst_len, const char *src)
{
    size_t out = 0;
    for (; src && *src && out + 2 < dst_len; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[out++] = '\\';
            dst[out++] = (char)c;
        } else if (c < 0x20u) {
            int n = snprintf(dst + out, dst_len - out, "\\u%04X", c);
            if (n < 0 || (size_t)n >= dst_len - out)
                break;
            out += (size_t)n;
        } else {
            dst[out++] = (char)c;
        }
    }
    dst[out] = '\0';
}

int api_info_cb(const struct _u_request *request, struct _u_response *response,
                void *user_data)
{
    (void)request;
    web_state *state = user_data;
    uint32_t cycle = 0;
    uint64_t age = 0;
    int valid = 0;
    web_state_status(state, &cycle, &age, &valid);
    uint64_t uptime = (bms_now_ms() - web_state_started_ms(state)) / 1000u;

    char shm[160];
    json_escape(shm, sizeof(shm), web_state_shm_name(state));

    char body[400];
    snprintf(body, sizeof(body),
             "{\"service\":\"bmswebd\",\"cbor_version\":%u,"
             "\"shm\":\"%s\",\"packs\":%u,\"cycle\":%u,\"data_valid\":%s,"
             "\"age_ms\":%llu,\"uptime_s\":%llu}",
             BMS_CBOR_VERSION, shm,
             web_state_pack_count(state), cycle, valid ? "true" : "false",
             valid ? (unsigned long long)age : 0ULL,
             (unsigned long long)uptime);
    return respond_json(response, 200, body);
}

int api_health_cb(const struct _u_request *request,
                  struct _u_response *response, void *user_data)
{
    (void)request;
    web_state *state = user_data;
    uint64_t age = 0;
    int valid = 0;
    web_state_status(state, NULL, &age, &valid);
    if (!valid || age > 5000) {
        ulfius_add_header_to_response(response, "Content-Type",
                                      "text/plain; charset=utf-8");
        ulfius_set_string_body_response(response, 503, "stale\n");
        return U_CALLBACK_COMPLETE;
    }
    ulfius_add_header_to_response(response, "Content-Type",
                                  "text/plain; charset=utf-8");
    ulfius_set_string_body_response(response, 200, "ok\n");
    return U_CALLBACK_COMPLETE;
}
