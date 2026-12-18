#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "bms/common.h"
#include "bms/config.h"
#include "bms/ipc.h"
#include "bms/model.h"
#include "bms/util.h"
#include "bms_test.h"
#include "mqtt.h"

#define FAKE_MAX_PAYLOADS 4

typedef struct {
    int listen_fd;
    char payloads[FAKE_MAX_PAYLOADS][BMS_MQTT_PAYLOAD_CAPACITY];
    int payload_count;
    char topic[BMS_MQTT_TOPIC_MAX];
    int saw_disconnect;
    int error;
} fake_broker;

static int read_exact(int fd, void *buf, size_t len)
{
    unsigned char *p = buf;
    size_t off = 0;
    while (off < len) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 3000) <= 0)
            return -1;
        ssize_t n = recv(fd, p + off, len - off, 0);
        if (n <= 0)
            return -1;
        off += (size_t)n;
    }
    return 0;
}

static int read_varint(int fd, size_t *out)
{
    size_t value = 0;
    size_t mult = 1;
    for (int i = 0; i < 4; i++) {
        unsigned char b;
        if (read_exact(fd, &b, 1) != 0)
            return -1;
        value += (size_t)(b & 0x7Fu) * mult;
        if (!(b & 0x80u)) {
            *out = value;
            return 0;
        }
        mult *= 128u;
    }
    return -1;
}

static void *broker_thread(void *arg)
{
    fake_broker *fb = arg;
    struct pollfd pfd;
    pfd.fd = fb->listen_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 3000) <= 0) {
        fb->error = 1;
        return NULL;
    }

    int fd = accept(fb->listen_fd, NULL, NULL);
    if (fd < 0) {
        fb->error = 1;
        return NULL;
    }

    /* CONNECT lesen. */
    unsigned char first;
    size_t remaining = 0;
    unsigned char pkt[BMS_MQTT_PAYLOAD_CAPACITY + 256];
    if (read_exact(fd, &first, 1) != 0 || first != 0x10 ||
        read_varint(fd, &remaining) != 0 || remaining > sizeof(pkt) ||
        read_exact(fd, pkt, remaining) != 0) {
        fb->error = 1;
        close(fd);
        return NULL;
    }
    /* Protokollname "MQTT", Level 4. */
    if (remaining < 6 || memcmp(pkt, "\x00\x04MQTT", 6) != 0 ||
        remaining < 7 || pkt[6] != 0x04) {
        fb->error = 1;
        close(fd);
        return NULL;
    }

    static const unsigned char connack[4] = {0x20, 0x02, 0x00, 0x00};
    if (send(fd, connack, sizeof(connack), MSG_NOSIGNAL) !=
        (ssize_t)sizeof(connack)) {
        fb->error = 1;
        close(fd);
        return NULL;
    }

    for (;;) {
        if (read_exact(fd, &first, 1) != 0)
            break;
        if (first == 0xE0) {
            if (read_varint(fd, &remaining) != 0)
                fb->error = 1;
            fb->saw_disconnect = 1;
            break;
        }
        if (first != 0x30) {
            fb->error = 1;
            break;
        }
        if (read_varint(fd, &remaining) != 0 || remaining > sizeof(pkt)) {
            fb->error = 1;
            break;
        }
        if (read_exact(fd, pkt, remaining) != 0) {
            fb->error = 1;
            break;
        }
        if (remaining < 2) {
            fb->error = 1;
            break;
        }
        size_t topic_len = ((size_t)pkt[0] << 8) | pkt[1];
        if (topic_len + 2 > remaining) {
            fb->error = 1;
            break;
        }
        size_t payload_len = remaining - 2 - topic_len;
        size_t tcopy = topic_len < sizeof(fb->topic) - 1 ? topic_len
                                                        : sizeof(fb->topic) - 1;
        memcpy(fb->topic, pkt + 2, tcopy);
        fb->topic[tcopy] = '\0';
        if (fb->payload_count < FAKE_MAX_PAYLOADS) {
            size_t copy = payload_len;
            if (copy >= BMS_MQTT_PAYLOAD_CAPACITY)
                copy = BMS_MQTT_PAYLOAD_CAPACITY - 1;
            memcpy(fb->payloads[fb->payload_count], pkt + 2 + topic_len, copy);
            fb->payloads[fb->payload_count][copy] = '\0';
            fb->payload_count++;
        }
    }

    close(fd);
    return NULL;
}

static int make_listener(uint32_t *port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 1) != 0) {
        close(fd);
        return -1;
    }

    socklen_t len = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &len) != 0) {
        close(fd);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    return fd;
}

static int free_port(uint32_t *port)
{
    int fd = make_listener(port);
    if (fd < 0)
        return -1;
    close(fd);
    return 0;
}

static int make_listener_on(uint32_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 1) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void fill_snapshot(bms_snapshot *snap, uint32_t cycle, uint32_t packs)
{
    memset(snap, 0, sizeof(*snap));
    snap->hdr.pack_count = packs;
    snap->hdr.cycle = cycle;
    snap->hdr.timestamp_s = 1700000000u + cycle;
    snap->hdr.timestamp_ns = 123000000u;
    snap->hdr.bus_voltage = 52.0f;
    snap->hdr.bus_voltage_valid = 1;

    for (uint32_t i = 0; i < packs; i++) {
        bms_pack_pdo *p = &snap->packs[i];
        p->id = i + 1;
        p->valid = 1;
        p->pack_voltage = 52.5f + (float)i;
        p->cell_sum_voltage = 52.4f + (float)i;
        p->current = -10.0f - (float)i;
        p->soc = 60.0f + (float)i;
        p->available_charge_current = 125.0f;
        p->available_discharge_current = -125.0f;
        p->power_state = BMS_POWER_ON;
        p->afe_state = BMS_AFE_RUN;
        p->mosfet_status = BMS_MOS_CHG | BMS_MOS_DSG;
        p->balancing_mask = (i == 0) ? 0x20u : 0u;
        for (unsigned c = 0; c < BMS_CELLS_PER_PACK; c++)
            p->cell_voltage[c] = 3.30f + 0.001f * (float)c;
        for (unsigned t = 0; t < BMS_NTC_PER_PACK; t++)
            p->ntc_temperature[t] = 20.0f + (float)t + (float)i;
    }
}

static void make_config(bms_global_config *cfg, uint32_t port)
{
    bms_config_global_defaults(cfg);
    cfg->mqtt_enabled = 1;
    bms_strlcpy(cfg->mqtt_host, "127.0.0.1", sizeof(cfg->mqtt_host));
    cfg->mqtt_port = port;
    bms_strlcpy(cfg->mqtt_client_id, "test-client",
                sizeof(cfg->mqtt_client_id));
    bms_strlcpy(cfg->mqtt_topic, "bms/test", sizeof(cfg->mqtt_topic));
    cfg->mqtt_interval_s = 10;
    cfg->mqtt_timeout_ms = 1000;
    cfg->mqtt_batch_rows = 64;
}

TEST(test_publish)
{
    uint32_t port = 0;
    int listen_fd = make_listener(&port);
    CHECK(listen_fd >= 0);
    if (listen_fd < 0)
        return;

    fake_broker fb;
    memset(&fb, 0, sizeof(fb));
    fb.listen_fd = listen_fd;

    pthread_t th;
    CHECK_INT(pthread_create(&th, NULL, broker_thread, &fb), 0);

    bms_global_config cfg;
    char err[128];
    make_config(&cfg, port);

    bms_mqtt_writer w;
    CHECK_INT(bms_mqtt_init(&w, &cfg, err, sizeof(err)), BMS_OK);
    CHECK_INT(w.enabled, 1);

    bms_snapshot snap;
    fill_snapshot(&snap, 7, 2);
    bms_mqtt_add(&w, &snap);
    fill_snapshot(&snap, 8, 2);
    bms_mqtt_add(&w, &snap);
    CHECK_INT(w.row_count, 4);

    CHECK_INT(bms_mqtt_flush(&w, 1000), BMS_OK);
    CHECK_INT(w.row_count, 0);
    CHECK_INT(w.connected, 1);

    bms_mqtt_free(&w);
    pthread_join(th, NULL);
    close(listen_fd);

    CHECK_INT(fb.error, 0);
    CHECK_INT(fb.payload_count, 2);
    CHECK_INT(fb.saw_disconnect, 1);
    CHECK_STREQ(fb.topic, "bms/test");
    if (fb.payload_count == 2) {
        CHECK(strstr(fb.payloads[0], "\"cycle\":7") != NULL);
        CHECK(strstr(fb.payloads[0], "\"packs\":[") != NULL);
        CHECK(strstr(fb.payloads[0], "\"id\":1") != NULL);
        CHECK(strstr(fb.payloads[0], "\"id\":2") != NULL);
        CHECK(strstr(fb.payloads[0], "\"cells\":[") != NULL);
        CHECK(strstr(fb.payloads[0], "\"temps\":[") != NULL);
        CHECK(strstr(fb.payloads[1], "\"cycle\":8") != NULL);
    }
}

TEST(test_unreachable_discards)
{
    uint32_t port = 0;
    CHECK_INT(free_port(&port), 0);

    bms_global_config cfg;
    char err[128];
    make_config(&cfg, port);
    cfg.mqtt_timeout_ms = 500;

    bms_mqtt_writer w;
    CHECK_INT(bms_mqtt_init(&w, &cfg, err, sizeof(err)), BMS_OK);

    bms_snapshot snap;
    fill_snapshot(&snap, 1, 2);
    bms_mqtt_add(&w, &snap);
    CHECK_INT(w.row_count, 2);

    CHECK(bms_mqtt_flush(&w, 1000) != BMS_OK);
    CHECK_INT(w.row_count, 0);
    bms_mqtt_free(&w);
}

TEST(test_reconnect)
{
    uint32_t port = 0;
    CHECK_INT(free_port(&port), 0);

    bms_global_config cfg;
    char err[128];
    make_config(&cfg, port);
    cfg.mqtt_timeout_ms = 200;
    cfg.mqtt_reconnect_s = 1;

    bms_mqtt_writer w;
    CHECK_INT(bms_mqtt_init(&w, &cfg, err, sizeof(err)), BMS_OK);

    /* Erster Versuch ohne Broker schlaegt fehl. */
    uint64_t now = bms_now_ms();
    bms_mqtt_service(&w, now);
    CHECK_INT(w.connected, 0);

    /* Broker kommt hoch; nach dem Reconnect-Intervall erneut versuchen. */
    int listen_fd = make_listener_on(port);
    CHECK(listen_fd >= 0);
    if (listen_fd < 0) {
        bms_mqtt_free(&w);
        return;
    }

    fake_broker fb;
    memset(&fb, 0, sizeof(fb));
    fb.listen_fd = listen_fd;
    pthread_t th;
    CHECK_INT(pthread_create(&th, NULL, broker_thread, &fb), 0);

    bms_snapshot snap;
    fill_snapshot(&snap, 21, 1);
    bms_mqtt_add(&w, &snap);

    bms_sleep_ms(1100);
    now = bms_now_ms();
    bms_mqtt_service(&w, now);
    CHECK_INT(w.connected, 1);

    CHECK_INT(bms_mqtt_flush(&w, now), BMS_OK);
    bms_mqtt_free(&w);
    pthread_join(th, NULL);
    close(listen_fd);

    CHECK_INT(fb.error, 0);
    CHECK_INT(fb.payload_count, 1);
    CHECK_INT(fb.saw_disconnect, 1);
    if (fb.payload_count == 1)
        CHECK(strstr(fb.payloads[0], "\"cycle\":21") != NULL);
}

TEST(test_build_cycle)
{
    bms_mqtt_row rows[2];
    memset(rows, 0, sizeof(rows));
    rows[0].ts_ms = 1700000000123LL;
    rows[0].cycle = 42;
    rows[0].pack_id = 1;
    rows[0].bus_voltage = 52.1f;
    rows[0].bus_valid = 1;
    rows[0].voltage = 52.2f;
    rows[0].current = -3.5f;
    rows[0].cell_sum = 52.0f;
    rows[0].soc = 55.0f;
    rows[0].valid = 1;
    for (unsigned c = 0; c < BMS_CELLS_PER_PACK; c++)
        rows[0].cell_voltage[c] = 3.25f;
    for (unsigned t = 0; t < BMS_NTC_PER_PACK; t++)
        rows[0].ntc_temperature[t] = 22.0f;

    rows[1] = rows[0];
    rows[1].pack_id = 2;

    bms_mqtt_writer w;
    memset(&w, 0, sizeof(w));
    w.rows = rows;
    w.row_count = 2;

    char buf[4096];
    int n = bms_mqtt_build_cycle(&w, 0, 2, buf, sizeof(buf));
    CHECK(n > 0);
    if (n > 0) {
        CHECK(strstr(buf, "\"ts\":1700000000123") != NULL);
        CHECK(strstr(buf, "\"cycle\":42") != NULL);
        CHECK(strstr(buf, "\"id\":1") != NULL);
        CHECK(strstr(buf, "\"id\":2") != NULL);
        CHECK(strstr(buf, "\"voltage\":52.2000") != NULL);
        CHECK(strstr(buf, "\"soc\":55.0000") != NULL);
        CHECK(strstr(buf, "\"soh\"") == NULL);
        CHECK(strstr(buf, "\"temps\":[22.0000") != NULL);
    }

    /* Zu kleiner Puffer -> -1. */
    CHECK_INT(bms_mqtt_build_cycle(&w, 0, 2, buf, 32), -1);
}

static void run_tests(void)
{
    RUN(test_publish);
    RUN(test_unreachable_discards);
    RUN(test_reconnect);
    RUN(test_build_cycle);
}

TEST_MAIN("monitord/mqtt")
