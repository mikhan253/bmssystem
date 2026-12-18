#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "bms/config.h"
#include "bms/ipc.h"
#include "bms/log.h"
#include "bms/protocol.h"
#include "bms/util.h"
#include "checks.h"
#include "mqtt.h"

#define MON_MAX_SUBSCRIBERS 16

static volatile sig_atomic_t g_stop;

typedef struct {
    struct sockaddr_un addr;
    socklen_t len;
} subscriber;

static subscriber g_subs[MON_MAX_SUBSCRIBERS];
static unsigned g_sub_count;
static int g_sock = -1;
static char g_sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void pub_close(void)
{
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
    if (g_sock_path[0]) {
        unlink(g_sock_path);
        g_sock_path[0] = '\0';
    }
    g_sub_count = 0;
}

static int pub_init(const char *path)
{
    if (!path || !*path)
        return BMS_OK;
    if (strlen(path) >= sizeof(g_sock_path))
        return BMS_ERR_RANGE;

    g_sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (g_sock < 0)
        return BMS_ERR_IO;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    bms_strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
    unlink(path);
    if (bind(g_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(g_sock);
        g_sock = -1;
        return BMS_ERR_IO;
    }
    chmod(path, 0660);
    bms_strlcpy(g_sock_path, path, sizeof(g_sock_path));
    return BMS_OK;
}

static void pub_receive(void)
{
    if (g_sock < 0)
        return;
    for (;;) {
        char byte;
        struct sockaddr_un addr;
        socklen_t len = sizeof(addr);
        ssize_t n = recvfrom(g_sock, &byte, 1, 0, (struct sockaddr *)&addr,
                             &len);
        if (n < 0)
            break;
        if (n != 1)
            continue;
        if (byte == 'S' || byte == 's') {
            int found = 0;
            for (unsigned i = 0; i < g_sub_count; i++) {
                if (g_subs[i].len == len &&
                    memcmp(&g_subs[i].addr, &addr, len) == 0) {
                    found = 1;
                    break;
                }
            }
            if (!found && g_sub_count < MON_MAX_SUBSCRIBERS) {
                g_subs[g_sub_count].addr = addr;
                g_subs[g_sub_count].len = len;
                g_sub_count++;
            }
        } else if (byte == 'U' || byte == 'u') {
            for (unsigned i = 0; i < g_sub_count; i++) {
                if (g_subs[i].len == len &&
                    memcmp(&g_subs[i].addr, &addr, len) == 0) {
                    g_subs[i] = g_subs[g_sub_count - 1];
                    g_sub_count--;
                    break;
                }
            }
        }
    }
}

static unsigned char *g_pub_buffer;
static size_t g_pub_capacity;

static void pub_send(const bms_snapshot *snapshot)
{
    if (g_sock < 0 || g_sub_count == 0)
        return;

    size_t length = 0;
    int rc = bms_cbor_encode_snapshot_into(snapshot, g_pub_buffer,
                                           g_pub_capacity, &length);
    if (rc == BMS_ERR_NOMEM) {
        unsigned char *grown = realloc(g_pub_buffer, length);
        if (!grown)
            return;
        g_pub_buffer = grown;
        g_pub_capacity = length;
        rc = bms_cbor_encode_snapshot_into(snapshot, g_pub_buffer,
                                           g_pub_capacity, &length);
    }
    if (rc != BMS_OK)
        return;

    for (unsigned i = 0; i < g_sub_count;) {
        ssize_t n = sendto(g_sock, g_pub_buffer, length, MSG_DONTWAIT,
                           (struct sockaddr *)&g_subs[i].addr,
                           g_subs[i].len);
        if (n < 0) {
            if (errno == ENOENT || errno == ECONNREFUSED) {
                g_subs[i] = g_subs[g_sub_count - 1];
                g_sub_count--;
                continue;
            }
            /* EAGAIN: Abonnent kommt nicht hinterher, diesen Zyklus
             * überspringen, aber nicht abmelden. */
        }
        i++;
    }
}

typedef struct {
    char key[48];
    uint64_t last_ms;
} dedup_entry;

static dedup_entry g_dedup[32];

static int should_emit(const char *key, bms_mon_severity severity,
                       uint64_t now_ms, uint32_t repeat_ms)
{
    if (severity == BMS_MON_INFO)
        return 1;
    for (size_t i = 0; i < sizeof(g_dedup) / sizeof(g_dedup[0]); i++) {
        if (strcmp(g_dedup[i].key, key) == 0) {
            if (now_ms - g_dedup[i].last_ms < repeat_ms)
                return 0;
            g_dedup[i].last_ms = now_ms;
            return 1;
        }
        if (g_dedup[i].key[0] == '\0') {
            bms_strlcpy(g_dedup[i].key, key, sizeof(g_dedup[i].key));
            g_dedup[i].last_ms = now_ms;
            return 1;
        }
    }
    return 1;
}

static void emit_report(const bms_mon_report *report, int to_stdout,
                        uint32_t repeat_ms, uint64_t now_ms)
{
    for (unsigned i = 0; i < report->count; i++) {
        const bms_mon_event *ev = &report->events[i];
        if (!should_emit(ev->key, ev->severity, now_ms, repeat_ms))
            continue;
        switch (ev->severity) {
        case BMS_MON_ERROR:
            BMS_LOGE("%s", ev->text);
            break;
        case BMS_MON_WARNING:
            BMS_LOGW("%s", ev->text);
            break;
        default:
            BMS_LOGI("%s", ev->text);
            break;
        }
        if (to_stdout)
            printf("%s\n", ev->text);
    }
    if (to_stdout)
        fflush(stdout);
}

static void print_summary(const bms_snapshot *snapshot)
{
    printf("cycle=%u bus=%.2fV valid=%u current=%.1fA soc=%.1f%% faults=%u",
           snapshot->hdr.cycle, snapshot->hdr.bus_voltage,
           snapshot->hdr.bus_voltage_valid, snapshot->hdr.total_current,
           snapshot->hdr.total_soc, snapshot->hdr.packs_with_faults);
    uint32_t packs = snapshot->hdr.pack_count;
    if (packs > BMS_MAX_PACKS)
        packs = BMS_MAX_PACKS;
    for (uint32_t i = 0; i < packs; i++) {
        const bms_pack_pdo *p = &snapshot->packs[i];
        printf(" | P%u %.1f%%/%.1fA/%s%s", p->id, p->soc, p->current,
               bms_afe_state_name((bms_afe_state)p->afe_state),
               p->faults ? "/FAULT" : "");
    }
    printf("\n");
    fflush(stdout);
}

static void usage(FILE *out)
{
    fprintf(out,
            "bmsmonitord - überwacht bmsd und verteilt Messdaten\n\n"
            "  -s, --shm NAME       Shared-Memory-Name (Standard: /bmsd_v1)\n"
            "  -c, --config DIR     global.bin lesen (ShMem/Socket-Defaults)\n"
            "  -S, --socket PATH    Unix-Datagram-Socket für Abonnenten\n"
            "      --no-socket      Socket deaktivieren\n"
            "      --stdout         Ereignisse und Zusammenfassung ausgeben\n"
            "      --repeat MS      Wiederholungsintervall (Standard 30000)\n"
            "      --once           einen Snapshot prüfen und beenden\n"
            "      --no-syslog      nicht nach Syslog schreiben\n"
            "  -v, --verbose        zusätzlich auf stderr loggen\n"
            "  -h, --help           diese Hilfe\n\n"
            "Abonnenten binden einen Unix-Datagram-Socket und senden 'S' an\n"
            "den Monitor-Socket. Danach erhalten sie jeden Zyklus einen\n"
            "CBOR-Snapshot. 'U' meldet sie wieder ab.\n");
}

int main(int argc, char **argv)
{
    static const struct option long_opts[] = {
        {"shm", required_argument, NULL, 's'},
        {"config", required_argument, NULL, 'c'},
        {"socket", required_argument, NULL, 'S'},
        {"no-socket", no_argument, NULL, 1000},
        {"stdout", no_argument, NULL, 1001},
        {"repeat", required_argument, NULL, 1002},
        {"once", no_argument, NULL, 1003},
        {"no-syslog", no_argument, NULL, 1004},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };

    const char *shm_name = "/bmsd_v1";
    char shm_buf[BMS_SHM_NAME_MAX];
    int shm_given = 0;
    const char *config_dir = NULL;
    const char *socket_path = "/run/bmsmonitord.sock";
    char socket_buf[sizeof(g_sock_path)];
    int socket_given = 0;
    int use_socket = 1;
    int to_stdout = 0;
    int once = 0;
    int verbose = 0;
    int use_syslog = 1;
    uint32_t repeat_ms = 30000;

    int c;
    while ((c = getopt_long(argc, argv, "s:c:S:vh", long_opts, NULL)) != -1) {
        switch (c) {
        case 's':
            shm_name = optarg;
            shm_given = 1;
            break;
        case 'c':
            config_dir = optarg;
            break;
        case 'S':
            socket_path = optarg;
            socket_given = 1;
            break;
        case 1000:
            use_socket = 0;
            break;
        case 1001:
            to_stdout = 1;
            break;
        case 1002: {
            char *end = NULL;
            errno = 0;
            unsigned long value = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0' ||
                value > 86400000ul) {
                fprintf(stderr, "--repeat erwartet 0..86400000 ms: %s\n",
                        optarg);
                return 2;
            }
            repeat_ms = (uint32_t)value;
            break;
        }
        case 1003:
            once = 1;
            break;
        case 1004:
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

    bms_global_config global;
    bms_config_global_defaults(&global);
    if (config_dir) {
        char path[512], err[128];
        snprintf(path, sizeof(path), "%s/global.bin", config_dir);
        if (bms_config_read(path, BMS_MAGIC_GLOBAL, &global, sizeof(global),
                            err, sizeof(err)) == BMS_OK) {
            if (!shm_given) {
                bms_strlcpy(shm_buf, global.shm_name, sizeof(shm_buf));
                shm_name = shm_buf;
            }
            if (!socket_given) {
                bms_strlcpy(socket_buf, global.monitor_socket,
                            sizeof(socket_buf));
                socket_path = socket_buf;
            }
        } else {
            fprintf(stderr, "Warnung: %s nicht lesbar (%s)\n", path, err);
        }
    }

    bms_log_init("bmsmonitord", verbose, use_syslog);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);

    if (use_socket) {
        if (pub_init(socket_path) != BMS_OK)
            BMS_LOGW("Monitor-Socket '%s' nicht anlegbar - "
                     "Weiterbetrieb ohne Datenverteilung",
                     socket_path);
        else
            BMS_LOGI("Datenverteilung auf %s", socket_path);
    }

    bms_monitor_state state;
    bms_monitor_init(&state);

    bms_mqtt_writer mqtt;
    char mqtt_err[128];
    if (bms_mqtt_init(&mqtt, &global, mqtt_err, sizeof(mqtt_err)) != BMS_OK) {
        BMS_LOGW("MQTT nicht aktiv: %s", mqtt_err);
    } else if (mqtt.enabled) {
        BMS_LOGI("MQTT-Publisher aktiv: %s:%u, Topic %s, Intervall %u s",
                 mqtt.host, mqtt.port, mqtt.topic, mqtt.interval_s);
    }

    /* Einmalig vor dem Betrieb: kein malloc pro Zyklus. */
    g_pub_capacity = 8192u;
    g_pub_buffer = malloc(g_pub_capacity);
    if (!g_pub_buffer)
        g_pub_capacity = 0;
    bms_shm *shm = NULL;
    dev_t dev = 0;
    ino_t ino = 0;
    uint32_t last_doorbell = 0;
    uint64_t last_ident_check = 0;
    uint64_t start_ms = bms_now_ms();
    int waiting_logged = 0;

    while (!g_stop) {
        if (!shm) {
            int rc = bms_ipc_open(shm_name, 0, &shm);
            if (rc != BMS_OK) {
                if (!waiting_logged) {
                    BMS_LOGW("Warte auf bmsd (ShMem %s, Fehler %d)", shm_name,
                             rc);
                    waiting_logged = 1;
                }
                bms_sleep_ms(500);
                if (once && bms_now_ms() - start_ms > 3000u) {
                    BMS_LOGE("bmsd nicht erreichbar (--once)");
                    pub_close();
                    bms_log_close();
                    return 1;
                }
                continue;
            }
            waiting_logged = 0;
            bms_ipc_identity(shm_name, &dev, &ino);
            last_doorbell = 0;
            BMS_LOGI("Mit bmsd verbunden (%s)", shm_name);
        }

        uint64_t now_ms = bms_now_ms();
        if (now_ms - last_ident_check > 2000u) {
            dev_t d;
            ino_t i;
            last_ident_check = now_ms;
            if (bms_ipc_identity(shm_name, &d, &i) == 0 &&
                (d != dev || i != ino)) {
                BMS_LOGI("bmsd hat Shared Memory neu angelegt - verbinde neu");
                bms_ipc_close(shm);
                shm = NULL;
                continue;
            }
        }

        pub_receive();

        int wait_rc = bms_ipc_wait(shm, last_doorbell, 1000, &last_doorbell);
        if (wait_rc < 0) {
            bms_ipc_close(shm);
            shm = NULL;
            continue;
        }

        bms_snapshot snapshot;
        if (bms_snapshot_read(shm, &snapshot) != BMS_OK)
            continue;

        bms_mon_report report;
        bms_monitor_check(&state, &snapshot, now_ms, 3000, &report);
        emit_report(&report, to_stdout, repeat_ms, now_ms);
        if (wait_rc == 0)
            pub_send(&snapshot);

        if (to_stdout && wait_rc == 0)
            print_summary(&snapshot);

        if (mqtt.enabled) {
            bms_mqtt_service(&mqtt, now_ms);
            if (wait_rc == 0) {
                uint32_t packs = snapshot.hdr.pack_count;
                if (packs > BMS_MAX_PACKS)
                    packs = BMS_MAX_PACKS;
                if (mqtt.row_count + packs > mqtt.batch_rows)
                    (void)bms_mqtt_flush(&mqtt, now_ms);
                bms_mqtt_add(&mqtt, &snapshot);
            }
            if (bms_mqtt_due(&mqtt, now_ms))
                (void)bms_mqtt_flush(&mqtt, now_ms);
        }

        if (once)
            break;
    }

    pub_close();
    if (shm)
        bms_ipc_close(shm);
    if (mqtt.enabled)
        (void)bms_mqtt_flush(&mqtt, bms_now_ms());
    bms_mqtt_free(&mqtt);
    free(g_pub_buffer);
    g_pub_buffer = NULL;
    g_pub_capacity = 0;
    bms_log_close();
    return 0;
}
