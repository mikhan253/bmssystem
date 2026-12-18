#ifndef BMS_TEST_H
#define BMS_TEST_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_tests_run;
static int g_tests_failed;

#define TEST(name) static void name(void)

#define RUN(fn)                                                          \
    do {                                                                 \
        int before_ = g_tests_failed;                                    \
        g_tests_run++;                                                   \
        printf("  %-52s ", #fn);                                         \
        fn();                                                            \
        if (g_tests_failed == before_)                                   \
            printf("OK\n");                                              \
        else                                                             \
            printf("FEHLER\n");                                          \
    } while (0)

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("\n    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_tests_failed++;                                            \
        }                                                                \
    } while (0)

#define CHECK_MSG(cond, fmt, ...)                                        \
    do {                                                                 \
        if (!(cond)) {                                                   \
            printf("\n    FAIL %s:%d: " fmt "\n", __FILE__, __LINE__,    \
                   ##__VA_ARGS__);                                       \
            g_tests_failed++;                                            \
        }                                                                \
    } while (0)

#define CHECK_INT(actual, expected)                                      \
    do {                                                                 \
        long long a_ = (long long)(actual);                              \
        long long e_ = (long long)(expected);                            \
        if (a_ != e_) {                                                  \
            printf("\n    FAIL %s:%d: %s = %lld, erwartet %lld\n",       \
                   __FILE__, __LINE__, #actual, a_, e_);                 \
            g_tests_failed++;                                            \
        }                                                                \
    } while (0)

#define CHECK_NEAR(actual, expected, tol)                                \
    do {                                                                 \
        double a_ = (double)(actual);                                    \
        double e_ = (double)(expected);                                  \
        double t_ = (double)(tol);                                       \
        if (!(fabs(a_ - e_) <= t_)) {                                    \
            printf("\n    FAIL %s:%d: %s = %.6f, erwartet %.6f +/- %.6f\n", \
                   __FILE__, __LINE__, #actual, a_, e_, t_);             \
            g_tests_failed++;                                            \
        }                                                                \
    } while (0)

#define CHECK_STREQ(actual, expected)                                    \
    do {                                                                 \
        const char *a_ = (actual);                                       \
        const char *e_ = (expected);                                     \
        if (!a_ || !e_ || strcmp(a_, e_) != 0) {                         \
            printf("\n    FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__,     \
                   __LINE__, a_ ? a_ : "(null)", e_ ? e_ : "(null)");    \
            g_tests_failed++;                                            \
        }                                                                \
    } while (0)

#define TEST_MAIN(title)                                                 \
    int main(void)                                                       \
    {                                                                    \
        printf("=== %s ===\n", title);                                   \
        run_tests();                                                     \
        printf("%d Test(s), %d Fehler\n", g_tests_run, g_tests_failed);  \
        return g_tests_failed ? 1 : 0;                                   \
    }

/* Erzeugt ein temporäres Verzeichnis. Der Rückgabewert muss free() bekommen. */
static inline char *test_mkdtemp(void)
{
    char template[] = "/tmp/bms_test_XXXXXX";
    char *result = mkdtemp(template);
    return result ? strdup(result) : NULL;
}

#endif /* BMS_TEST_H */
