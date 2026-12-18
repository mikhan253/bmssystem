/*
 * mqtt.c - Puffer und MQTT-3.1.1-Publisher (QoS 0) fuer bmsmonitord.
 *
 * bmsmonitord sammelt die Messwerte jedes neuen Zyklus in einem festen
 * Puffer. Alle `mqtt_interval_s` Sekunden wird eine Verbindung zum Broker
 * aufgebaut, fuer jeden gepufferten Zyklus eine JSON-Nachricht publiziert
 * und die Verbindung wieder getrennt. Ist der Broker nicht erreichbar oder
 * schlaegt das Senden fehl, wird der Puffer verworfen (kein Retry).
 *
 * Es wird ausschliesslich beim Start Speicher allokiert.
 */
#include "mqtt.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "bms/log.h"
#include "bms/util.h"

static void mqtt_discard(bms_mqtt_writer *w);

/* EAGAIN und EWOULDBLOCK sind auf Linux identisch. Der zweite Vergleich
 * wird per Preprocessor entfernt, damit strenge Builds ("-Wlogical-op")
 * keine Warnung melden. */
static int errno_would_block(int err)
{
#if EAGAIN != EWOULDBLOCK
    if (err == EWOULDBLOCK)
        return 1;
#endif
    return err == EAGAIN;
}

/* --- JSON --------------------------------------------------------------- */

static int json_append(char *dst, size_t cap, size_t *used, const char *fmt,
                       ...)
{
    if (*used >= cap)
        return -1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(dst + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used)
        return -1;
    *used += (size_t)n;
    return 0;
}

static int json_float(char *dst, size_t cap, size_t *used, float v)
{
    if (!isfinite(v))
        return json_append(dst, cap, used, "null");
    return json_append(dst, cap, used, "%.4f", v);
}

int bms_mqtt_build_cycle(const bms_mqtt_writer *w, uint32_t start,
                         uint32_t end, char *dst, size_t dst_size)
{
    if (!w || !dst || dst_size == 0 || start >= end || end > w->row_count)
        return -1;

    const bms_mqtt_row *first = &w->rows[start];
    size_t used = 0;
    if (json_append(dst, dst_size, &used,
                    "{\"ts\":%lld,\"cycle\":%u,\"bus\":",
                    (long long)first->ts_ms, first->cycle) < 0 ||
        json_float(dst, dst_size, &used, first->bus_voltage) < 0 ||
        json_append(dst, dst_size, &used, ",\"bus_valid\":%u,\"packs\":[",
                    first->bus_valid) < 0)
        return -1;

    for (uint32_t i = start; i < end; i++) {
        const bms_mqtt_row *r = &w->rows[i];
        if (i > start && json_append(dst, dst_size, &used, ",") < 0)
            return -1;
        if (json_append(dst, dst_size, &used,
                        "{\"id\":%u,\"voltage\":", r->pack_id) < 0 ||
            json_float(dst, dst_size, &used, r->voltage) < 0 ||
            json_append(dst, dst_size, &used, ",\"current\":") < 0 ||
            json_float(dst, dst_size, &used, r->current) < 0 ||
            json_append(dst, dst_size, &used, ",\"cell_sum\":") < 0 ||
            json_float(dst, dst_size, &used, r->cell_sum) < 0 ||
            json_append(dst, dst_size, &used, ",\"soc\":") < 0 ||
            json_float(dst, dst_size, &used, r->soc) < 0 ||
            json_append(dst, dst_size, &used, ",\"avail_charge\":") < 0 ||
            json_float(dst, dst_size, &used,
                       r->available_charge_current) < 0 ||
            json_append(dst, dst_size, &used, ",\"avail_discharge\":") < 0 ||
            json_float(dst, dst_size, &used,
                       r->available_discharge_current) < 0 ||
            json_append(dst, dst_size, &used,
                        ",\"power_state\":%u,\"afe_state\":%u,"
                        "\"faults\":%u,\"warnings\":%u,\"mos\":%u,"
                        "\"balancing\":%u,\"valid\":%u,\"cells\":[",
                        r->power_state, r->afe_state, r->faults, r->warnings,
                        r->mos_bits, r->balancing_mask, r->valid) < 0)
            return -1;

        for (unsigned c = 0; c < BMS_CELLS_PER_PACK; c++) {
            if (c > 0 && json_append(dst, dst_size, &used, ",") < 0)
                return -1;
            if (json_float(dst, dst_size, &used, r->cell_voltage[c]) < 0)
                return -1;
        }
        if (json_append(dst, dst_size, &used, "],\"temps\":[") < 0)
            return -1;
        for (unsigned t = 0; t < BMS_NTC_PER_PACK; t++) {
            if (t > 0 && json_append(dst, dst_size, &used, ",") < 0)
                return -1;
            if (json_float(dst, dst_size, &used, r->ntc_temperature[t]) < 0)
                return -1;
        }
        if (json_append(dst, dst_size, &used, "]}") < 0)
            return -1;
    }

    if (json_append(dst, dst_size, &used, "]}") < 0)
        return -1;
    return (int)used;
}

/* --- MQTT-Netzwerk ------------------------------------------------------- */

static int mqtt_wait(int fd, short events, uint32_t timeout_ms)
{
    struct pollfd p;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    int rc;
    do {
        rc = poll(&p, 1, (int)timeout_ms);
    } while (rc < 0 && errno == EINTR);
    return rc > 0 ? BMS_OK : BMS_ERR_TIMEOUT;
}

/* Restzeit bis zur absoluten Frist; 0 = abgelaufen. Ohne Frist wuerde der
 * Timeout bei jedem Tropfendaten-Paket neu beginnen. */
static uint32_t mqtt_remaining_ms(uint64_t deadline)
{
    uint64_t now = bms_now_ms();
    if (now >= deadline)
        return 0;
    uint64_t left = deadline - now;
    return left > UINT32_MAX ? UINT32_MAX : (uint32_t)left;
}

static int mqtt_send_all(int fd, const void *buf, size_t len,
                         uint32_t timeout_ms)
{
    const unsigned char *p = buf;
    size_t off = 0;
    uint64_t deadline = bms_now_ms() + timeout_ms;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno_would_block(errno)) {
            uint32_t left = mqtt_remaining_ms(deadline);
            if (left == 0)
                return BMS_ERR_TIMEOUT;
            int rc = mqtt_wait(fd, POLLOUT, left);
            if (rc != BMS_OK)
                return rc;
            continue;
        }
        return BMS_ERR_IO;
    }
    return BMS_OK;
}

static int mqtt_recv_exact(int fd, void *buf, size_t len, uint32_t timeout_ms)
{
    unsigned char *p = buf;
    size_t off = 0;
    uint64_t deadline = bms_now_ms() + timeout_ms;
    while (off < len) {
        ssize_t n = recv(fd, p + off, len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n == 0)
            return BMS_ERR_IO;
        if (errno_would_block(errno)) {
            uint32_t left = mqtt_remaining_ms(deadline);
            if (left == 0)
                return BMS_ERR_TIMEOUT;
            int rc = mqtt_wait(fd, POLLIN, left);
            if (rc != BMS_OK)
                return rc;
            continue;
        }
        return BMS_ERR_IO;
    }
    return BMS_OK;
}

static size_t mqtt_varint(unsigned char *out, size_t value)
{
    size_t n = 0;
    do {
        unsigned char b = (unsigned char)(value % 128);
        value /= 128;
        if (value)
            b |= 0x80;
        out[n++] = b;
    } while (value);
    return n;
}

static int mqtt_read_varint(int fd, size_t *out, uint32_t timeout_ms)
{
    size_t value = 0;
    size_t mult = 1;
    for (int i = 0; i < 4; i++) {
        unsigned char b;
        if (mqtt_recv_exact(fd, &b, 1, timeout_ms) != BMS_OK)
            return BMS_ERR;
        value += (size_t)(b & 0x7Fu) * mult;
        if (!(b & 0x80u)) {
            *out = value;
            return BMS_OK;
        }
        mult *= 128u;
    }
    return BMS_ERR;
}

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    unsigned refs;
    int done;
    int rc;
    struct addrinfo *res;
    char host[BMS_MQTT_HOST_MAX];
    char port[8];
} mqtt_resolve_job;

static void mqtt_resolve_job_release(mqtt_resolve_job *job)
{
    int last;

    if (!job)
        return;
    pthread_mutex_lock(&job->lock);
    last = (--job->refs == 0u);
    pthread_mutex_unlock(&job->lock);
    if (!last)
        return;
    if (job->res)
        freeaddrinfo(job->res);
    pthread_cond_destroy(&job->cond);
    pthread_mutex_destroy(&job->lock);
    free(job);
}

static void *mqtt_resolve_thread(void *arg)
{
    mqtt_resolve_job *job = arg;
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    int rc;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    rc = getaddrinfo(job->host, job->port, &hints, &res);

    pthread_mutex_lock(&job->lock);
    job->rc = rc;
    if (rc == 0) {
        job->res = res;
    } else if (res) {
        freeaddrinfo(res);
    }
    job->done = 1;
    pthread_cond_broadcast(&job->cond);
    pthread_mutex_unlock(&job->lock);

    mqtt_resolve_job_release(job);
    return NULL;
}

/* getaddrinfo() kennt keinen Timeout und kann den Aufrufer (hier die
 * Monitor-Hauptschleife) unbegrenzt blockieren. Die Aufloesung laeuft daher
 * in einem Hilfsthread; der Aufrufer wartet nur bis timeout_ms. Bei Ablauf
 * wird der Thread detached und gibt seine Referenz auf den Auftrag selbst
 * frei. */
static struct addrinfo *mqtt_resolve(const char *host, const char *port,
                                     uint32_t timeout_ms)
{
    mqtt_resolve_job *job;
    pthread_t tid;
    struct timespec deadline;
    struct addrinfo *res = NULL;
    int rc = 0;

    job = calloc(1, sizeof(*job));
    if (!job)
        return NULL;
    if (pthread_mutex_init(&job->lock, NULL) != 0) {
        free(job);
        return NULL;
    }
    if (pthread_cond_init(&job->cond, NULL) != 0) {
        pthread_mutex_destroy(&job->lock);
        free(job);
        return NULL;
    }
    job->refs = 2u; /* Aufrufer und Aufloesungs-Thread */
    bms_strlcpy(job->host, host, sizeof(job->host));
    bms_strlcpy(job->port, port, sizeof(job->port));

    if (pthread_create(&tid, NULL, mqtt_resolve_thread, job) != 0) {
        job->refs = 1u;
        mqtt_resolve_job_release(job);
        return NULL;
    }

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(timeout_ms / 1000u);
    deadline.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&job->lock);
    while (!job->done) {
        rc = pthread_cond_timedwait(&job->cond, &job->lock, &deadline);
        if (rc != 0)
            break;
    }
    if (!job->done) {
        pthread_mutex_unlock(&job->lock);
        pthread_detach(tid);
        mqtt_resolve_job_release(job);
        BMS_LOGW("MQTT: Namensaufloesung fuer %s nach %u ms abgebrochen",
                 host, timeout_ms);
        return NULL;
    }
    if (job->rc == 0) {
        res = job->res;
        job->res = NULL;
    }
    pthread_mutex_unlock(&job->lock);

    pthread_join(tid, NULL);
    mqtt_resolve_job_release(job);
    return res;
}

static int mqtt_open(const bms_mqtt_writer *w)
{
    char port[8];
    snprintf(port, sizeof(port), "%u", w->port);

    struct addrinfo *res = mqtt_resolve(w->host, port, w->timeout_ms);
    if (!res)
        return -1;

    int fd = -1;
    for (struct addrinfo *rp = res; rp; rp = rp->ai_next) {
        fd = socket(rp->ai_family,
                    rp->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK,
                    rp->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0)
            break;
        if (errno == EINPROGRESS) {
            if (mqtt_wait(fd, POLLOUT, w->timeout_ms) == BMS_OK) {
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 &&
                    soerr == 0)
                    break;
            }
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int mqtt_connect(const bms_mqtt_writer *w, int *out_fd)
{
    int fd = mqtt_open(w);
    if (fd < 0)
        return BMS_ERR_IO;

    unsigned char body[512];
    size_t b = 0;
    body[b++] = 0x00;
    body[b++] = 0x04;
    memcpy(body + b, "MQTT", 4);
    b += 4;
    body[b++] = 0x04; /* Protokoll-Level 3.1.1 */

    int have_user = w->user[0] != '\0' || w->password[0] != '\0';
    int have_pass = w->password[0] != '\0';
    unsigned char flags = 0x02; /* Clean Session */
    if (have_user)
        flags |= 0x80;
    if (have_pass)
        flags |= 0x40;
    body[b++] = flags;
    body[b++] = 0x00; /* Keepalive 60 s */
    body[b++] = 0x3C;

    size_t cid = strlen(w->client_id);
    body[b++] = (unsigned char)(cid >> 8);
    body[b++] = (unsigned char)(cid & 0xFFu);
    memcpy(body + b, w->client_id, cid);
    b += cid;

    if (have_user) {
        size_t ul = strlen(w->user);
        body[b++] = (unsigned char)(ul >> 8);
        body[b++] = (unsigned char)(ul & 0xFFu);
        memcpy(body + b, w->user, ul);
        b += ul;
    }
    if (have_pass) {
        size_t pl = strlen(w->password);
        body[b++] = (unsigned char)(pl >> 8);
        body[b++] = (unsigned char)(pl & 0xFFu);
        memcpy(body + b, w->password, pl);
        b += pl;
    }

    unsigned char hdr[8];
    size_t h = 0;
    hdr[h++] = 0x10;
    h += mqtt_varint(hdr + h, b);
    int rc = mqtt_send_all(fd, hdr, h, w->timeout_ms);
    if (rc == BMS_OK)
        rc = mqtt_send_all(fd, body, b, w->timeout_ms);

    unsigned char ack[4];
    if (rc == BMS_OK)
        rc = mqtt_recv_exact(fd, ack, sizeof(ack), w->timeout_ms);
    if (rc == BMS_OK &&
        !(ack[0] == 0x20 && ack[1] == 0x02 && ack[2] == 0x00 &&
          ack[3] == 0x00))
        rc = BMS_ERR;

    if (rc != BMS_OK) {
        close(fd);
        return rc;
    }
    *out_fd = fd;
    return BMS_OK;
}

static int mqtt_publish(const bms_mqtt_writer *w, int fd, const char *payload,
                        size_t len)
{
    size_t topic_len = strlen(w->topic);
    size_t remaining = 2 + topic_len + len;

    unsigned char hdr[8];
    size_t h = 0;
    hdr[h++] = 0x30; /* PUBLISH, QoS 0, kein Retain */
    h += mqtt_varint(hdr + h, remaining);

    int rc = mqtt_send_all(fd, hdr, h, w->timeout_ms);
    if (rc == BMS_OK) {
        unsigned char tl[2];
        tl[0] = (unsigned char)(topic_len >> 8);
        tl[1] = (unsigned char)(topic_len & 0xFFu);
        rc = mqtt_send_all(fd, tl, sizeof(tl), w->timeout_ms);
    }
    if (rc == BMS_OK)
        rc = mqtt_send_all(fd, w->topic, topic_len, w->timeout_ms);
    if (rc == BMS_OK)
        rc = mqtt_send_all(fd, payload, len, w->timeout_ms);
    return rc;
}

static void mqtt_warn(bms_mqtt_writer *w, uint64_t now_ms, const char *msg);

static void mqtt_close_connection(bms_mqtt_writer *w)
{
    if (w->fd >= 0) {
        if (w->connected) {
            static const unsigned char disc[2] = {0xE0, 0x00};
            (void)mqtt_send_all(w->fd, disc, sizeof(disc), w->timeout_ms);
        }
        close(w->fd);
    }
    w->fd = -1;
    w->connected = 0;
}

static int mqtt_ping(bms_mqtt_writer *w)
{
    static const unsigned char req[2] = {0xC0, 0x00};
    if (mqtt_send_all(w->fd, req, sizeof(req), w->timeout_ms) != BMS_OK)
        return BMS_ERR;

    unsigned char first;
    size_t remaining = 0;
    if (mqtt_recv_exact(w->fd, &first, 1, w->timeout_ms) != BMS_OK ||
        mqtt_read_varint(w->fd, &remaining, w->timeout_ms) != BMS_OK)
        return BMS_ERR;

    unsigned char tmp[32];
    while (remaining > 0) {
        size_t n = remaining < sizeof(tmp) ? remaining : sizeof(tmp);
        if (mqtt_recv_exact(w->fd, tmp, n, w->timeout_ms) != BMS_OK)
            return BMS_ERR;
        remaining -= n;
    }
    return first == 0xD0 ? BMS_OK : BMS_ERR;
}

static int mqtt_peer_closed(bms_mqtt_writer *w)
{
    unsigned char b;
    ssize_t n = recv(w->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 0)
        return 1; /* FIN vom Broker */
    if (n > 0)
        return b != 0xD0; /* PINGRESP ist harmlos, alles andere nicht */
    return !errno_would_block(errno);
}

static int mqtt_ensure_connected(bms_mqtt_writer *w, uint64_t now_ms,
                                 int force)
{
    if (w->connected)
        return BMS_OK;
    if (!force && w->next_reconnect_ms && now_ms < w->next_reconnect_ms)
        return BMS_ERR;

    int fd = -1;
    int rc = mqtt_connect(w, &fd);
    if (rc != BMS_OK) {
        w->next_reconnect_ms = now_ms + (uint64_t)w->reconnect_s * 1000u;
        mqtt_warn(w, now_ms, "Verbindung zum Broker fehlgeschlagen");
        return rc;
    }

    w->fd = fd;
    w->connected = 1;
    w->last_tx_ms = now_ms;
    w->next_reconnect_ms = 0;
    w->last_error_ms = 0;
    BMS_LOGI("MQTT: verbunden mit %s:%u", w->host, w->port);
    return BMS_OK;
}

static void mqtt_warn(bms_mqtt_writer *w, uint64_t now_ms, const char *msg)
{
    if (w->last_error_ms && now_ms - w->last_error_ms < 60000u)
        return;
    BMS_LOGW("MQTT: %s", msg);
    w->last_error_ms = now_ms ? now_ms : 1u;
}

/* --- oeffentliche API ---------------------------------------------------- */

int bms_mqtt_init(bms_mqtt_writer *w, const bms_global_config *cfg, char *err,
                  size_t err_len)
{
    if (!w || !cfg)
        return BMS_ERR_ARG;
    memset(w, 0, sizeof(*w));
    w->enabled = cfg->mqtt_enabled != 0;
    if (!w->enabled)
        return BMS_OK;

    if (!cfg->mqtt_host[0] || !cfg->mqtt_client_id[0] ||
        !cfg->mqtt_topic[0]) {
        if (err && err_len)
            snprintf(err, err_len, "MQTT-Konfiguration unvollstaendig");
        return BMS_ERR_ARG;
    }

    bms_strlcpy(w->host, cfg->mqtt_host, sizeof(w->host));
    bms_strlcpy(w->client_id, cfg->mqtt_client_id, sizeof(w->client_id));
    bms_strlcpy(w->topic, cfg->mqtt_topic, sizeof(w->topic));
    bms_strlcpy(w->user, cfg->mqtt_user, sizeof(w->user));
    bms_strlcpy(w->password, cfg->mqtt_password, sizeof(w->password));
    w->port = cfg->mqtt_port;
    w->interval_s = cfg->mqtt_interval_s;
    w->timeout_ms = cfg->mqtt_timeout_ms;
    w->reconnect_s = cfg->mqtt_reconnect_s;
    w->batch_rows = cfg->mqtt_batch_rows;
    if (w->batch_rows < 16 || w->batch_rows > BMS_MQTT_MAX_ROWS)
        w->batch_rows = BMS_MQTT_MAX_ROWS;

    w->rows = calloc(w->batch_rows, sizeof(*w->rows));
    w->payload = malloc(BMS_MQTT_PAYLOAD_CAPACITY);
    if (!w->rows || !w->payload) {
        bms_mqtt_free(w);
        if (err && err_len)
            snprintf(err, err_len, "MQTT-Speicher fehlt");
        return BMS_ERR_NOMEM;
    }
    w->payload_capacity = BMS_MQTT_PAYLOAD_CAPACITY;
    w->fd = -1;
    w->connected = 0;
    w->next_reconnect_ms = 0;
    w->next_flush_ms = bms_now_ms() + (uint64_t)w->interval_s * 1000u;
    return BMS_OK;
}

void bms_mqtt_free(bms_mqtt_writer *w)
{
    if (!w)
        return;
    mqtt_close_connection(w);
    free(w->rows);
    free(w->payload);
    memset(w, 0, sizeof(*w));
}

void bms_mqtt_add(bms_mqtt_writer *w, const bms_snapshot *snapshot)
{
    if (!w || !w->enabled || !snapshot)
        return;
    uint32_t packs = snapshot->hdr.pack_count;
    if (packs > BMS_MAX_PACKS)
        packs = BMS_MAX_PACKS;
    if (w->row_count + packs > w->batch_rows)
        return; /* Der Aufrufer muss vorher flushen. */

    int64_t ts_ms = (int64_t)snapshot->hdr.timestamp_s * 1000 +
                    (int64_t)(snapshot->hdr.timestamp_ns / 1000000u);

    for (uint32_t i = 0; i < packs; i++) {
        const bms_pack_pdo *p = &snapshot->packs[i];
        bms_mqtt_row *r = &w->rows[w->row_count++];

        r->ts_ms = ts_ms;
        r->cycle = snapshot->hdr.cycle;
        r->pack_id = p->id ? p->id : i + 1;
        r->bus_voltage = snapshot->hdr.bus_voltage;
        r->bus_valid = snapshot->hdr.bus_voltage_valid;
        r->voltage = p->pack_voltage;
        r->current = p->current;
        r->cell_sum = p->cell_sum_voltage;
        r->soc = p->soc;
        r->available_charge_current = p->available_charge_current;
        r->available_discharge_current = p->available_discharge_current;
        r->power_state = p->power_state;
        r->afe_state = p->afe_state;
        r->faults = p->faults;
        r->warnings = p->warnings;
        r->mos_bits = p->mosfet_status;
        r->balancing_mask = p->balancing_mask;
        r->valid = p->valid;
        memcpy(r->cell_voltage, p->cell_voltage, sizeof(r->cell_voltage));
        memcpy(r->ntc_temperature, p->ntc_temperature,
               sizeof(r->ntc_temperature));
    }
}

int bms_mqtt_due(const bms_mqtt_writer *w, uint64_t now_ms)
{
    return w && w->enabled && w->row_count > 0 && now_ms >= w->next_flush_ms;
}

int bms_mqtt_flush(bms_mqtt_writer *w, uint64_t now_ms)
{
    if (!w || !w->enabled)
        return BMS_OK;

    w->next_flush_ms = now_ms + (uint64_t)w->interval_s * 1000u;
    if (w->row_count == 0)
        return BMS_OK;

    /* Eine vom Broker geschlossene Verbindung vor dem Senden erkennen. */
    if (w->connected && mqtt_peer_closed(w)) {
        mqtt_warn(w, now_ms, "Verbindung verloren");
        mqtt_close_connection(w);
        w->next_reconnect_ms = now_ms + (uint64_t)w->reconnect_s * 1000u;
    }

    /* Beim Senden sofort verbinden, auch wenn das Reconnect-Intervall noch
     * nicht abgelaufen ist. */
    if (!w->connected && mqtt_ensure_connected(w, now_ms, 1) != BMS_OK) {
        mqtt_discard(w);
        return BMS_ERR;
    }

    uint32_t i = 0;
    while (i < w->row_count) {
        uint32_t j = i + 1;
        while (j < w->row_count &&
               w->rows[j].ts_ms == w->rows[i].ts_ms &&
               w->rows[j].cycle == w->rows[i].cycle)
            j++;

        int len = bms_mqtt_build_cycle(w, i, j, w->payload,
                                       w->payload_capacity);
        if (len < 0) {
            mqtt_warn(w, now_ms, "JSON-Puffer zu klein");
            mqtt_close_connection(w);
            mqtt_discard(w);
            return BMS_ERR_RANGE;
        }
        if (mqtt_publish(w, w->fd, w->payload, (size_t)len) != BMS_OK) {
            mqtt_warn(w, now_ms, "Publish fehlgeschlagen");
            mqtt_close_connection(w);
            w->next_reconnect_ms =
                now_ms + (uint64_t)w->reconnect_s * 1000u;
            mqtt_discard(w);
            return BMS_ERR;
        }
        i = j;
    }

    BMS_LOGD("MQTT: %u Zeilen gesendet", w->row_count);
    w->row_count = 0;
    w->last_tx_ms = now_ms;
    w->last_error_ms = 0;
    return BMS_OK;
}

void bms_mqtt_service(bms_mqtt_writer *w, uint64_t now_ms)
{
    if (!w || !w->enabled)
        return;

    if (!w->connected) {
        (void)mqtt_ensure_connected(w, now_ms, 0);
        return;
    }

    /* Ohne Datenverkehr den Broker mit PINGREQ wachhalten und die
     * Verbindung pruefen (Keepalive ist 60 s). */
    if (now_ms - w->last_tx_ms >= 30000u) {
        if (mqtt_ping(w) != BMS_OK) {
            mqtt_close_connection(w);
            w->next_reconnect_ms =
                now_ms + (uint64_t)w->reconnect_s * 1000u;
            mqtt_warn(w, now_ms, "Verbindung verloren");
        } else {
            w->last_tx_ms = now_ms;
        }
    }
}

static void mqtt_discard(bms_mqtt_writer *w)
{
    if (w)
        w->row_count = 0;
}
