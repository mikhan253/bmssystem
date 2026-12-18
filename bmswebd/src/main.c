#include <arpa/inet.h>
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ulfius.h>

#include "bms/config.h"
#include "bms/log.h"
#include "bms/util.h"
#include "http_api.h"
#include "http_static.h"
#include "web_state.h"

#define DEFAULT_PORT 8080
#define DEFAULT_WEBROOT "web"
#define MAX_COMMAND_BODY 8192

static void usage(FILE *out)
{
    fprintf(out,
            "bmswebd - HTTP/CBOR-Webserver für bmsd\n\n"
            "  -p, --port PORT     TCP-Port (Standard: %d)\n"
            "  -b, --bind ADDR     IPv4-Adresse (Standard: alle Interfaces)\n"
            "  -r, --webroot DIR   Verzeichnis mit index.html (Standard: %s)\n"
            "  -s, --shm NAME      Shared-Memory-Name (Standard: /bmsd_v1)\n"
            "  -c, --config DIR    global.bin für Default-ShMem lesen\n"
            "      --no-syslog     nicht nach Syslog schreiben\n"
            "  -v, --verbose       zusätzlich auf stderr loggen\n"
            "  -h, --help          diese Hilfe\n\n"
            "API:\n"
            "  GET  /api/v1/data       Messwerte als CBOR\n"
            "  POST /api/v1/command    {\"action\":\"charge\",\"enable\":true,\n"
            "                           \"pack\":\"all\"|N}\n"
            "  GET  /api/v1/info       Statusinformationen (JSON)\n"
            "  GET  /healthz           liveness/readyness\n",
            DEFAULT_PORT, DEFAULT_WEBROOT);
}

static int parse_port(const char *text, unsigned int *port)
{
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 1 ||
        value > 65535)
        return -1;
    *port = (unsigned int)value;
    return 0;
}

static int executable_dir(char *buffer, size_t length)
{
    ssize_t count = readlink("/proc/self/exe", buffer, length - 1);
    if (count <= 0 || (size_t)count >= length)
        return -1;
    buffer[count] = '\0';
    char *slash = strrchr(buffer, '/');
    if (!slash)
        return -1;
    *slash = '\0';
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option long_opts[] = {
        {"port", required_argument, NULL, 'p'},
        {"bind", required_argument, NULL, 'b'},
        {"webroot", required_argument, NULL, 'r'},
        {"shm", required_argument, NULL, 's'},
        {"config", required_argument, NULL, 'c'},
        {"no-syslog", no_argument, NULL, 1000},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };

    unsigned int port = DEFAULT_PORT;
    const char *bind_ip = NULL;
    const char *webroot = DEFAULT_WEBROOT;
    int webroot_given = 0;
    const char *shm_name = "/bmsd_v1";
    char shm_buf[BMS_SHM_NAME_MAX];
    int shm_given = 0;
    const char *config_dir = NULL;
    int verbose = 0;
    int use_syslog = 1;

    int c;
    while ((c = getopt_long(argc, argv, "p:b:r:s:c:vh", long_opts, NULL)) !=
           -1) {
        switch (c) {
        case 'p':
            if (parse_port(optarg, &port) != 0) {
                fprintf(stderr, "Ungueltiger Port: %s\n", optarg);
                return 2;
            }
            break;
        case 'b':
            bind_ip = optarg;
            break;
        case 'r':
            webroot = optarg;
            webroot_given = 1;
            break;
        case 's':
            shm_name = optarg;
            shm_given = 1;
            break;
        case 'c':
            config_dir = optarg;
            break;
        case 1000:
            use_syslog = 0;
            break;
        case 'v':
            verbose = 1;
            break;
        case 'h':
            usage(stdout);
            return 0;
        default:
            usage(stderr);
            return 2;
        }
    }

    if (!shm_given && config_dir) {
        bms_global_config global;
        char err[128];
        if (bms_config_read_global(config_dir, &global, err, sizeof(err)) ==
            BMS_OK) {
            bms_strlcpy(shm_buf, global.shm_name, sizeof(shm_buf));
            shm_name = shm_buf;
        }
    }

    bms_log_init("bmswebd", verbose, use_syslog);

    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGQUIT);
    if (sigprocmask(SIG_BLOCK, &block, NULL) != 0) {
        BMS_LOGE("Signalmaske nicht setzbar: %s", strerror(errno));
        bms_log_close();
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    web_state *state = web_state_create(shm_name);
    if (!state) {
        BMS_LOGE("Web-Zustand nicht anlegbar");
        bms_log_close();
        return 1;
    }
    if (web_state_start(state) != BMS_OK) {
        BMS_LOGE("Publisher-Thread nicht startbar");
        web_state_destroy(state);
        bms_log_close();
        return 1;
    }

    static_config_t web;
    char fallback[PATH_MAX];
    if (static_init(&web, webroot) != 0) {
        int ok = 0;
        if (!webroot_given && executable_dir(fallback, sizeof(fallback)) == 0) {
            char candidate[PATH_MAX * 2];
            int n = snprintf(candidate, sizeof(candidate), "%s/%s", fallback,
                             DEFAULT_WEBROOT);
            if (n < 0 || (size_t)n >= sizeof(candidate))
                candidate[0] = '\0';
            if (candidate[0] && static_init(&web, candidate) == 0) {
                BMS_LOGI("Webroot '%s' nicht gefunden, nutze '%s'", webroot,
                         candidate);
                ok = 1;
            } else {
                n = snprintf(candidate, sizeof(candidate),
                             "%s/../share/bmswebd", fallback);
                if (n < 0 || (size_t)n >= sizeof(candidate))
                    candidate[0] = '\0';
                if (candidate[0] && static_init(&web, candidate) == 0) {
                    BMS_LOGI("Webroot '%s' nicht gefunden, nutze '%s'",
                             webroot, candidate);
                    ok = 1;
                }
            }
        }
        if (!ok) {
            BMS_LOGE("Webroot '%s' nicht lesbar", webroot);
            web_state_destroy(state);
            bms_log_close();
            return 1;
        }
    }

    struct sockaddr_in bind_addr;
    struct sockaddr_in *bind_address = NULL;
    if (bind_ip) {
        memset(&bind_addr, 0, sizeof(bind_addr));
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_port = htons((uint16_t)port);
        if (inet_pton(AF_INET, bind_ip, &bind_addr.sin_addr) != 1) {
            BMS_LOGE("Ungueltige Bind-Adresse: %s", bind_ip);
            web_state_destroy(state);
            bms_log_close();
            return 1;
        }
        bind_address = &bind_addr;
    }

    struct _u_instance instance;
    if (ulfius_init_instance(&instance, port, bind_address, NULL) != U_OK) {
        BMS_LOGE("ulfius_init_instance fehlgeschlagen");
        web_state_destroy(state);
        bms_log_close();
        return 1;
    }
    instance.max_post_body_size = MAX_COMMAND_BODY;
    instance.timeout = 30;

    if (ulfius_add_endpoint_by_val(&instance, "GET", NULL, "/api/v1/data", 0,
                                   &api_data_cb, state) != U_OK ||
        ulfius_add_endpoint_by_val(&instance, "POST", NULL, "/api/v1/command",
                                   0, &api_command_cb, state) != U_OK ||
        ulfius_add_endpoint_by_val(&instance, "GET", NULL, "/api/v1/info", 0,
                                   &api_info_cb, state) != U_OK ||
        ulfius_add_endpoint_by_val(&instance, "GET", NULL, "/healthz", 0,
                                   &api_health_cb, state) != U_OK ||
        ulfius_set_default_endpoint(&instance, &static_file_cb, &web) != U_OK) {
        BMS_LOGE("Endpunkte konnten nicht registriert werden");
        ulfius_clean_instance(&instance);
        web_state_destroy(state);
        bms_log_close();
        return 1;
    }

    if (ulfius_start_framework(&instance) != U_OK) {
        BMS_LOGE("HTTP-Server konnte nicht auf Port %u starten "
                 "(belegt? Ports < 1024 brauchen Root/CAP_NET_BIND_SERVICE)",
                 port);
        ulfius_clean_instance(&instance);
        web_state_destroy(state);
        bms_log_close();
        return 1;
    }

    BMS_LOGI("bmswebd laeuft auf Port %u, Webroot %s, ShMem %s", instance.port,
             web.root_real, shm_name);

    int sig = 0;
    sigwait(&block, &sig);
    BMS_LOGI("Signal %d: bmswebd wird beendet", sig);

    ulfius_stop_framework(&instance);
    ulfius_clean_instance(&instance);
    web_state_stop(state);
    web_state_destroy(state);
    bms_log_close();
    return 0;
}
