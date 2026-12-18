#include "http_static.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "bms/util.h"

#define STREAM_BLOCK_SIZE 4096

static int respond_text(struct _u_response *response, unsigned int status,
                        const char *text)
{
    ulfius_add_header_to_response(response, "Content-Type",
                                  "text/plain; charset=utf-8");
    ulfius_set_string_body_response(response, status, text);
    return U_CALLBACK_COMPLETE;
}

static const char *mime_type(const char *path)
{
    static const struct {
        const char *extension;
        const char *type;
    } types[] = {
        {".html", "text/html; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},
        {".js", "application/javascript; charset=utf-8"},
        {".json", "application/json"},
        {".cbor", "application/cbor"},
        {".map", "application/json"},
        {".png", "image/png"},
        {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".svg", "image/svg+xml"},
        {".ico", "image/x-icon"},
        {".woff", "font/woff"},
        {".woff2", "font/woff2"},
        {".ttf", "font/ttf"},
    };
    const char *dot = strrchr(path, '.');
    if (!dot)
        return "application/octet-stream";
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++)
        if (strcasecmp(dot, types[i].extension) == 0)
            return types[i].type;
    return "application/octet-stream";
}

static ssize_t stream_read(void *user_data, uint64_t offset, char *buffer,
                           size_t max)
{
    FILE *file = user_data;
    (void)offset;
    size_t count = fread(buffer, 1, max, file);
    if (count > 0)
        return (ssize_t)count;
    return feof(file) ? U_STREAM_END : U_STREAM_ERROR;
}

static void stream_close(void *user_data)
{
    FILE *file = user_data;
    if (file)
        fclose(file);
}

int static_init(static_config_t *config, const char *root)
{
    if (!config || !root)
        return -1;
    if (realpath(root, config->root_real) == NULL)
        return -1;
    struct stat st;
    if (stat(config->root_real, &st) != 0 || !S_ISDIR(st.st_mode))
        return -1;
    return 0;
}

int static_file_cb(const struct _u_request *request,
                   struct _u_response *response, void *user_data)
{
    const static_config_t *config = user_data;
    char candidate[PATH_MAX];
    char resolved[PATH_MAX];
    struct stat info;
    FILE *file;

    if (strcmp(request->http_verb, "GET") != 0 &&
        strcmp(request->http_verb, "HEAD") != 0)
        return respond_text(response, 405, "Method Not Allowed");

    const char *path = request->url_path ? request->url_path : "/";
    if (strstr(path, "..") != NULL)
        return respond_text(response, 404, "Not Found");

    const char *relative = path;
    while (*relative == '/')
        relative++;
    if (*relative == '\0')
        relative = "index.html";

    if (snprintf(candidate, sizeof(candidate), "%s/%s", config->root_real,
                 relative) >= (int)sizeof(candidate))
        return respond_text(response, 414, "URI Too Long");
    if (realpath(candidate, resolved) == NULL)
        return respond_text(response, 404, "Not Found");

    size_t root_len = strlen(config->root_real);
    if (strncmp(resolved, config->root_real, root_len) != 0 ||
        (resolved[root_len] != '\0' && resolved[root_len] != '/'))
        return respond_text(response, 403, "Forbidden");

    file = fopen(resolved, "rb");
    if (!file)
        return respond_text(response, 404, "Not Found");
    if (fstat(fileno(file), &info) != 0 || !S_ISREG(info.st_mode)) {
        fclose(file);
        return respond_text(response, 404, "Not Found");
    }

    ulfius_add_header_to_response(response, "Content-Type", mime_type(resolved));
    ulfius_add_header_to_response(response, "Cache-Control", "no-cache");
    ulfius_add_header_to_response(response, "X-Content-Type-Options",
                                  "nosniff");

    if (ulfius_set_stream_response(response, 200, stream_read, stream_close,
                                   (uint64_t)info.st_size, STREAM_BLOCK_SIZE,
                                   file) != U_OK) {
        fclose(file);
        return respond_text(response, 500, "Server Error");
    }
    return U_CALLBACK_COMPLETE;
}
