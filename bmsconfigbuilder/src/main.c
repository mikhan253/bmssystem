#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/config.h"
#include "bms/util.h"
#include "config_json.h"

static void usage(FILE *out)
{
    fprintf(out,
            "bmsconfigbuilder - erzeugt die Binärkonfiguration für bmsd\n\n"
            "  -i, --input FILE    JSON-Eingabe (Standard: bms.json)\n"
            "  -o, --output DIR    Ausgabeverzeichnis (Standard: conf)\n"
            "      --check         nur prüfen, nichts schreiben\n"
            "      --dump          wirksame Konfiguration ausgeben\n"
            "  -v, --verbose       mehr Ausgaben\n"
            "  -h, --help          diese Hilfe\n\n"
            "Erzeugt global.bin sowie pack0.bin..packN-1.bin.\n");
}

int main(int argc, char **argv)
{
    static const struct option long_opts[] = {
        {"input", required_argument, NULL, 'i'},
        {"output", required_argument, NULL, 'o'},
        {"check", no_argument, NULL, 1000},
        {"dump", no_argument, NULL, 1001},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };

    const char *input = "bms.json";
    const char *output = "conf";
    int check = 0;
    int dump = 0;
    int verbose = 0;

    int c;
    while ((c = getopt_long(argc, argv, "i:o:vh", long_opts, NULL)) != -1) {
        switch (c) {
        case 'i':
            input = optarg;
            break;
        case 'o':
            output = optarg;
            break;
        case 1000:
            check = 1;
            break;
        case 1001:
            dump = 1;
            break;
        case 'v':
            verbose = 1;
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

    bms_global_config global;
    bms_pack_config *packs = NULL;
    uint32_t pack_count = 0;
    char err[256];

    int rc = bms_json_load(input, &global, &packs, &pack_count, err,
                           sizeof(err));
    if (rc != BMS_OK) {
        fprintf(stderr, "FEHLER in '%s': %s\n", input, err);
        free(packs);
        return 1;
    }

    printf("Konfiguration '%s': %u Packs, Zyklus %u ms\n", input, pack_count,
           global.cycle_time_ms);
    if (verbose || dump) {
        printf("  ShMem %s\n  Zustand %s\n  SPI %s @ %u Hz\n  CS %s, %u Pins\n"
               "  IIO %s (gain %.5f, offset %.3f, %0.1f..%.1f V)\n"
               "  Monitor-Socket %s\n"
               "  Entladelimit gesamt %.1f A%s\n",
               global.shm_name, global.state_dir, global.spi_device,
               global.spi_speed_hz, global.gpio_chip, global.cs_pin_count,
               global.iio_path, global.bus_voltage_gain,
               global.bus_voltage_offset, global.bus_voltage_min,
               global.bus_voltage_max, global.monitor_socket,
               global.max_total_discharge_current_a,
               global.max_total_discharge_current_a > 0.0f ? "" : " (aus)");
        printf("  ALERT %s, %u Pins", global.alert_chip,
               global.alert_pin_count);
        if (global.alert_pin_count > 0) {
            printf(" [");
            for (uint32_t i = 0; i < global.alert_pin_count; i++)
                printf("%s%u", i ? " " : "", global.alert_pins[i]);
            printf("]");
        } else {
            printf(" (aus)");
        }
        printf("\n");
        printf("  MQTT %s", global.mqtt_enabled ? "an" : "aus");
        if (global.mqtt_enabled)
            printf(" (%s:%u, Topic %s, Intervall %u s)", global.mqtt_host,
                   global.mqtt_port, global.mqtt_topic,
                   global.mqtt_interval_s);
        printf("\n");
    }
    if (dump) {
        for (uint32_t i = 0; i < pack_count; i++)
            bms_config_dump_pack(&packs[i], stdout);
    }

    if (check) {
        printf("Prüfung OK.\n");
        free(packs);
        return 0;
    }

    if (bms_mkdir_p(output, 0755) != BMS_OK) {
        fprintf(stderr, "FEHLER: Ausgabeverzeichnis '%s' nicht anlegbar\n",
                output);
        free(packs);
        return 1;
    }

    char path[BMS_PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s/global.bin", output);
    if (bms_config_write(path, BMS_MAGIC_GLOBAL, &global, sizeof(global)) !=
        BMS_OK) {
        fprintf(stderr, "FEHLER: '%s' nicht schreibbar\n", path);
        free(packs);
        return 1;
    }
    printf("  -> %s\n", path);

    for (uint32_t i = 0; i < pack_count; i++) {
        snprintf(path, sizeof(path), "%s/pack%u.bin", output, i);
        if (bms_config_write(path, BMS_MAGIC_PACK, &packs[i],
                             sizeof(packs[i])) != BMS_OK) {
            fprintf(stderr, "FEHLER: '%s' nicht schreibbar\n", path);
            free(packs);
            return 1;
        }
        printf("  -> %s (%s, %u Register)\n", path, packs[i].name,
               packs[i].register_count);
    }

    free(packs);
    printf("Fertig: %u Pack-Konfiguration(en) erzeugt.\n", pack_count);
    return 0;
}
