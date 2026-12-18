#include "bms/log.h"

#include <stdio.h>
#include <syslog.h>
#include <time.h>

static int g_verbose;
static int g_syslog;

void bms_log_init(const char *ident, int verbose, int use_syslog)
{
    g_verbose = verbose ? 1 : 0;
    g_syslog = use_syslog ? 1 : 0;
    if (g_syslog)
        openlog(ident ? ident : "bms", LOG_PID | LOG_NDELAY | LOG_CONS,
                LOG_DAEMON);
}

void bms_log_close(void)
{
    if (g_syslog)
        closelog();
    g_syslog = 0;
}

static int to_syslog_priority(bms_loglevel level)
{
    switch (level) {
    case BMS_LOG_ERR:
        return LOG_ERR;
    case BMS_LOG_WARNING:
        return LOG_WARNING;
    case BMS_LOG_NOTICE:
        return LOG_NOTICE;
    case BMS_LOG_INFO:
        return LOG_INFO;
    case BMS_LOG_DEBUG:
    default:
        return LOG_DEBUG;
    }
}

static const char *level_name(bms_loglevel level)
{
    switch (level) {
    case BMS_LOG_ERR:
        return "ERR";
    case BMS_LOG_WARNING:
        return "WARN";
    case BMS_LOG_NOTICE:
        return "NOTE";
    case BMS_LOG_INFO:
        return "INFO";
    case BMS_LOG_DEBUG:
    default:
        return "DEBUG";
    }
}

void bms_log(bms_loglevel level, const char *fmt, ...)
{
    va_list ap;

    if (g_syslog) {
        va_start(ap, fmt);
        vsyslog(to_syslog_priority(level), fmt, ap);
        va_end(ap);
    }

    if (g_verbose) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        fprintf(stderr, "%02ld:%02ld:%02ld.%03ld %-5s ", ts.tv_sec % 86400 / 3600,
                ts.tv_sec % 3600 / 60, ts.tv_sec % 60, ts.tv_nsec / 1000000,
                level_name(level));
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        fputc('\n', stderr);
        fflush(stderr);
    }
}
