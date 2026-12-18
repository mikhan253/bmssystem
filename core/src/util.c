#include "bms/util.h"

#include "bms/common.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static const uint8_t s_crc8_table[256] = {
    0x00, 0x07, 0x0E, 0x09, 0x1C, 0x1B, 0x12, 0x15, 0x38, 0x3F, 0x36, 0x31,
    0x24, 0x23, 0x2A, 0x2D, 0x70, 0x77, 0x7E, 0x79, 0x6C, 0x6B, 0x62, 0x65,
    0x48, 0x4F, 0x46, 0x41, 0x54, 0x53, 0x5A, 0x5D, 0xE0, 0xE7, 0xEE, 0xE9,
    0xFC, 0xFB, 0xF2, 0xF5, 0xD8, 0xDF, 0xD6, 0xD1, 0xC4, 0xC3, 0xCA, 0xCD,
    0x90, 0x97, 0x9E, 0x99, 0x8C, 0x8B, 0x82, 0x85, 0xA8, 0xAF, 0xA6, 0xA1,
    0xB4, 0xB3, 0xBA, 0xBD, 0xC7, 0xC0, 0xC9, 0xCE, 0xDB, 0xDC, 0xD5, 0xD2,
    0xFF, 0xF8, 0xF1, 0xF6, 0xE3, 0xE4, 0xED, 0xEA, 0xB7, 0xB0, 0xB9, 0xBE,
    0xAB, 0xAC, 0xA5, 0xA2, 0x8F, 0x88, 0x81, 0x86, 0x93, 0x94, 0x9D, 0x9A,
    0x27, 0x20, 0x29, 0x2E, 0x3B, 0x3C, 0x35, 0x32, 0x1F, 0x18, 0x11, 0x16,
    0x03, 0x04, 0x0D, 0x0A, 0x57, 0x50, 0x59, 0x5E, 0x4B, 0x4C, 0x45, 0x42,
    0x6F, 0x68, 0x61, 0x66, 0x73, 0x74, 0x7D, 0x7A, 0x89, 0x8E, 0x87, 0x80,
    0x95, 0x92, 0x9B, 0x9C, 0xB1, 0xB6, 0xBF, 0xB8, 0xAD, 0xAA, 0xA3, 0xA4,
    0xF9, 0xFE, 0xF7, 0xF0, 0xE5, 0xE2, 0xEB, 0xEC, 0xC1, 0xC6, 0xCF, 0xC8,
    0xDD, 0xDA, 0xD3, 0xD4, 0x69, 0x6E, 0x67, 0x60, 0x75, 0x72, 0x7B, 0x7C,
    0x51, 0x56, 0x5F, 0x58, 0x4D, 0x4A, 0x43, 0x44, 0x19, 0x1E, 0x17, 0x10,
    0x05, 0x02, 0x0B, 0x0C, 0x21, 0x26, 0x2F, 0x28, 0x3D, 0x3A, 0x33, 0x34,
    0x4E, 0x49, 0x40, 0x47, 0x52, 0x55, 0x5C, 0x5B, 0x76, 0x71, 0x78, 0x7F,
    0x6A, 0x6D, 0x64, 0x63, 0x3E, 0x39, 0x30, 0x37, 0x22, 0x25, 0x2C, 0x2B,
    0x06, 0x01, 0x08, 0x0F, 0x1A, 0x1D, 0x14, 0x13, 0xAE, 0xA9, 0xA0, 0xA7,
    0xB2, 0xB5, 0xBC, 0xBB, 0x96, 0x91, 0x98, 0x9F, 0x8A, 0x8D, 0x84, 0x83,
    0xDE, 0xD9, 0xD0, 0xD7, 0xC2, 0xC5, 0xCC, 0xCB, 0xE6, 0xE1, 0xE8, 0xEF,
    0xFA, 0xFD, 0xF4, 0xF3
};

uint8_t bms_crc8(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint8_t crc = 0x00;

    while (len >= 4) {
        crc = s_crc8_table[crc ^ *p++];
        crc = s_crc8_table[crc ^ *p++];
        crc = s_crc8_table[crc ^ *p++];
        crc = s_crc8_table[crc ^ *p++];
        len -= 4;
    }
    while (len--)
        crc = s_crc8_table[crc ^ *p++];
    return crc;
}

uint32_t bms_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;

    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

uint64_t bms_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void bms_now_ts(uint32_t *sec, uint32_t *nsec)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        *sec = 0;
        *nsec = 0;
        return;
    }
    *sec = (uint32_t)ts.tv_sec;
    *nsec = (uint32_t)ts.tv_nsec;
}

void bms_sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

float bms_clampf(float value, float lo, float hi)
{
    if (value < lo)
        return lo;
    if (value > hi)
        return hi;
    return value;
}

double bms_clampd(double value, double lo, double hi)
{
    if (value < lo)
        return lo;
    if (value > hi)
        return hi;
    return value;
}

float bms_min_array(const float *values, size_t count)
{
    float result;
    if (!values || count == 0)
        return 0.0f;
    result = values[0];
    for (size_t i = 1; i < count; i++)
        if (values[i] < result)
            result = values[i];
    return result;
}

float bms_max_array(const float *values, size_t count)
{
    float result;
    if (!values || count == 0)
        return 0.0f;
    result = values[0];
    for (size_t i = 1; i < count; i++)
        if (values[i] > result)
            result = values[i];
    return result;
}

float bms_sum_array(const float *values, size_t count)
{
    float result = 0.0f;
    if (!values)
        return 0.0f;
    for (size_t i = 0; i < count; i++)
        result += values[i];
    return result;
}

float bms_avg_array(const float *values, size_t count)
{
    if (!values || count == 0)
        return 0.0f;
    return bms_sum_array(values, count) / (float)count;
}

float bms_interpolate(const float *x, const float *y, size_t count, float value)
{
    if (!x || !y || count == 0)
        return 0.0f;
    if (count == 1 || value <= x[0])
        return y[0];
    if (value >= x[count - 1])
        return y[count - 1];

    for (size_t i = 0; i + 1 < count; i++) {
        if (value >= x[i] && value <= x[i + 1]) {
            float dx = x[i + 1] - x[i];
            if (fabsf(dx) < 1e-12f)
                return y[i];
            return y[i] + (y[i + 1] - y[i]) * (value - x[i]) / dx;
        }
    }
    return y[count - 1];
}

int bms_table_is_rising(const float *values, size_t count)
{
    if (!values || count < 2)
        return 0;
    for (size_t i = 1; i < count; i++)
        if (!(values[i] > values[i - 1]))
            return 0;
    return 1;
}

size_t bms_strlcpy(char *dst, const char *src, size_t dst_size)
{
    size_t src_len;
    if (!dst || dst_size == 0)
        return 0;
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    src_len = strlen(src);
    if (src_len >= dst_size) {
        memcpy(dst, src, dst_size - 1);
        dst[dst_size - 1] = '\0';
    } else {
        memcpy(dst, src, src_len + 1);
    }
    return src_len;
}

int bms_mkdir_p(const char *path, unsigned mode)
{
    char tmp[BMS_PATH_MAX * 2];
    size_t len;
    if (!path || !*path)
        return BMS_ERR_ARG;
    len = strlen(path);
    if (len >= sizeof(tmp))
        return BMS_ERR_RANGE;
    memcpy(tmp, path, len + 1);

    if (tmp[len - 1] == '/')
        tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST)
            return BMS_ERR_IO;
        *p = '/';
    }
    if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST)
        return BMS_ERR_IO;
    return BMS_OK;
}

int bms_write_file_atomic(const char *path, const void *data, size_t size,
                          unsigned mode)
{
    char tmp[BMS_PATH_MAX * 2 + 16];
    char dir[BMS_PATH_MAX * 2];
    const char *slash;
    int fd;
    int rc = BMS_OK;

    if (!path || !data)
        return BMS_ERR_ARG;

    if (snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid()) >=
        (int)sizeof(tmp))
        return BMS_ERR_RANGE;

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, (mode_t)mode);
    if (fd < 0)
        return BMS_ERR_IO;

    const uint8_t *p = (const uint8_t *)data;
    size_t remaining = size;
    while (remaining > 0) {
        ssize_t written = write(fd, p, remaining);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            rc = BMS_ERR_IO;
            break;
        }
        if (written == 0) {
            rc = BMS_ERR_IO; /* kein Fortschritt: sonst Endlosschleife */
            break;
        }
        p += (size_t)written;
        remaining -= (size_t)written;
    }

    if (rc == BMS_OK && fsync(fd) != 0)
        rc = BMS_ERR_IO;
    if (close(fd) != 0 && rc == BMS_OK)
        rc = BMS_ERR_IO;

    if (rc == BMS_OK && rename(tmp, path) != 0)
        rc = BMS_ERR_IO;

    if (rc != BMS_OK) {
        unlink(tmp);
        return rc;
    }

    /* Verzeichniseintrag dauerhaft machen (best effort). */
    bms_strlcpy(dir, path, sizeof(dir));
    slash = strrchr(dir, '/');
    if (slash) {
        if (slash == dir)
            dir[1] = '\0';
        else
            dir[slash - dir] = '\0';
        fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd >= 0) {
            (void)fsync(fd);
            close(fd);
        }
    }
    return BMS_OK;
}

int bms_read_file(const char *path, uint8_t **data, size_t *size)
{
    struct stat st;
    int fd;
    uint8_t *buf;
    size_t done = 0;

    if (!path || !data || !size)
        return BMS_ERR_ARG;
    *data = NULL;
    *size = 0;

    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return BMS_ERR_IO;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        close(fd);
        return BMS_ERR_IO;
    }
    buf = malloc((size_t)st.st_size + 1u);
    if (!buf) {
        close(fd);
        return BMS_ERR_NOMEM;
    }
    while (done < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + done, (size_t)st.st_size - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            free(buf);
            close(fd);
            return BMS_ERR_IO;
        }
        if (n == 0)
            break;
        done += (size_t)n;
    }
    close(fd);
    buf[done] = '\0';
    *data = buf;
    *size = done;
    return BMS_OK;
}

int bms_float_valid(float value, float min, float max)
{
    return isfinite(value) && value >= min && value <= max;
}

int bms_double_valid(double value, double min, double max)
{
    return isfinite(value) && value >= min && value <= max;
}

void bms_format_bits(uint32_t mask, bms_bit_name_fn name_fn, char *buf,
                     size_t len)
{
    size_t used = 0;
    if (!buf || len == 0)
        return;
    buf[0] = '\0';
    if (mask == 0) {
        bms_strlcpy(buf, "-", len);
        return;
    }
    for (unsigned bit = 0; bit < 32; bit++) {
        const char *name;
        int n;
        if (!(mask & (1u << bit)))
            continue;
        name = name_fn ? name_fn(bit) : NULL;
        if (!name)
            continue;
        n = snprintf(buf + used, len - used, "%s%s", used ? "," : "", name);
        if (n < 0 || (size_t)n >= len - used)
            break;
        used += (size_t)n;
    }
    if (used == 0)
        bms_strlcpy(buf, "?", len);
}
