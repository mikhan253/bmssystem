#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/log.h"
#include "bms/sim.h"
#include "daemon.h"

static void usage(FILE *out)
{
    fprintf(out,
            "bmsd - Batteriemanagement-Daemon für PB7170-Strings\n\n"
            "Aufruf: bmsd [Optionen]\n\n"
            "  -c, --config DIR       Konfigurationsverzeichnis (Standard: conf)\n"
            "  -s, --shm NAME         Shared-Memory-Name (überschreibt Config)\n"
            "      --state-dir DIR    Verzeichnis für persistente Zustände\n"
            "      --spi DEV          SPI-Gerät (z.B. /dev/spidev0.0)\n"
            "      --gpio-chip DEV    GPIO-Chip für den CS-Multiplexer\n"
            "      --iio PATH         IIO-Rohdatei der Busspannung\n"
            "      --lock-file FILE   Lock-Datei (Standard: <state-dir>/bmsd.lock)\n"
            "      --priority N       SCHED_FIFO-Priorität (Standard 20, 0=aus)\n"
#if BMS_WITH_SIM
            "      --simulate         Hardware durch Simulation ersetzen\n"
            "      --sim-load A       mittlere Netzbuslast in A (positiv=entladen)\n"
            "      --sim-profile      dynamisches Last-/PV-Profil mit Rauschen\n"
            "      --sim-fault MODE   none|overtemp|cell_uv|cell_ov|"
            "wirebreak|wirebreak_top|comm|bus|mux\n"
#endif
            "      --cycles N         nach N Zyklen beenden (Tests)\n"
            "      --once             genau einen Zyklus ausführen (Tests)\n"
            "      --no-syslog        nicht nach Syslog schreiben\n"
            "  -v, --verbose          zusätzlich auf stderr loggen\n"
            "  -h, --help             diese Hilfe\n\n"
#if BMS_WITH_SIM
            "Ohne --simulate wird echte Hardware benötigt (SPI, GPIO-CS, IIO).\n"
            "Ein Host-Build ohne libgpiod unterstützt nur --simulate.\n");
#else
            "Dieser Build enthält keine Simulation (SIM=0).\n");
#endif
}

#if BMS_WITH_SIM
static int parse_fault(const char *text)
{
    if (!text || !*text || strcmp(text, "none") == 0)
        return BMS_SIM_FAULT_NONE;
    if (strcmp(text, "overtemp") == 0)
        return BMS_SIM_FAULT_OVERTEMP;
    if (strcmp(text, "cell_uv") == 0)
        return BMS_SIM_FAULT_CELL_UV;
    if (strcmp(text, "cell_ov") == 0)
        return BMS_SIM_FAULT_CELL_OV;
    if (strcmp(text, "wirebreak") == 0)
        return BMS_SIM_FAULT_WIREBREAK;
    if (strcmp(text, "wirebreak_top") == 0)
        return BMS_SIM_FAULT_WIREBREAK_TOP;
    if (strcmp(text, "comm") == 0)
        return BMS_SIM_FAULT_COMM;
    if (strcmp(text, "bus") == 0)
        return BMS_SIM_FAULT_BUS_INVALID;
    if (strcmp(text, "mux") == 0)
        return BMS_SIM_FAULT_MUX;
    return -1;
}
#endif /* BMS_WITH_SIM */

/* Strenge Zahlpruefung fuer Optionsargumente: atoi()/strtof() ohne errno und
 * endptr akzeptieren "abc" als 0 und "1.5junk" als 1.5. */
static int parse_int_opt(const char *text, long min, long max, long *out)
{
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < min || value > max)
        return -1;
    *out = value;
    return 0;
}

int main(int argc, char **argv)
{
    static const struct option long_opts[] = {
        {"config", required_argument, NULL, 'c'},
        {"shm", required_argument, NULL, 's'},
        {"state-dir", required_argument, NULL, 1000},
        {"spi", required_argument, NULL, 1001},
        {"gpio-chip", required_argument, NULL, 1002},
        {"iio", required_argument, NULL, 1003},
        {"lock-file", required_argument, NULL, 1004},
        {"priority", required_argument, NULL, 1005},
        {"simulate", no_argument, NULL, 1006},
        {"sim-load", required_argument, NULL, 1007},
        {"sim-profile", no_argument, NULL, 1008},
        {"sim-fault", required_argument, NULL, 1009},
        {"cycles", required_argument, NULL, 1010},
        {"once", no_argument, NULL, 1011},
        {"no-syslog", no_argument, NULL, 1012},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };

    bmsd_options opt;
    memset(&opt, 0, sizeof(opt));
    opt.priority = 20;
    opt.use_syslog = 1;
    opt.sim_load = 30.0f;

    int c;
    while ((c = getopt_long(argc, argv, "c:s:vh", long_opts, NULL)) != -1) {
        switch (c) {
        case 'c':
            opt.config_dir = optarg;
            break;
        case 's':
            opt.shm_name = optarg;
            break;
        case 1000:
            opt.state_dir = optarg;
            break;
        case 1001:
            opt.spi_device = optarg;
            break;
        case 1002:
            opt.gpio_chip = optarg;
            break;
        case 1003:
            opt.iio_path = optarg;
            break;
        case 1004:
            opt.lock_file = optarg;
            break;
        case 1005: {
            long value;
            if (parse_int_opt(optarg, 0, 99, &value) != 0) {
                fprintf(stderr, "--priority erwartet 0..99: %s\n", optarg);
                return 2;
            }
            opt.priority = (int)value;
            break;
        }
        case 1006:
            opt.simulate = 1;
            break;
        case 1007: {
            char *end = NULL;
            errno = 0;
            float load = strtof(optarg, &end);
            if (errno != 0 || end == optarg || *end != '\0' || !isfinite(load)) {
                fprintf(stderr, "--sim-load erwartet eine Zahl: %s\n", optarg);
                return 2;
            }
            opt.sim_load = load;
            break;
        }
        case 1008:
            opt.sim_profile = 1;
            break;
        case 1009: {
#if BMS_WITH_SIM
            int fault = parse_fault(optarg);
            if (fault < 0) {
                fprintf(stderr, "Unbekannter Simulationsfehler: %s\n", optarg);
                return 2;
            }
            opt.sim_fault = fault;
#else
            fprintf(stderr,
                    "--sim-fault ist in diesem Build nicht enthalten "
                    "(mit SIM=1 bauen)\n");
            return 2;
#endif
            break;
        }
        case 1010: {
            long value;
            if (parse_int_opt(optarg, 0, 1000000, &value) != 0) {
                fprintf(stderr, "--cycles erwartet 0..1000000: %s\n", optarg);
                return 2;
            }
            opt.cycles = (int)value;
            break;
        }
        case 1011:
            opt.run_once = 1;
            break;
        case 1012:
            opt.use_syslog = 0;
            break;
        case 'v':
            opt.verbose = 1;
            break;
        case 'h':
            usage(stdout);
            return 0;
        default:
            usage(stderr);
            return 2;
        }
    }

    if (optind < argc) {
        fprintf(stderr, "Unerwartetes Argument: %s\n", argv[optind]);
        return 2;
    }

    if (opt.priority < 0 || opt.priority > 99) {
        fprintf(stderr, "Priorität muss zwischen 0 und 99 liegen\n");
        return 2;
    }

    bms_log_init("bmsd", opt.verbose, opt.use_syslog);
    int rc = bmsd_run(&opt);
    bms_log_close();
    return rc;
}
