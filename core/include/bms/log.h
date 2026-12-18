#ifndef BMS_LOG_H
#define BMS_LOG_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BMS_LOG_ERR = 3,
    BMS_LOG_WARNING = 4,
    BMS_LOG_NOTICE = 5,
    BMS_LOG_INFO = 6,
    BMS_LOG_DEBUG = 7
} bms_loglevel;

/**
 * Initialisiert Syslog (optional) und die Ausgabe auf stderr.
 * Ohne verbose wird ausschließlich Syslog verwendet.
 */
void bms_log_init(const char *ident, int verbose, int use_syslog);
void bms_log_close(void);

void bms_log(bms_loglevel level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#define BMS_LOGE(...) bms_log(BMS_LOG_ERR, __VA_ARGS__)
#define BMS_LOGW(...) bms_log(BMS_LOG_WARNING, __VA_ARGS__)
#define BMS_LOGI(...) bms_log(BMS_LOG_INFO, __VA_ARGS__)
#define BMS_LOGD(...) bms_log(BMS_LOG_DEBUG, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* BMS_LOG_H */
