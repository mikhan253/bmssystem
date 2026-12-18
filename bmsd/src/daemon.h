#ifndef BMSD_DAEMON_H
#define BMSD_DAEMON_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *config_dir;
    const char *shm_name;
    const char *state_dir;
    const char *spi_device;
    const char *gpio_chip;
    const char *iio_path;
    const char *lock_file;
    int verbose;
    int use_syslog;
    int simulate;
    int sim_profile;
    int sim_fault;       /* bms_sim_fault */
    float sim_load;
    int priority;        /* 0 = nicht ändern */
    int run_once;        /* für Tests: ein Zyklus, dann beenden */
    int cycles;          /* >0: nach so vielen Zyklen beenden (Tests) */
} bmsd_options;

int bmsd_run(const bmsd_options *options);

#ifdef __cplusplus
}
#endif

#endif /* BMSD_DAEMON_H */
