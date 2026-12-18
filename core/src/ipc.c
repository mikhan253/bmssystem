#include "bms/ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/futex.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "bms/util.h"

_Static_assert(sizeof(uint32_t) == 4, "uint32_t muss 4 Byte haben");
_Static_assert(sizeof(float) == 4, "float muss 4 Byte haben");
/* ABI-Wächter: Änderungen an den Shm-Strukturen fallen so sofort beim Bauen
 * auf und nicht erst als Formatfehler auf dem Zielsystem. */
_Static_assert(sizeof(bms_shm_header) == 88u, "bms_shm_header: ABI geaendert");
_Static_assert(sizeof(bms_pack_pdo) == 256u, "bms_pack_pdo: ABI geaendert");
_Static_assert(sizeof(bms_pack_cmd) == 32u, "bms_pack_cmd: ABI geaendert");
_Static_assert(offsetof(bms_shm, packs) == sizeof(bms_shm_header),
               "bms_shm: Layout geaendert");
_Static_assert(offsetof(bms_shm, cmd) ==
                   sizeof(bms_shm_header) + BMS_MAX_PACKS * sizeof(bms_pack_pdo),
               "bms_shm: Layout geaendert");
_Static_assert(sizeof(bms_shm) ==
                   sizeof(bms_shm_header) +
                       BMS_MAX_PACKS *
                           (sizeof(bms_pack_pdo) + sizeof(bms_pack_cmd)),
               "bms_shm: Groesse geaendert");
_Static_assert(offsetof(bms_shm, hdr.doorbell) % 4u == 0,
               "doorbell muss 4-Byte-aligned sein");
_Static_assert(offsetof(bms_shm, hdr.sync) % 4u == 0,
               "sync muss 4-Byte-aligned sein");

/* Der Befehlskanal legt Freigaben und Sequenznummer in EIN 64-Bit-Wort und
 * tauscht es per Compare-and-Swap. Damit das zwischen bmsd und den Clients
 * atomar bleibt, muss der Compiler echte 64-Bit-Exklusivzugriffe erzeugen.
 * Auf 32-Bit-ARM (RV1103, Cortex-A7) sind das LDREXD/STREXD; zieht GCC
 * stattdessen libatomic heran, sperrt das eine prozesslokale Mutex und das
 * Shared Memory waere nicht mehr sicher. Darum ein Bauzeit-Waechter: der
 * Fehler soll beim Kreuzen auffallen und nicht als stiller Datenverlust im
 * Betrieb. */
_Static_assert(__atomic_always_lock_free(sizeof(uint64_t), 0),
               "64-Bit-Atomics sind auf diesem Ziel nicht lock-free; der "
               "Shared-Memory-Befehlskanal braucht LDREXD/STREXD (ARMv7, "
               "z. B. -mcpu=cortex-a7). Sonst libatomic/libgcc pruefen.");
_Static_assert(offsetof(bms_shm, cmd) % 8u == 0,
               "bms_pack_cmd.flags_seq muss 8-Byte-aligned sein (LDREXD)");

static uint32_t load_acq(const uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static void store_rel(uint32_t *p, uint32_t value)
{
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
}

static uint32_t fetch_add_acqrel(uint32_t *p, uint32_t value)
{
    return __atomic_fetch_add(p, value, __ATOMIC_ACQ_REL);
}

static uint64_t load_acq64(const uint64_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static int cas64(uint64_t *p, uint64_t old_value, uint64_t new_value)
{
    return __atomic_compare_exchange_n(p, &old_value, new_value, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* Laufzeit-Gegenprobe zum Bauzeit-Waechter oben: Sie prueft die tatsaechliche
 * Adresse im Mapping (Ausrichtung) und ist auf dem Zielsystem der Nachweis,
 * dass der Befehlskanal ohne prozesslokale Sperre arbeitet. */
static int cmd_atomics_lock_free(bms_shm *shm)
{
    return __atomic_is_lock_free(sizeof(uint64_t), &shm->cmd[0].flags_seq);
}

int bms_ipc_identity(const char *name, dev_t *dev, ino_t *ino)
{
    char path[BMS_SHM_NAME_MAX + 16];
    struct stat st;
    int n;

    if (!name || !dev || !ino || name[0] != '/')
        return BMS_ERR_ARG;
    n = snprintf(path, sizeof(path), "/dev/shm%s", name);
    if (n < 0 || (size_t)n >= sizeof(path))
        return BMS_ERR_ARG;
    if (stat(path, &st) != 0)
        return BMS_ERR_IO;
    *dev = st.st_dev;
    *ino = st.st_ino;
    return BMS_OK;
}

int bms_ipc_create(const char *name, bms_shm **out)
{
    int fd;
    void *map;
    bms_shm *shm;

    if (!name || !out || name[0] != '/')
        return BMS_ERR_ARG;
    *out = NULL;

    (void)shm_unlink(name);
    fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0660);
    if (fd < 0)
        return BMS_ERR_IO;
    /* shm_open() underliegt der umask; fchmod macht die Rechte explizit. */
    if (fchmod(fd, 0660) != 0) {
        close(fd);
        shm_unlink(name);
        return BMS_ERR_IO;
    }
    if (ftruncate(fd, (off_t)sizeof(bms_shm)) != 0) {
        close(fd);
        shm_unlink(name);
        return BMS_ERR_IO;
    }
    map = mmap(NULL, sizeof(bms_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        shm_unlink(name);
        return BMS_ERR_IO;
    }
    memset(map, 0, sizeof(bms_shm));
    shm = map;
    if (!cmd_atomics_lock_free(shm)) {
        munmap(map, sizeof(bms_shm));
        shm_unlink(name);
        return BMS_ERR_UNAVAILABLE;
    }
    shm->hdr.magic = BMS_SHM_MAGIC;
    shm->hdr.abi_version = BMS_ABI_VERSION;
    shm->hdr.struct_size = (uint32_t)sizeof(bms_shm);
    shm->hdr.pack_capacity = BMS_MAX_PACKS;
    shm->hdr.pack_count = 0;
    shm->hdr.sync = 0;
    shm->hdr.doorbell = 0;
    shm->hdr.alive = 0;
    *out = shm;
    return BMS_OK;
}

int bms_ipc_open(const char *name, int writable, bms_shm **out)
{
    int fd;
    int flags;
    int prot;
    struct stat st;
    void *map;

    if (!name || !out || name[0] != '/')
        return BMS_ERR_ARG;
    *out = NULL;

    flags = writable ? O_RDWR : O_RDONLY;
    fd = shm_open(name, flags | O_CLOEXEC, 0);
    if (fd < 0)
        return BMS_ERR_UNAVAILABLE;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(bms_shm)) {
        close(fd);
        return BMS_ERR_FORMAT;
    }

    prot = PROT_READ | (writable ? PROT_WRITE : 0);
    map = mmap(NULL, sizeof(bms_shm), prot, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED)
        return BMS_ERR_IO;

    bms_shm *shm = map;
    if (shm->hdr.magic != BMS_SHM_MAGIC) {
        munmap(map, sizeof(bms_shm));
        return BMS_ERR_FORMAT;
    }
    if (shm->hdr.abi_version != BMS_ABI_VERSION) {
        munmap(map, sizeof(bms_shm));
        return BMS_ERR_VERSION;
    }
    if (shm->hdr.struct_size != (uint32_t)sizeof(bms_shm)) {
        munmap(map, sizeof(bms_shm));
        return BMS_ERR_VERSION;
    }
    if (!cmd_atomics_lock_free(shm)) {
        munmap(map, sizeof(bms_shm));
        return BMS_ERR_UNAVAILABLE;
    }
    *out = shm;
    return BMS_OK;
}

void bms_ipc_close(bms_shm *shm)
{
    if (shm)
        munmap(shm, sizeof(bms_shm));
}

void bms_ipc_publish_begin(bms_shm *shm)
{
    uint32_t s = load_acq(&shm->hdr.sync);
    if ((s & 1u) == 0) {
        store_rel(&shm->hdr.sync, s + 1u);
        /* Die ungerade Markierung muss vor allen Daten-Stores sichtbar sein.
         * Ein Release-Store ordnet nur vorangehende Zugriffe; der seq_cst-
         * Fence wirkt als vollstaendige Barriere und haelt auch die folgenden
         * Stores hinter der Markierung. Auf Single-Core unkritisch, auf
         * Multicore noetig. */
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
}

void bms_ipc_publish_end(bms_shm *shm)
{
    uint32_t s = load_acq(&shm->hdr.sync);
    if (s & 1u)
        store_rel(&shm->hdr.sync, s + 1u);
    else
        store_rel(&shm->hdr.sync, s + 2u);

    uint32_t value = fetch_add_acqrel(&shm->hdr.doorbell, 1u) + 1u;
    (void)value;
    (void)syscall(SYS_futex, &shm->hdr.doorbell, FUTEX_WAKE, INT_MAX, NULL,
                  NULL, 0);
}

void bms_ipc_publish(bms_shm *shm)
{
    bms_ipc_publish_begin(shm);
    bms_ipc_publish_end(shm);
}

int bms_snapshot_read(const bms_shm *shm, bms_snapshot *out)
{
    uint32_t packs;

    if (!shm || !out)
        return BMS_ERR_ARG;

    for (unsigned attempt = 0; attempt < BMS_SHM_READ_ATTEMPTS; attempt++) {
        uint32_t s1 = load_acq(&shm->hdr.sync);
        if (s1 & 1u) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            continue;
        }
        out->hdr = shm->hdr;
        packs = out->hdr.pack_count;
        if (packs > BMS_MAX_PACKS)
            packs = BMS_MAX_PACKS;
        if (packs > out->hdr.pack_capacity)
            packs = out->hdr.pack_capacity;
        if (packs > BMS_MAX_PACKS)
            packs = BMS_MAX_PACKS;
        memcpy(out->packs, shm->packs, packs * sizeof(out->packs[0]));
        if (packs < BMS_MAX_PACKS)
            memset(&out->packs[packs], 0,
                   (BMS_MAX_PACKS - packs) * sizeof(out->packs[0]));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = load_acq(&shm->hdr.sync);
        if (s1 == s2 && (s2 & 1u) == 0) {
            out->hdr.pack_count = packs;
            return BMS_OK;
        }
    }
    return BMS_ERR_TIMEOUT;
}

uint32_t bms_ipc_doorbell(const bms_shm *shm)
{
    return shm ? load_acq(&shm->hdr.doorbell) : 0;
}

int bms_ipc_wait(const bms_shm *shm, uint32_t last, int timeout_ms,
                 uint32_t *new_value)
{
    uint32_t current;

    if (!shm)
        return BMS_ERR_ARG;

    current = load_acq(&shm->hdr.doorbell);
    if (current != last) {
        if (new_value)
            *new_value = current;
        return 0;
    }

    struct timespec ts;
    struct timespec *tsp = NULL;
    if (timeout_ms >= 0) {
        ts.tv_sec = timeout_ms / 1000;
        ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
        tsp = &ts;
    }

    int rc = (int)syscall(SYS_futex, &shm->hdr.doorbell, FUTEX_WAIT, current,
                          tsp, NULL, 0);
    if (rc == 0) {
        if (new_value)
            *new_value = load_acq(&shm->hdr.doorbell);
        return 0;
    }
    if (errno == EAGAIN || errno == EINTR) {
        if (new_value)
            *new_value = load_acq(&shm->hdr.doorbell);
        return 0;
    }
    if (errno == ETIMEDOUT) {
        if (new_value)
            *new_value = current;
        return 1;
    }
    return BMS_ERR_IO;
}

uint32_t bms_ipc_pack_count(const bms_shm *shm)
{
    uint32_t packs;
    if (!shm)
        return 0;
    packs = load_acq(&shm->hdr.pack_count);
    if (packs > shm->hdr.pack_capacity)
        packs = shm->hdr.pack_capacity;
    if (packs > BMS_MAX_PACKS)
        packs = BMS_MAX_PACKS;
    return packs;
}

int bms_cmd_submit(bms_shm *shm, uint32_t pack, int set_charge,
                   int charge_enable, int set_discharge, int discharge_enable,
                   int clear_errors, int restart_afe, bms_cmd_token *out)
{
    bms_pack_cmd *cmd;
    bms_cmd_token token = {0, 0, 0};
    uint64_t old_value, new_value;

    if (!shm || pack >= BMS_MAX_PACKS || pack >= bms_ipc_pack_count(shm))
        return BMS_ERR_ARG;

    cmd = &shm->cmd[pack];
    if (clear_errors)
        token.clear_request = fetch_add_acqrel(&cmd->clear_request, 1u) + 1u;
    if (restart_afe)
        token.restart_request = fetch_add_acqrel(&cmd->restart_request, 1u) + 1u;

    /* Freigaben und Sequenz in einem CAS: Zwei gleichzeitige Schreiber koennen
     * so nicht die Freigabe des einen mit der Sequenz des anderen mischen.
     * Die Reihenfolge der erfolgreichen CAS-Vorgaenge ist die eindeutige
     * Serialisierung; der letzte Vorgang bestimmt den Zustand. */
    old_value = load_acq64(&cmd->flags_seq);
    for (;;) {
        new_value = (old_value & ~BMS_CMD_SEQ_MASK) |
                    ((old_value + 1u) & BMS_CMD_SEQ_MASK);
        if (set_charge) {
            if (charge_enable)
                new_value |= BMS_CMD_FLAG_CHARGE;
            else
                new_value &= ~BMS_CMD_FLAG_CHARGE;
        }
        if (set_discharge) {
            if (discharge_enable)
                new_value |= BMS_CMD_FLAG_DISCHARGE;
            else
                new_value &= ~BMS_CMD_FLAG_DISCHARGE;
        }
        if (cas64(&cmd->flags_seq, old_value, new_value))
            break;
        old_value = load_acq64(&cmd->flags_seq);
    }

    token.seq = (uint32_t)(new_value & BMS_CMD_SEQ_MASK);
    if (out)
        *out = token;
    return BMS_OK;
}

void bms_cmd_read(const bms_shm *shm, uint32_t pack, bms_cmd_snapshot *out)
{
    if (!shm || !out || pack >= BMS_MAX_PACKS) {
        if (out)
            memset(out, 0, sizeof(*out));
        return;
    }
    const bms_pack_cmd *cmd = &shm->cmd[pack];
    uint64_t flags_seq = load_acq64(&cmd->flags_seq);
    out->seq = (uint32_t)(flags_seq & BMS_CMD_SEQ_MASK);
    out->charge_enable = (flags_seq & BMS_CMD_FLAG_CHARGE) ? 1u : 0u;
    out->discharge_enable = (flags_seq & BMS_CMD_FLAG_DISCHARGE) ? 1u : 0u;
    out->clear_request = load_acq(&cmd->clear_request);
    out->restart_request = load_acq(&cmd->restart_request);
}

void bms_cmd_ack(bms_shm *shm, uint32_t pack, uint32_t seq,
                 uint32_t clear_request, uint32_t restart_request)
{
    if (!shm || pack >= BMS_MAX_PACKS)
        return;
    bms_pack_cmd *cmd = &shm->cmd[pack];
    store_rel(&cmd->ack, seq);
    store_rel(&cmd->clear_ack, clear_request);
    store_rel(&cmd->restart_ack, restart_request);
}

int bms_cmd_wait_ack(const bms_shm *shm, uint32_t pack, uint32_t seq,
                     int timeout_ms)
{
    uint64_t deadline;
    if (!shm || pack >= BMS_MAX_PACKS)
        return BMS_ERR_ARG;
    deadline = bms_now_ms() + (uint64_t)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        if (load_acq(&shm->cmd[pack].ack) >= seq)
            return BMS_OK;
        if (timeout_ms >= 0 && bms_now_ms() >= deadline)
            return BMS_ERR_TIMEOUT;
        bms_sleep_ms(5);
    }
}

static int wait_counter(const bms_shm *shm, uint32_t pack, int clear,
                        uint32_t request, int timeout_ms)
{
    uint64_t deadline;
    if (!shm || pack >= BMS_MAX_PACKS)
        return BMS_ERR_ARG;
    deadline = bms_now_ms() + (uint64_t)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        uint32_t ack = clear ? load_acq(&shm->cmd[pack].clear_ack)
                             : load_acq(&shm->cmd[pack].restart_ack);
        if (ack >= request)
            return BMS_OK;
        if (timeout_ms >= 0 && bms_now_ms() >= deadline)
            return BMS_ERR_TIMEOUT;
        bms_sleep_ms(5);
    }
}

int bms_cmd_wait_clear(const bms_shm *shm, uint32_t pack, uint32_t request,
                       int timeout_ms)
{
    return wait_counter(shm, pack, 1, request, timeout_ms);
}

int bms_cmd_wait_restart(const bms_shm *shm, uint32_t pack, uint32_t request,
                         int timeout_ms)
{
    return wait_counter(shm, pack, 0, request, timeout_ms);
}
