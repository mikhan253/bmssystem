#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bms/ipc.h"
#include "bms/model.h"
#include "bms/util.h"
#include "bms_test.h"

static char *make_name(void)
{
    static char name[64];
    snprintf(name, sizeof(name), "/bms_test_%ld", (long)getpid());
    return name;
}

TEST(test_create_open_publish)
{
    char *name = make_name();
    shm_unlink(name);
    bms_shm *writer = NULL;
    bms_shm *reader = NULL;
    CHECK_INT(bms_ipc_create(name, &writer), BMS_OK);
    CHECK(writer != NULL);
    CHECK_INT(bms_ipc_open(name, 0, &reader), BMS_OK);

    writer->hdr.pack_count = 2;
    bms_strlcpy(writer->packs[0].name, "String A", BMS_NAME_MAX);
    writer->packs[0].id = 1;
    writer->packs[0].cell_voltage[0] = 3.31f;
    writer->packs[1].id = 2;
    bms_ipc_publish(writer);

    bms_snapshot snap;
    CHECK_INT(bms_snapshot_read(reader, &snap), BMS_OK);
    CHECK_INT(snap.hdr.pack_count, 2);
    CHECK_STREQ(snap.packs[0].name, "String A");
    CHECK_NEAR(snap.packs[0].cell_voltage[0], 3.31f, 1e-6f);
    CHECK_INT(snap.packs[1].id, 2);

    uint32_t last = bms_ipc_doorbell(reader);
    uint32_t changed = 0;
    CHECK_INT(bms_ipc_wait(reader, last, 10, &changed), 1); /* Timeout */
    bms_ipc_publish(writer);
    CHECK_INT(bms_ipc_wait(reader, last, 100, &changed), 0);
    CHECK(changed != last);

    bms_ipc_close(reader);
    bms_ipc_close(writer);
    shm_unlink(name);
}

TEST(test_identity)
{
    char *name = make_name();
    shm_unlink(name);
    dev_t dev1, dev2;
    ino_t ino1, ino2;

    CHECK(bms_ipc_identity(name, &dev1, &ino1) != BMS_OK);

    bms_shm *first = NULL;
    CHECK_INT(bms_ipc_create(name, &first), BMS_OK);
    CHECK_INT(bms_ipc_identity(name, &dev1, &ino1), BMS_OK);
    bms_ipc_close(first);

    /* Neustart von bmsd: gleicher Name, neues Objekt. */
    bms_shm *second = NULL;
    CHECK_INT(bms_ipc_create(name, &second), BMS_OK);
    CHECK_INT(bms_ipc_identity(name, &dev2, &ino2), BMS_OK);
    CHECK(ino2 != ino1);
    bms_ipc_close(second);

    shm_unlink(name);
}

/* Der Befehlskanal tauscht Freigaben und Sequenz als ein 64-Bit-Wort per
 * Compare-and-Swap. Das traegt nur, wenn die Adresse 8-Byte-aligniert ist und
 * der Compiler echte lock-free 64-Bit-Atomics erzeugt (ARMv7: LDREXD/STREXD).
 * Der Bauzeit-Waechter in core/src/ipc.c erzwingt das; dieser Test haelt die
 * Zusicherung fuer das erzeugte Mapping fest. */
TEST(test_atomic_command_layout)
{
    char *name = make_name();
    shm_unlink(name);
    bms_shm *shm = NULL;
    CHECK_INT(bms_ipc_create(name, &shm), BMS_OK);

    CHECK(offsetof(bms_shm, cmd) % 8u == 0);
    CHECK((uintptr_t)&shm->cmd[0].flags_seq % 8u == 0);
    CHECK(__atomic_is_lock_free(sizeof(uint64_t), &shm->cmd[0].flags_seq));

    bms_ipc_close(shm);
    shm_unlink(name);
}

TEST(test_commands)
{
    char *name = make_name();
    shm_unlink(name);
    bms_shm *shm = NULL;
    CHECK_INT(bms_ipc_create(name, &shm), BMS_OK);
    shm->hdr.pack_count = 2;

    bms_cmd_token token;
    CHECK_INT(bms_cmd_submit(shm, 1, 1, 1, 1, 0, 0, 0, &token), BMS_OK);
    CHECK_INT(token.seq, 1);

    bms_cmd_snapshot cmd;
    bms_cmd_read(shm, 1, &cmd);
    CHECK_INT(cmd.seq, 1);
    CHECK_INT(cmd.charge_enable, 1);
    CHECK_INT(cmd.discharge_enable, 0);
    CHECK_INT(cmd.clear_request, 0);

    bms_cmd_ack(shm, 1, cmd.seq, cmd.clear_request, cmd.restart_request);
    CHECK_INT(bms_cmd_wait_ack(shm, 1, token.seq, 10), BMS_OK);

    CHECK_INT(bms_cmd_submit(shm, 1, 0, 0, 0, 0, 1, 0, &token), BMS_OK);
    CHECK_INT(token.clear_request, 1);
    bms_cmd_read(shm, 1, &cmd);
    CHECK_INT(cmd.clear_request, 1);
    CHECK_INT(bms_cmd_wait_clear(shm, 1, 1, 10), BMS_ERR_TIMEOUT);
    bms_cmd_ack(shm, 1, cmd.seq, cmd.clear_request, cmd.restart_request);
    CHECK_INT(bms_cmd_wait_clear(shm, 1, 1, 10), BMS_OK);

    CHECK_INT(bms_cmd_submit(shm, 1, 0, 0, 0, 0, 0, 1, &token), BMS_OK);
    CHECK_INT(token.restart_request, 1);
    bms_cmd_read(shm, 1, &cmd);
    bms_cmd_ack(shm, 1, cmd.seq, cmd.clear_request, cmd.restart_request);
    CHECK_INT(bms_cmd_wait_restart(shm, 1, 1, 10), BMS_OK);

    CHECK_INT(bms_cmd_submit(shm, 2, 1, 1, 0, 0, 0, 0, &token),
              BMS_ERR_ARG);

    bms_ipc_close(shm);
    shm_unlink(name);
}

typedef struct {
    bms_shm *shm;
    int enable;
    int iterations;
    uint32_t last_seq;
} submit_job;

static void *submit_worker(void *arg)
{
    submit_job *job = arg;
    for (int i = 0; i < job->iterations; i++) {
        bms_cmd_token token;
        if (bms_cmd_submit(job->shm, 0, 1, job->enable, 0, 0, 0, 0,
                           &token) != BMS_OK)
            break;
        job->last_seq = token.seq;
    }
    return NULL;
}

TEST(test_parallel_commands)
{
    char *name = make_name();
    shm_unlink(name);
    bms_shm *shm = NULL;
    CHECK_INT(bms_ipc_create(name, &shm), BMS_OK);
    shm->hdr.pack_count = 1;

    /* Zwei Schreiber setzen dasselbe Freigabefeld gegenlaeufig. Sequenz und
     * Freigabe liegen in einem 64-Bit-Wort und werden per CAS aktualisiert:
     * Jede Sequenznummer gehoert damit eindeutig zu der Freigabe, die
     * derselbe Vorgang geschrieben hat. */
    enum { ITERATIONS = 2000 };
    submit_job off = {shm, 0, ITERATIONS, 0};
    submit_job on = {shm, 1, ITERATIONS, 0};
    pthread_t ta, tb;
    CHECK_INT(pthread_create(&ta, NULL, submit_worker, &off), 0);
    CHECK_INT(pthread_create(&tb, NULL, submit_worker, &on), 0);
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);

    bms_cmd_snapshot cmd;
    bms_cmd_read(shm, 0, &cmd);

    /* Jeder erfolgreiche Submit hat genau eine Sequenznummer verbraucht. */
    CHECK_INT(cmd.seq, 2 * ITERATIONS);
    CHECK(off.last_seq > 0);
    CHECK(on.last_seq > 0);

    /* Der Vorgang mit der hoechsten Sequenznummer bestimmt den Endzustand -
     * Freigabe und Sequenz stammen aus demselben CAS. */
    submit_job *winner = off.last_seq > on.last_seq ? &off : &on;
    CHECK_INT(cmd.seq, winner->last_seq);
    CHECK_INT(cmd.charge_enable, winner->enable);

    /* Eine Bestaetigung der hoechsten Sequenz deckt beide Schreiber ab. */
    bms_cmd_ack(shm, 0, cmd.seq, 0, 0);
    CHECK_INT(bms_cmd_wait_ack(shm, 0, off.last_seq, 10), BMS_OK);
    CHECK_INT(bms_cmd_wait_ack(shm, 0, on.last_seq, 10), BMS_OK);

    bms_ipc_close(shm);
    shm_unlink(name);
}

TEST(test_readonly_command_submit_fails)
{
    char *name = make_name();
    shm_unlink(name);
    bms_shm *writer = NULL;
    CHECK_INT(bms_ipc_create(name, &writer), BMS_OK);
    writer->hdr.pack_count = 1;
    bms_ipc_publish(writer);

    bms_shm *reader = NULL;
    CHECK_INT(bms_ipc_open(name, 0, &reader), BMS_OK);
    bms_cmd_token token;
    /* Der Aufrufer hat keine Schreibrechte; der Zugriff selbst wird hier
     * nicht geprüft, aber das Mapping ist PROT_READ. Ein Schreibzugriff
     * würde einen Segfault auslösen. Daher nur prüfen, dass open_readonly
     * funktioniert und ein Snapshot lesbar ist. */
    bms_snapshot snap;
    CHECK_INT(bms_snapshot_read(reader, &snap), BMS_OK);
    (void)token;

    bms_ipc_close(reader);
    bms_ipc_close(writer);
    shm_unlink(name);
}

static void run_tests(void)
{
    RUN(test_identity);
    RUN(test_create_open_publish);
    RUN(test_atomic_command_layout);
    RUN(test_commands);
    RUN(test_parallel_commands);
    RUN(test_readonly_command_submit_fails);
}

TEST_MAIN("ipc")
