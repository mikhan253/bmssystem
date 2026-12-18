#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bms/common.h"
#include "bms/util.h"
#include "bms_test.h"

TEST(test_crc8)
{
    const uint8_t ff = 0xFF;
    CHECK_INT(bms_crc8("", 0), 0x00);
    CHECK_INT(bms_crc8(&ff, 1), 0xF3);
    CHECK_INT(bms_crc8("123456789", 9), 0xF4);
    uint8_t four[4] = {0x31, 0x32, 0x33, 0x34};
    CHECK_INT(bms_crc8(four, 4), 0xC2);
}

TEST(test_crc32)
{
    CHECK_INT(bms_crc32("", 0), 0x00000000u);
    CHECK_INT(bms_crc32("123456789", 9), 0xCBF43926u);
    uint8_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(bms_crc32(a, sizeof(a)) != bms_crc32(a, sizeof(a) - 1));
}

TEST(test_interpolate)
{
    float x[3] = {0.0f, 10.0f, 20.0f};
    float y[3] = {1.0f, 3.0f, 7.0f};
    CHECK_NEAR(bms_interpolate(x, y, 3, -1.0f), 1.0f, 1e-6f);
    CHECK_NEAR(bms_interpolate(x, y, 3, 5.0f), 2.0f, 1e-6f);
    CHECK_NEAR(bms_interpolate(x, y, 3, 15.0f), 5.0f, 1e-6f);
    CHECK_NEAR(bms_interpolate(x, y, 3, 25.0f), 7.0f, 1e-6f);
    CHECK(bms_table_is_rising(x, 3));
    float bad[3] = {0.0f, 2.0f, 2.0f};
    CHECK(!bms_table_is_rising(bad, 3));
}

TEST(test_arrays_and_clamp)
{
    float values[5] = {3.0f, -1.0f, 7.5f, 2.0f, 4.0f};
    CHECK_NEAR(bms_min_array(values, 5), -1.0f, 0.0f);
    CHECK_NEAR(bms_max_array(values, 5), 7.5f, 0.0f);
    CHECK_NEAR(bms_avg_array(values, 5), 3.1f, 1e-6f);
    CHECK_NEAR(bms_sum_array(values, 5), 15.5f, 1e-6f);
    CHECK_NEAR(bms_clampf(-1.0f, 0.0f, 2.0f), 0.0f, 0.0f);
    CHECK_NEAR(bms_clampf(3.0f, 0.0f, 2.0f), 2.0f, 0.0f);
}

TEST(test_strlcpy)
{
    char buf[5];
    CHECK_INT(bms_strlcpy(buf, "abcdef", sizeof(buf)), 6);
    CHECK_STREQ(buf, "abcd");
    CHECK_INT(bms_strlcpy(buf, "abc", sizeof(buf)), 3);
    CHECK_STREQ(buf, "abc");
}

TEST(test_file_atomic)
{
    char *dir = test_mkdtemp();
    CHECK(dir != NULL);
    if (!dir)
        return;
    char path[512];
    snprintf(path, sizeof(path), "%s/data.bin", dir);
    uint8_t payload[16];
    for (int i = 0; i < 16; i++)
        payload[i] = (uint8_t)i;
    CHECK_INT(bms_write_file_atomic(path, payload, sizeof(payload), 0644),
              BMS_OK);
    uint8_t *readback = NULL;
    size_t size = 0;
    CHECK_INT(bms_read_file(path, &readback, &size), BMS_OK);
    CHECK_INT(size, sizeof(payload));
    CHECK(readback && memcmp(readback, payload, sizeof(payload)) == 0);
    free(readback);
    unlink(path);
    rmdir(dir);
    free(dir);
}

TEST(test_format_bits)
{
    char buf[128];
    bms_format_faults(BMS_FAULT_CELL_OVER_VOLTAGE | BMS_FAULT_COMM_ERROR, buf,
                      sizeof(buf));
    CHECK(strstr(buf, "CELL_OVER_VOLTAGE") != NULL);
    CHECK(strstr(buf, "COMM_ERROR") != NULL);
    bms_format_faults(0, buf, sizeof(buf));
    CHECK_STREQ(buf, "-");
}

static void run_tests(void)
{
    RUN(test_crc8);
    RUN(test_crc32);
    RUN(test_interpolate);
    RUN(test_arrays_and_clamp);
    RUN(test_strlcpy);
    RUN(test_file_atomic);
    RUN(test_format_bits);
}

TEST_MAIN("util")
