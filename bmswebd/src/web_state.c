#include "web_state.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bms/command.h"
#include "bms/ipc.h"
#include "bms/log.h"
#include "bms/protocol.h"
#include "bms/util.h"

struct web_state {
    char shm_name[BMS_SHM_NAME_MAX];
    bms_shm *shm;
    pthread_rwlock_t shm_lock;
    pthread_mutex_t data_lock;

    /* Zwei feste Puffer: der Publisher kodiert in den inaktiven und tauscht
     * anschließend nur die Indizes. Kein malloc im laufenden Betrieb. */
    unsigned char *frame[2];
    size_t frame_cap[2];
    size_t frame_len;
    uint32_t active;
    uint32_t cycle;
    uint64_t updated_ms;
    int valid;

    pthread_t thread;
    volatile int stop;
    int thread_started;
    uint64_t started_ms;
    uint32_t pack_count;
};

#define WEB_CBOR_INITIAL 8192u

static void reset_data(web_state *state)
{
    pthread_mutex_lock(&state->data_lock);
    state->frame_len = 0;
    state->valid = 0;
    pthread_mutex_unlock(&state->data_lock);
}

static int open_shm(web_state *state)
{
    bms_shm *shm = NULL;
    int rc = bms_ipc_open(state->shm_name, 1, &shm);
    if (rc != BMS_OK)
        return rc;
    pthread_rwlock_wrlock(&state->shm_lock);
    if (state->shm)
        bms_ipc_close(state->shm);
    state->shm = shm;
    pthread_rwlock_unlock(&state->shm_lock);
    return BMS_OK;
}

static void *publisher_main(void *arg)
{
    web_state *state = arg;
    uint32_t last_doorbell = 0;
    uint64_t last_ident = 0;
    uint64_t last_open_warn = 0;
    dev_t dev = 0;
    ino_t ino = 0;

    while (!state->stop) {
        pthread_rwlock_rdlock(&state->shm_lock);
        bms_shm *shm = state->shm;
        if (!shm) {
            pthread_rwlock_unlock(&state->shm_lock);
            int rc = open_shm(state);
            if (rc != BMS_OK) {
                uint64_t now = bms_now_ms();
                if (now - last_open_warn > 5000u) {
                    BMS_LOGW("ShMem '%s' nicht offenbar (%d) - warte auf bmsd",
                             state->shm_name, rc);
                    last_open_warn = now;
                }
                bms_sleep_ms(500);
                continue;
            }
            last_doorbell = 0;
            bms_ipc_identity(state->shm_name, &dev, &ino);
            last_ident = bms_now_ms();
            continue;
        }

        uint64_t now = bms_now_ms();
        if (now - last_ident > 2000u) {
            dev_t d;
            ino_t i;
            last_ident = now;
            if (bms_ipc_identity(state->shm_name, &d, &i) == 0 &&
                (d != dev || i != ino)) {
                pthread_rwlock_unlock(&state->shm_lock);
                reset_data(state);
                pthread_rwlock_wrlock(&state->shm_lock);
                if (state->shm) {
                    bms_ipc_close(state->shm);
                    state->shm = NULL;
                }
                pthread_rwlock_unlock(&state->shm_lock);
                dev = d;
                ino = i;
                continue;
            }
        }

        uint32_t new_value = last_doorbell;
        int wait_rc = bms_ipc_wait(shm, last_doorbell, 500, &new_value);
        if (wait_rc < 0) {
            pthread_rwlock_unlock(&state->shm_lock);
            bms_sleep_ms(200);
            continue;
        }
        if (wait_rc == 1) {
            pthread_rwlock_unlock(&state->shm_lock);
            continue;
        }
        last_doorbell = new_value;

        bms_snapshot snapshot;
        int read_rc = bms_snapshot_read(shm, &snapshot);
        pthread_rwlock_unlock(&state->shm_lock);
        if (read_rc != BMS_OK)
            continue;

        uint32_t slot = state->active ^ 1u;
        size_t length = 0;
        int enc = bms_cbor_encode_snapshot_into(&snapshot, state->frame[slot],
                                                state->frame_cap[slot],
                                                &length);
        if (enc == BMS_ERR_NOMEM) {
            /* Wächst nur, wenn das Protokoll mehr Platz braucht. */
            unsigned char *grown = realloc(state->frame[slot], length);
            if (!grown) {
                BMS_LOGW("CBOR-Puffer konnte nicht vergrößert werden");
                continue;
            }
            state->frame[slot] = grown;
            state->frame_cap[slot] = length;
            enc = bms_cbor_encode_snapshot_into(
                &snapshot, state->frame[slot], state->frame_cap[slot], &length);
        }
        if (enc != BMS_OK) {
            BMS_LOGW("CBOR-Kodierung fehlgeschlagen (%d)", enc);
            continue;
        }

        pthread_mutex_lock(&state->data_lock);
        state->active = slot;
        state->frame_len = length;
        state->cycle = snapshot.hdr.cycle;
        state->updated_ms = bms_now_ms();
        state->valid = 1;
        state->pack_count = snapshot.hdr.pack_count;
        pthread_mutex_unlock(&state->data_lock);

        BMS_LOGD("CBOR-Snapshot Zyklus %u (%zu Bytes)", snapshot.hdr.cycle,
                 length);
    }
    return NULL;
}

web_state *web_state_create(const char *shm_name)
{
    if (!shm_name || shm_name[0] != '/')
        return NULL;
    web_state *state = calloc(1, sizeof(*state));
    if (!state)
        return NULL;
    bms_strlcpy(state->shm_name, shm_name, sizeof(state->shm_name));
    pthread_rwlock_init(&state->shm_lock, NULL);
    pthread_mutex_init(&state->data_lock, NULL);
    for (unsigned i = 0; i < 2; i++) {
        state->frame[i] = malloc(WEB_CBOR_INITIAL);
        if (!state->frame[i]) {
            for (unsigned j = 0; j < i; j++)
                free(state->frame[j]);
            pthread_mutex_destroy(&state->data_lock);
            pthread_rwlock_destroy(&state->shm_lock);
            free(state);
            return NULL;
        }
        state->frame_cap[i] = WEB_CBOR_INITIAL;
    }
    state->started_ms = bms_now_ms();
    return state;
}

void web_state_destroy(web_state *state)
{
    if (!state)
        return;
    web_state_stop(state);
    pthread_rwlock_wrlock(&state->shm_lock);
    if (state->shm) {
        bms_ipc_close(state->shm);
        state->shm = NULL;
    }
    pthread_rwlock_unlock(&state->shm_lock);
    for (unsigned i = 0; i < 2; i++)
        free(state->frame[i]);
    pthread_mutex_destroy(&state->data_lock);
    pthread_rwlock_destroy(&state->shm_lock);
    free(state);
}

int web_state_start(web_state *state)
{
    if (!state)
        return BMS_ERR_ARG;
    state->stop = 0;
    if (pthread_create(&state->thread, NULL, publisher_main, state) != 0)
        return BMS_ERR_IO;
    state->thread_started = 1;
    return BMS_OK;
}

void web_state_stop(web_state *state)
{
    if (!state || !state->thread_started)
        return;
    state->stop = 1;
    pthread_join(state->thread, NULL);
    state->thread_started = 0;
}

int web_state_read(web_state *state, web_state_data_fn fn, void *ctx)
{
    if (!state || !fn)
        return BMS_ERR_ARG;

    pthread_mutex_lock(&state->data_lock);
    if (!state->valid || state->frame_len == 0) {
        pthread_mutex_unlock(&state->data_lock);
        return BMS_ERR_UNAVAILABLE;
    }
    fn(ctx, state->frame[state->active], state->frame_len, state->cycle,
       state->updated_ms);
    pthread_mutex_unlock(&state->data_lock);
    return BMS_OK;
}

uint32_t web_state_pack_count(web_state *state)
{
    uint32_t packs;
    if (!state)
        return 0;
    pthread_mutex_lock(&state->data_lock);
    packs = state->pack_count;
    pthread_mutex_unlock(&state->data_lock);
    return packs;
}

uint64_t web_state_started_ms(web_state *state)
{
    return state ? state->started_ms : 0;
}

const char *web_state_shm_name(web_state *state)
{
    return state ? state->shm_name : "";
}

int web_state_status(web_state *state, uint32_t *cycle, uint64_t *age_ms,
                     int *valid)
{
    if (!state)
        return BMS_ERR_ARG;
    pthread_mutex_lock(&state->data_lock);
    int is_valid = state->valid;
    uint32_t c = state->cycle;
    uint64_t updated = state->updated_ms;
    pthread_mutex_unlock(&state->data_lock);

    if (cycle)
        *cycle = c;
    if (valid)
        *valid = is_valid;
    if (age_ms)
        *age_ms = is_valid ? bms_now_ms() - updated : UINT64_MAX;
    return BMS_OK;
}

int web_state_command(web_state *state, const char *action, int enable,
                      const char *pack, int timeout_ms, int *affected)
{
    if (!state || !action)
        return BMS_ERR_ARG;

    pthread_rwlock_rdlock(&state->shm_lock);
    if (!state->shm) {
        pthread_rwlock_unlock(&state->shm_lock);
        return BMS_ERR_UNAVAILABLE;
    }

    uint32_t count = bms_ipc_pack_count(state->shm);
    bms_command cmd;
    int rc = bms_command_parse(action, enable, pack, count, &cmd);
    if (rc == BMS_OK)
        rc = bms_command_execute(state->shm, &cmd, timeout_ms);
    pthread_rwlock_unlock(&state->shm_lock);

    if (rc >= 0 && affected)
        *affected = rc;
    return rc >= 0 ? BMS_OK : rc;
}
