#include <math.h>
#include <stddef.h>

#include "bms/calib.h"
#include "bms/common.h"
#include "bms_test.h"

TEST(test_fit_exact_line)
{
    /* Zwei Punkte legen die Gerade exakt fest. */
    bms_calib_point p[2] = {{10.0, 12.0}, {20.0, 22.0}};
    double gain = 0.0;
    double offset = 0.0;
    double worst = -1.0;

    CHECK_INT(bms_calib_fit(p, 2, &gain, &offset, &worst), BMS_OK);
    CHECK_NEAR(gain, 1.0, 1e-12);
    CHECK_NEAR(offset, 2.0, 1e-12);
    CHECK_NEAR(worst, 0.0, 1e-12);
}

TEST(test_fit_three_points)
{
    /* y = 1.02 * x - 0.5 */
    bms_calib_point p[3] = {{-100.0, -102.5}, {0.0, -0.5}, {100.0, 101.5}};
    double gain = 0.0;
    double offset = 0.0;
    double worst = -1.0;

    CHECK_INT(bms_calib_fit(p, 3, &gain, &offset, &worst), BMS_OK);
    CHECK_NEAR(gain, 1.02, 1e-9);
    CHECK_NEAR(offset, -0.5, 1e-9);
    CHECK_NEAR(worst, 0.0, 1e-9);
}

TEST(test_fit_least_squares_with_noise)
{
    /* Drei Punkte mit je 1 A Abweichung: die Regression liegt in der Mitte. */
    bms_calib_point p[3] = {{0.0, 1.0}, {10.0, 11.0}, {20.0, 19.0}};
    double gain = 0.0;
    double offset = 0.0;
    double worst = -1.0;

    CHECK_INT(bms_calib_fit(p, 3, &gain, &offset, &worst), BMS_OK);
    CHECK_NEAR(gain, 0.9, 1e-9);
    CHECK_NEAR(offset, 1.333333333, 1e-6);
    CHECK_NEAR(worst, 0.666666666, 1e-6);
}

TEST(test_fit_rejects_bad_input)
{
    bms_calib_point one[1] = {{1.0, 2.0}};
    CHECK_INT(bms_calib_fit(one, 1, NULL, NULL, NULL), BMS_ERR_ARG);
    CHECK_INT(bms_calib_fit(NULL, 3, NULL, NULL, NULL), BMS_ERR_ARG);

    /* Keine Streuung in x. */
    bms_calib_point flat[3] = {{5.0, 1.0}, {5.0, 2.0}, {5.0, 3.0}};
    CHECK_INT(bms_calib_fit(flat, 3, NULL, NULL, NULL), BMS_ERR_RANGE);
    CHECK_INT(bms_calib_points_ok(flat, 3), BMS_ERR_RANGE);

    /* Nicht-endlicher Messwert. */
    bms_calib_point nan_point[3] = {{0.0, 0.0}, {10.0, NAN}, {20.0, 20.0}};
    CHECK_INT(bms_calib_fit(nan_point, 3, NULL, NULL, NULL), BMS_ERR_ARG);
}

TEST(test_points_ok)
{
    bms_calib_point p[3] = {{-100.0, -100.0}, {0.0, 0.0}, {100.0, 100.0}};
    CHECK_INT(bms_calib_points_ok(p, 3), BMS_OK);
    CHECK_INT(bms_calib_points_ok(p, 0), BMS_ERR_ARG);
}

static void run_tests(void)
{
    RUN(test_fit_exact_line);
    RUN(test_fit_three_points);
    RUN(test_fit_least_squares_with_noise);
    RUN(test_fit_rejects_bad_input);
    RUN(test_points_ok);
}

TEST_MAIN("calib")
