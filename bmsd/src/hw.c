#include "hw.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "bms/log.h"
#include "bms/util.h"

#if BMS_WITH_GPIO
#include <gpiod.h>
#endif

struct bms_hw {
    int spi_fd;
    int bus_fd;
    uint32_t speed_hz;
    uint32_t afe_index[BMS_MAX_PACKS];
    uint32_t pack_count;
    char iio_path[BMS_PATH_MAX];

    /* CS-Multiplexer */
    uint32_t cs_pin_count;
    unsigned int cs_pins[BMS_MAX_PACKS];

    /* ALERT-Rueckmeldung je String (aktiv low). */
    uint32_t alert_pin_count;
    unsigned int alert_pins[BMS_MAX_PACKS];
#if BMS_WITH_GPIO
    struct gpiod_chip *chip;
    struct gpiod_line_request *request;
    struct gpiod_chip *alert_chip;
    struct gpiod_line_request *alert_request;
#endif
};

#if BMS_WITH_GPIO
static int hw_select(void *ctx, uint32_t pack)
{
    bms_hw *hw = ctx;
    if (!hw || pack >= hw->pack_count)
        return BMS_ERR_ARG;
    /* Ohne CS-Multiplexer haengt genau ein String am SPI-Bus: nichts zu tun. */
    if (hw->cs_pin_count == 0)
        return BMS_OK;
    if (!hw->request)
        return BMS_ERR_UNAVAILABLE;

    uint32_t index = hw->afe_index[pack];
    enum gpiod_line_value values[BMS_MAX_PACKS];
    for (uint32_t i = 0; i < hw->cs_pin_count; i++)
        values[i] = ((index >> i) & 1u) ? GPIOD_LINE_VALUE_ACTIVE
                                         : GPIOD_LINE_VALUE_INACTIVE;
    if (gpiod_line_request_set_values(hw->request, values) != 0) {
        BMS_LOGD("CS-Multiplexer auf Pack %u (Adresse %u) nicht setzbar: %s",
                 pack + 1, index, strerror(errno));
        return BMS_ERR_IO;
    }
    return BMS_OK;
}
#else
static int hw_select(void *ctx, uint32_t pack)
{
    (void)ctx;
    (void)pack;
    return BMS_ERR_UNAVAILABLE;
}
#endif

static int hw_afe_read(void *ctx, uint32_t pack, uint8_t addr, uint16_t *out,
                       uint8_t count)
{
    bms_hw *hw = ctx;
    uint8_t tx[PB7170_SPI_MAX_FRAME];
    uint8_t rx[PB7170_SPI_MAX_FRAME];
    size_t len = 0;

    if (!hw || !out || hw->spi_fd < 0 || pack >= hw->pack_count)
        return BMS_ERR_ARG;
    memset(tx, 0, sizeof(tx));
    memset(rx, 0, sizeof(rx));
    bms_pb7170_prepare_read(addr, count, tx, &len);
    if (len > sizeof(tx))
        return BMS_ERR_RANGE;

    struct spi_ioc_transfer tr;
    memset(&tr, 0, sizeof(tr));
    tr.tx_buf = (unsigned long)tx;
    tr.rx_buf = (unsigned long)rx;
    tr.len = (uint32_t)len;
    tr.speed_hz = hw->speed_hz;
    tr.bits_per_word = 8;
    tr.delay_usecs = 0;
    tr.cs_change = 0;

    if (ioctl(hw->spi_fd, SPI_IOC_MESSAGE(1), &tr) < 0)
        return BMS_ERR_IO;

    return bms_pb7170_decode_read(tx, rx, len, out, count);
}

static int hw_afe_write(void *ctx, uint32_t pack, uint8_t addr, uint16_t value)
{
    bms_hw *hw = ctx;
    uint8_t tx[4];
    uint8_t rx[4];
    size_t len = 0;

    if (!hw || hw->spi_fd < 0 || pack >= hw->pack_count)
        return BMS_ERR_ARG;
    bms_pb7170_prepare_write(addr, value, tx, &len);
    memset(rx, 0, sizeof(rx));

    struct spi_ioc_transfer tr;
    memset(&tr, 0, sizeof(tr));
    tr.tx_buf = (unsigned long)tx;
    tr.rx_buf = (unsigned long)rx;
    tr.len = (uint32_t)len;
    tr.speed_hz = hw->speed_hz;
    tr.bits_per_word = 8;
    tr.delay_usecs = 0;
    tr.cs_change = 0;

    return ioctl(hw->spi_fd, SPI_IOC_MESSAGE(1), &tr) < 0 ? BMS_ERR_IO : BMS_OK;
}

int bms_hw_open(bms_hw **out, const bms_global_config *global,
                const bms_pack_config *packs, uint32_t pack_count, char *err,
                size_t err_len)
{
    if (!out || !global || !packs || pack_count == 0)
        return BMS_ERR_ARG;
    *out = NULL;

#if !BMS_WITH_GPIO
    (void)packs;
    (void)pack_count;
    if (err && err_len)
        snprintf(err, err_len,
                 "Hardware-Modus nicht gebaut (BMS_WITH_GPIO=0). "
                 "Mit --simulate starten oder libgpiod installieren und "
                 "mit MODE=target bauen.");
    return BMS_ERR_UNAVAILABLE;
#else
    bms_hw *hw = calloc(1, sizeof(*hw));
    if (!hw) {
        if (err && err_len)
            snprintf(err, err_len, "Speicher fuer Hardware-Kontext fehlt");
        return BMS_ERR_NOMEM;
    }
    hw->spi_fd = -1;
    hw->bus_fd = -1;
    hw->speed_hz = global->spi_speed_hz;
    hw->pack_count = pack_count;
    hw->cs_pin_count = global->cs_pin_count;
    memcpy(hw->cs_pins, global->cs_pins, sizeof(hw->cs_pins));
    bms_strlcpy(hw->iio_path, global->iio_path, sizeof(hw->iio_path));
    for (uint32_t i = 0; i < pack_count; i++)
        hw->afe_index[i] = packs[i].afe_index;

    hw->spi_fd = open(global->spi_device, O_RDWR | O_CLOEXEC);
    if (hw->spi_fd < 0) {
        if (err && err_len)
            snprintf(err, err_len, "SPI-Geraet '%s' nicht offenbar: %s",
                     global->spi_device, strerror(errno));
        goto fail;
    }
    uint8_t mode = (uint8_t)global->spi_mode;
    uint8_t bits = 8;
    uint32_t speed = global->spi_speed_hz;
    if (ioctl(hw->spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(hw->spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(hw->spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0) {
        if (err && err_len)
            snprintf(err, err_len, "SPI-Konfiguration fehlgeschlagen: %s",
                     strerror(errno));
        goto fail;
    }

    if (hw->cs_pin_count > 0) {
        hw->chip = gpiod_chip_open(global->gpio_chip);
        if (!hw->chip) {
            if (err && err_len)
                snprintf(err, err_len, "GPIO-Chip '%s' nicht offenbar",
                         global->gpio_chip);
            goto fail;
        }
        struct gpiod_line_settings *settings = gpiod_line_settings_new();
        struct gpiod_line_config *lconfig = gpiod_line_config_new();
        struct gpiod_request_config *rconfig = gpiod_request_config_new();
        if (!settings || !lconfig || !rconfig) {
            gpiod_line_settings_free(settings);
            gpiod_line_config_free(lconfig);
            gpiod_request_config_free(rconfig);
            if (err && err_len)
                snprintf(err, err_len, "GPIO-Konfiguration fehlgeschlagen");
            goto fail;
        }
        gpiod_line_settings_set_direction(settings,
                                          GPIOD_LINE_DIRECTION_OUTPUT);
        for (uint32_t i = 0; i < hw->cs_pin_count; i++) {
            if (gpiod_line_config_add_line_settings(lconfig, &hw->cs_pins[i], 1,
                                                    settings) != 0) {
                if (err && err_len)
                    snprintf(err, err_len, "CS-GPIO %u nicht konfigurierbar",
                             hw->cs_pins[i]);
                gpiod_line_settings_free(settings);
                gpiod_line_config_free(lconfig);
                gpiod_request_config_free(rconfig);
                goto fail;
            }
        }
        gpiod_request_config_set_consumer(rconfig, "bmsd");
        hw->request = gpiod_chip_request_lines(hw->chip, rconfig, lconfig);
        gpiod_line_settings_free(settings);
        gpiod_line_config_free(lconfig);
        gpiod_request_config_free(rconfig);
        if (!hw->request) {
            if (err && err_len)
                snprintf(err, err_len, "CS-GPIO-Leitungen nicht reservierbar");
            goto fail;
        }
    }

    /* ALERT-Leitungen: Open-Collector gegen 3,3 V (Optokoppler auf der
     * Slave-Platine), also aktiv low. Der interne Pull-up haelt die Leitung
     * bei fehlender Verbindung auf "kein Alarm". */
    if (global->alert_pin_count > 0) {
        hw->alert_pin_count = global->alert_pin_count;
        memcpy(hw->alert_pins, global->alert_pins, sizeof(hw->alert_pins));
        hw->alert_chip = gpiod_chip_open(global->alert_chip);
        if (!hw->alert_chip) {
            if (err && err_len)
                snprintf(err, err_len, "GPIO-Chip '%s' fuer ALERT nicht "
                         "offenbar", global->alert_chip);
            goto fail;
        }
        struct gpiod_line_settings *settings = gpiod_line_settings_new();
        struct gpiod_line_config *lconfig = gpiod_line_config_new();
        struct gpiod_request_config *rconfig = gpiod_request_config_new();
        if (!settings || !lconfig || !rconfig) {
            gpiod_line_settings_free(settings);
            gpiod_line_config_free(lconfig);
            gpiod_request_config_free(rconfig);
            if (err && err_len)
                snprintf(err, err_len, "ALERT-GPIO-Konfiguration "
                         "fehlgeschlagen");
            goto fail;
        }
        gpiod_line_settings_set_direction(settings,
                                          GPIOD_LINE_DIRECTION_INPUT);
        gpiod_line_settings_set_bias(settings, GPIOD_LINE_BIAS_PULL_UP);
        for (uint32_t i = 0; i < hw->alert_pin_count; i++) {
            if (gpiod_line_config_add_line_settings(lconfig,
                                                    &hw->alert_pins[i], 1,
                                                    settings) != 0) {
                if (err && err_len)
                    snprintf(err, err_len, "ALERT-GPIO %u nicht "
                             "konfigurierbar", hw->alert_pins[i]);
                gpiod_line_settings_free(settings);
                gpiod_line_config_free(lconfig);
                gpiod_request_config_free(rconfig);
                goto fail;
            }
        }
        gpiod_request_config_set_consumer(rconfig, "bmsd-alert");
        hw->alert_request =
            gpiod_chip_request_lines(hw->alert_chip, rconfig, lconfig);
        gpiod_line_settings_free(settings);
        gpiod_line_config_free(lconfig);
        gpiod_request_config_free(rconfig);
        if (!hw->alert_request) {
            if (err && err_len)
                snprintf(err, err_len, "ALERT-GPIO-Leitungen nicht "
                         "reservierbar");
            goto fail;
        }
    }

    hw->bus_fd = open(global->iio_path, O_RDONLY | O_CLOEXEC);
    if (hw->bus_fd < 0)
        BMS_LOGW("Busspannungs-ADC '%s' nicht offenbar: %s - "
                 "Vorladung bleibt gesperrt",
                 global->iio_path, strerror(errno));

    *out = hw;
    return BMS_OK;

fail:
    bms_hw_close(hw);
    return BMS_ERR_IO;
#endif
}

void bms_hw_close(bms_hw *hw)
{
    if (!hw)
        return;
    if (hw->spi_fd >= 0)
        close(hw->spi_fd);
    if (hw->bus_fd >= 0)
        close(hw->bus_fd);
#if BMS_WITH_GPIO
    if (hw->request)
        gpiod_line_request_release(hw->request);
    if (hw->chip)
        gpiod_chip_close(hw->chip);
    if (hw->alert_request)
        gpiod_line_request_release(hw->alert_request);
    if (hw->alert_chip)
        gpiod_chip_close(hw->alert_chip);
#endif
    free(hw);
}

void bms_hw_transport(bms_hw *hw, bms_afe_transport *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->ctx = hw;
    out->select = hw_select;
    out->read = hw_afe_read;
    out->write = hw_afe_write;
}

int bms_hw_alert_lines(bms_hw *hw, uint32_t *mask)
{
    if (!hw || !mask)
        return BMS_ERR_ARG;
    *mask = 0;
    if (hw->alert_pin_count == 0)
        return BMS_OK;
#if BMS_WITH_GPIO
    if (!hw->alert_request)
        return BMS_ERR_UNAVAILABLE;
    enum gpiod_line_value values[BMS_MAX_PACKS];
    if (gpiod_line_request_get_values(hw->alert_request, values) != 0)
        return BMS_ERR_IO;
    for (uint32_t i = 0; i < hw->alert_pin_count; i++)
        if (values[i] == GPIOD_LINE_VALUE_INACTIVE)
            *mask |= 1u << i;
    return BMS_OK;
#else
    (void)0;
    return BMS_ERR_UNAVAILABLE;
#endif
}

int bms_hw_bus_voltage(bms_hw *hw, const bms_global_config *global,
                       float *voltage)
{
    char buffer[32];
    if (!hw || !global || !voltage)
        return BMS_ERR_ARG;
    if (hw->bus_fd < 0) {
        hw->bus_fd = open(hw->iio_path, O_RDONLY | O_CLOEXEC);
        if (hw->bus_fd < 0)
            return BMS_ERR_UNAVAILABLE;
    }

    ssize_t n = pread(hw->bus_fd, buffer, sizeof(buffer) - 1, 0);
    if (n <= 0) {
        /* Kernel-Zugriff fehlgeschlagen: Der Daemon schaltet notab und beendet
         * sich, ein erneutes Oeffnen gibt es nur, wenn die Datei beim Start
         * fehlte (dann ist bus_fd < 0, siehe oben). */
        return BMS_ERR_IO;
    }
    buffer[n] = '\0';
    char *end = NULL;
    long raw = strtol(buffer, &end, 10);
    /* Das IIO-Attribut endet mit einem Zeilenumbruch; alles andere nach der
     * Zahl ist ein Formatfehler. */
    if (end == buffer || (*end != '\0' && *end != '\n' && *end != '\r'))
        return BMS_ERR_FORMAT;

    float value = (float)raw * global->bus_voltage_gain +
                  global->bus_voltage_offset;
    if (!bms_float_valid(value, global->bus_voltage_min,
                         global->bus_voltage_max))
        return BMS_ERR_RANGE;
    *voltage = value;
    return BMS_OK;
}
