#include "web_command.h"

#include <json-c/json.h>
#include <stdio.h>
#include <string.h>

#include "bms/common.h"
#include "bms/util.h"

static const char *get_string(json_object *root, const char *key, char *dst,
                              size_t dst_len)
{
    json_object *value = NULL;
    if (!json_object_object_get_ex(root, key, &value) || !value)
        return NULL;
    if (json_object_get_type(value) != json_type_string)
        return NULL;
    bms_strlcpy(dst, json_object_get_string(value), dst_len);
    return dst;
}

static int get_bool(json_object *root, const char *key, int def)
{
    json_object *value = NULL;
    if (!json_object_object_get_ex(root, key, &value) || !value)
        return def;
    if (json_object_get_type(value) == json_type_boolean)
        return json_object_get_boolean(value) ? 1 : 0;
    if (json_object_get_type(value) == json_type_int)
        return json_object_get_int(value) != 0;
    return def;
}

int web_command_parse(const char *body, size_t length,
                      web_command_request *out, char *err, size_t err_len)
{
    if (err && err_len)
        err[0] = '\0';
    if (!body || length == 0 || !out)
        return BMS_ERR_ARG;
    memset(out, 0, sizeof(*out));
    bms_strlcpy(out->pack, "all", sizeof(out->pack));

    struct json_tokener *tok = json_tokener_new();
    if (!tok)
        return BMS_ERR_NOMEM;
    json_object *root = json_tokener_parse_ex(tok, body, (int)length);
    enum json_tokener_error jerr = json_tokener_get_error(tok);
    size_t consumed = json_tokener_get_parse_end(tok);
    json_tokener_free(tok);

    /* Der Tokener akzeptiert auch "{}<muell>". Nur Leerraum nach dem Objekt
     * ist erlaubt, sonst waere ein abgeschnittener/verlaengerter Body
     * stillschweigend gueltig. */
    int trailing = 0;
    for (size_t i = consumed; i < length; i++) {
        char c = body[i];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            trailing = 1;
            break;
        }
    }

    if (!root || jerr != json_tokener_success || trailing ||
        json_object_get_type(root) != json_type_object) {
        if (root)
            json_object_put(root);
        if (err && err_len)
            snprintf(err, err_len, "Ungueltiges JSON");
        return BMS_ERR_FORMAT;
    }

    int rc = BMS_OK;
    const char *action = get_string(root, "action", out->action,
                                    sizeof(out->action));
    if (!action)
        action = get_string(root, "cmd", out->action, sizeof(out->action));
    if (!action) {
        if (err && err_len)
            snprintf(err, err_len, "action fehlt");
        rc = BMS_ERR_ARG;
        goto out;
    }
    out->enable = get_bool(root, "enable", 0);

    json_object *pack = NULL;
    if (json_object_object_get_ex(root, "pack", &pack) && pack) {
        if (json_object_get_type(pack) == json_type_string) {
            bms_strlcpy(out->pack, json_object_get_string(pack),
                        sizeof(out->pack));
        } else if (json_object_get_type(pack) == json_type_int) {
            snprintf(out->pack, sizeof(out->pack), "%d",
                     json_object_get_int(pack));
        } else {
            if (err && err_len)
                snprintf(err, err_len, "pack ungueltig");
            rc = BMS_ERR_ARG;
        }
    }

out:
    json_object_put(root);
    return rc;
}
