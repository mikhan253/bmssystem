#ifndef BMS_UTIL_H
#define BMS_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CRC-8, Polynom 0x07, MSB-first (identisch mit dem PB7170-SPI-CRC). */
uint8_t bms_crc8(const void *data, size_t len);

/* CRC-32 (IEEE 802.3, Polynom 0xEDB88320) für Konfigurationsdateien. */
uint32_t bms_crc32(const void *data, size_t len);

/* Monotone Zeit in Millisekunden (CLOCK_MONOTONIC). */
uint64_t bms_now_ms(void);

/* Wandzeit fuer Zeitstempel in Shared Memory und Logs. */
void bms_now_ts(uint32_t *sec, uint32_t *nsec);

void bms_sleep_ms(unsigned ms);

float bms_clampf(float value, float lo, float hi);
double bms_clampd(double value, double lo, double hi);
float bms_min_array(const float *values, size_t count);
float bms_max_array(const float *values, size_t count);
float bms_avg_array(const float *values, size_t count);
float bms_sum_array(const float *values, size_t count);

/**
 * Lineare Interpolation in einer Tabelle mit aufsteigendem x.
 * Liegt x außerhalb, wird der Randwert zurückgegeben.
 */
float bms_interpolate(const float *x, const float *y, size_t count, float value);

/* Prüft, ob die Tabelle streng monoton steigende x-Werte hat. */
int bms_table_is_rising(const float *values, size_t count);

/* Sichere String-Kopie, immer nullterminiert. Liefert strlen(src). */
size_t bms_strlcpy(char *dst, const char *src, size_t dst_size);

/* Schreibt eine Datei atomar (temp + fsync + rename + Verzeichnis-fsync). */
int bms_write_file_atomic(const char *path, const void *data, size_t size,
                          unsigned mode);

/* Liest eine komplette Datei in einen malloc-Puffer. */
int bms_read_file(const char *path, uint8_t **data, size_t *size);

/* Legt ein Verzeichnis inklusive aller Elternverzeichnisse an. */
int bms_mkdir_p(const char *path, unsigned mode);

/* Prüft, ob ein float endlich und im erlaubten Bereich liegt. */
int bms_float_valid(float value, float min, float max);

/* Dasselbe fuer double (SOC und Durchsatz werden inzwischen doppelt
 * praezise gefuehrt). */
int bms_double_valid(double value, double min, double max);

/* Setzt ein Bit-basiertes Feld als kommaseparierte Liste von Namen.
 * `name_fn` liefert den Namen zu einem Bitindex oder NULL. */
typedef const char *(*bms_bit_name_fn)(unsigned bit);
void bms_format_bits(uint32_t mask, bms_bit_name_fn name_fn, char *buf,
                     size_t len);

#ifdef __cplusplus
}
#endif

#endif /* BMS_UTIL_H */
