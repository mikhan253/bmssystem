#include "bms/sim.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bms/log.h"
#include "bms/util.h"

#if BMS_WITH_SIM

#define SIM_PRE_RESISTANCE_OHM 50.0f
#define SIM_BUS_CAP_FARAD 4700e-6f
#define SIM_BUS_BLEED_TAU_S 2.0f
#define SIM_BUS_WIRE_OHM 0.5e-3f
#define SIM_AMBIENT_C 22.0f

/* Startzustand: fast voll, damit der Balancer (Start bei 3,45 V) im
 * Simulator überhaupt anspringen kann. */
#define SIM_INITIAL_SOC 99.0f
#define SIM_INITIAL_SOC_SPREAD 0.6f
/* Fertigungs-/Leitungstoleranzen der Strings: sorgen für ungleiche Ströme. */
#define SIM_RESISTANCE_SPREAD 0.12f
/* Nachbildung der CV-Phase: die letzte Zelle vor Vollladung liegt über der
 * Ruhe-OCV-Kennlinie (sonst bliebe sie bei 3,40 V gedeckelt und die
 * 3,45-V-Balancing-Schwelle wäre nie erreichbar). */
#define SIM_FULL_LIFT_START_SOC 99.0f
#define SIM_FULL_LIFT_PER_SOC 0.07f
#define SIM_FULL_LIFT_MAX 0.07f
#define SIM_BALANCE_SOC_STEP 0.0003f
#define SIM_NOISE_SIGMA 1.6f

/* Fehlerbild "mux": ab diesem Simulationsschritt scheitert die Umschaltung
 * auf den zweiten String (Mux-Ausfall im laufenden Betrieb). */
#define SIM_MUX_FAULT_STEP 64u

typedef struct {
    float soc[BMS_CELLS_PER_PACK];
    float v_rc[BMS_CELLS_PER_PACK];
    float cell_voltage[BMS_CELLS_PER_PACK];
    float temperature[BMS_NTC_PER_PACK];
    float die_temperature;
    float current;
    float pack_voltage;
    uint32_t mos;
    uint16_t balance_mask;
    uint16_t balance_timer;
    uint16_t regs[256];
    float resistance_scale; /* Toleranz des String-Innenwiderstands */
} sim_pack;

struct bms_sim {
    bms_global_config global;
    bms_pack_config cfg[BMS_MAX_PACKS];
    uint32_t pack_count;
    uint32_t seed;
    uint32_t rng_state;
    float load_noise;
    float solar_noise;
    uint64_t step;
    uint32_t sch_cnt;     /* STATUS_MISC[14:10], 62,5-ms-Basisframe */
    float sch_accum_s;    /* Restzeit bis zum naechsten Basisframe */
    float bus_voltage;
    float load_current;
    int profile;
    bms_sim_fault fault;
    uint32_t selected; /* zuletzt ueber den CS-Mux gewaehlter String */
    sim_pack packs[BMS_MAX_PACKS];
};

static uint32_t rng_next(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static float rng_unit(uint32_t *state)
{
    return (float)(rng_next(state) & 0xFFFFFFu) / (float)0x1000000u;
}

static double eval_poly(const double *poly, size_t len, double x)
{
    double result = poly[0];
    for (size_t i = 1; i < len; i++)
        result = result * x + poly[i];
    return result;
}

static uint16_t temperature_to_aux_raw(const bms_pack_config *cfg, float temp)
{
    double target = (double)temp;
    double f_lo = eval_poly(cfg->ntc_polynomial, BMS_NTC_POLY_SIZE, 0.0);
    double f_hi = eval_poly(cfg->ntc_polynomial, BMS_NTC_POLY_SIZE, 65535.0);
    double lo_bound = fmin(f_lo, f_hi);
    double hi_bound = fmax(f_lo, f_hi);

    if (!isfinite(f_lo) || !isfinite(f_hi) || target < lo_bound ||
        target > hi_bound)
        return 0;

    int rising = f_hi > f_lo;
    double lo = 0.0;
    double hi = 65535.0;
    for (int i = 0; i < 48; i++) {
        double mid = (lo + hi) * 0.5;
        double value = eval_poly(cfg->ntc_polynomial, BMS_NTC_POLY_SIZE, mid);
        if ((value < target) == rising)
            lo = mid;
        else
            hi = mid;
    }
    return (uint16_t)((lo + hi) * 0.5);
}

static float cell_ocv(const bms_pack_config *cfg, float soc)
{
    return bms_interpolate(cfg->soc_ocv_soc, cfg->soc_ocv_voltage,
                           BMS_SOC_TABLE_SIZE, soc);
}

/* CV-Phase: nahe Vollladung hält das Ladegerät die Zellen oberhalb der
 * Ruhe-OCV-Kennlinie. Ohne diesen Knick bliebe die Zellspannung bei 3,40 V
 * gedeckelt und die Balancing-Schwelle (3,45 V) nie erreichbar. */
static float full_charge_lift(float soc)
{
    if (soc <= SIM_FULL_LIFT_START_SOC)
        return 0.0f;
    float lift = (soc - SIM_FULL_LIFT_START_SOC) * SIM_FULL_LIFT_PER_SOC;
    return lift > SIM_FULL_LIFT_MAX ? SIM_FULL_LIFT_MAX : lift;
}

static float simulated_cell_ocv(const bms_sim *sim, uint32_t p, unsigned i)
{
    float soc = sim->packs[p].soc[i];
    return cell_ocv(&sim->cfg[p], soc) + full_charge_lift(soc);
}

static float simulated_pack_ocv(const bms_sim *sim, uint32_t p)
{
    float sum = 0.0f;
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        sum += simulated_cell_ocv(sim, p, i);
    return sum;
}

static float pack_resistance(const bms_sim *sim, uint32_t p)
{
    return (float)BMS_CELLS_PER_PACK * sim->cfg[p].nominal_resistance_ohm *
           sim->packs[p].resistance_scale;
}

/* Träger Stromfluss möglich? (Richtungslogik wie im echten BMS-Pack) */
static int pack_carries_current(const sim_pack *sp, int charging,
                                int discharging)
{
    if (charging)
        return (sp->mos & BMS_MOS_CHG) != 0;
    if (discharging)
        return (sp->mos & BMS_MOS_DSG) != 0;
    return (sp->mos & (BMS_MOS_DSG | BMS_MOS_CHG)) != 0;
}

/* Mittelwertarmes Rauschen (AR(1)): macht das Lastprofil unstetig. */
static float noise_next(bms_sim *sim, float *state)
{
    float u = rng_unit(&sim->rng_state) - 0.5f;
    *state += u * SIM_NOISE_SIGMA - *state * 0.02f;
    return *state;
}

static uint16_t sat_u16(float v)
{
    if (!isfinite(v) || v <= 0.0f)
        return 0;
    if (v >= 65535.0f)
        return 65535;
    return (uint16_t)v;
}

/* Loest das Widerstandsnetzwerk aus Zellabgriffen und Balancern. Knoten k
 * (0..n) ist der AFE-seitige Abgriff, R_k verbindet ihn mit der Zelle; der
 * Balancer von Zelle i liegt zwischen Knoten i und i+1. Dadurch wirkt der
 * Balancerstrom auch auf die Nachbarzellen. */
static void simulate_balancing_drop(const bms_sim *sim, uint32_t p,
                                    const float *true_cells, float *measured)
{
    const bms_pack_config *cfg = &sim->cfg[p];
    const sim_pack *sp = &sim->packs[p];
    uint32_t n = cfg->cell_count;
    if (n < 1 || n > BMS_CELLS_PER_PACK)
        n = BMS_CELLS_PER_PACK;

    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        measured[i] = true_cells[i];

    float rbal = cfg->balancer_resistance_ohm;
    uint32_t active = sp->balance_timer > 0 ? sp->balance_mask : 0u;
    if (rbal <= 0.0f || active == 0u)
        return;

    float lower[BMS_CELL_NODES] = {0};
    float diag[BMS_CELL_NODES] = {0};
    float upper[BMS_CELL_NODES] = {0};
    float rhs[BMS_CELL_NODES] = {0};
    float cprime[BMS_CELL_NODES] = {0};
    float dprime[BMS_CELL_NODES] = {0};
    float node[BMS_CELL_NODES] = {0};

    float v[BMS_CELL_NODES];
    v[0] = 0.0f;
    for (uint32_t k = 1; k <= n; k++)
        v[k] = v[k - 1] + true_cells[k - 1];

    float inv_rbal = 1.0f / rbal;
    for (uint32_t k = 0; k <= n; k++) {
        float r = cfg->balancer_line_resistance_ohm[k];
        if (!(r > 0.0f))
            r = 1e-3f; /* 0 Ohm: Abgriff liegt praktisch direkt an der Zelle */
        float inv_r = 1.0f / r;
        diag[k] = inv_r;
        if (k >= 1 && (active & (1u << (k - 1)))) {
            diag[k] += inv_rbal;
            lower[k] = -inv_rbal;
        }
        if (k < n && (active & (1u << k))) {
            diag[k] += inv_rbal;
            upper[k] = -inv_rbal;
        }
        rhs[k] = v[k] * inv_r;
    }

    /* Thomas-Algorithmus (tridiagonales System). */
    cprime[0] = upper[0] / diag[0];
    dprime[0] = rhs[0] / diag[0];
    for (uint32_t k = 1; k <= n; k++) {
        float m = diag[k] - lower[k] * cprime[k - 1];
        cprime[k] = upper[k] / m;
        dprime[k] = (rhs[k] - lower[k] * dprime[k - 1]) / m;
    }
    node[n] = dprime[n];
    for (int k = (int)n - 1; k >= 0; k--)
        node[k] = dprime[k] - cprime[k] * node[k + 1];

    for (uint32_t i = 0; i < n; i++)
        measured[i] = node[i + 1] - node[i];
}

static void update_measurement_registers(bms_sim *sim, uint32_t p)
{
    sim_pack *sp = &sim->packs[p];
    const bms_pack_config *cfg = &sim->cfg[p];

    float cc_raw = sp->current / cfg->cadc_current_factor_a;
    if (cc_raw > 32767.0f)
        cc_raw = 32767.0f;
    if (cc_raw < -32768.0f)
        cc_raw = -32768.0f;
    sp->regs[PB7170_REG_CC0] = (uint16_t)(int16_t)lrintf(cc_raw);
    sp->regs[PB7170_REG_VBLK] = sat_u16(sp->pack_voltage / 2.5e-3f);

    float true_cells[BMS_CELLS_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
        float v = sp->cell_voltage[i];
        if (sim->fault == BMS_SIM_FAULT_CELL_UV && p == 0 && i == 0)
            v = 2.35f;
        if (sim->fault == BMS_SIM_FAULT_CELL_OV && p == 0 && i == 0)
            v = 3.80f;
        true_cells[i] = v;
    }

    float measured[BMS_CELLS_PER_PACK];
    simulate_balancing_drop(sim, p, true_cells, measured);

    float sum_v = 0.0f;
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
        sp->regs[PB7170_REG_CELL1 + i] = sat_u16(measured[i] / 100e-6f);
        sum_v += measured[i];
    }
    sp->regs[PB7170_REG_SUM] = sat_u16(sum_v / 1.6e-3f);

    for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++) {
        float t = sp->temperature[i];
        if (sim->fault == BMS_SIM_FAULT_OVERTEMP && p == 0)
            t = 72.0f;
        sp->regs[PB7170_REG_AUXIN1 + i] =
            temperature_to_aux_raw(cfg, t);
    }

    float die = sp->die_temperature;
    if (sim->fault == BMS_SIM_FAULT_OVERTEMP && p == 0)
        die = 90.0f;
    float temp_raw = 25437.0f - (die + 64.5f) * 59.17f;
    sp->regs[PB7170_REG_TEMP] = sat_u16(temp_raw);

    float fast = fabsf(sp->current) / cfg->vadc_current_factor_a;
    if (fast > 32767.0f)
        fast = 32767.0f;
    uint16_t fast_raw = (uint16_t)lrintf(fast) & 0x7FFFu;
    if (sp->current > 0.0f)
        fast_raw |= 0x8000u;
    sp->regs[PB7170_REG_CURRENT] = fast_raw;

    /* Status- und Alarmregister. */
    uint16_t misc = 0x0001u; /* Load connected (nur Anzeige) */
    if (sp->current > 0.5f)
        misc |= (1u << 2); /* CD = 1: laden */
    else if (sp->current < -0.5f)
        misc |= (0u << 2);
    else
        misc |= (3u << 2);
    misc |= (uint16_t)((sim->sch_cnt & 0x1Fu) << 10);
    sp->regs[PB7170_REG_STATUS_MISC] = misc;

    uint16_t flags = 0;
    uint16_t state = 0;
    uint16_t ovcell = 0;
    uint16_t uvcell = 0;
    if (sim->fault == BMS_SIM_FAULT_OVERTEMP && p == 0) {
        flags |= (1u << 13) | (1u << 22); /* THERM_SD, TDIE_HI */
        state |= (1u << 22);
    }
    if (sim->fault == BMS_SIM_FAULT_CELL_UV && p == 0) {
        flags |= (1u << 10) | (1u << 24); /* CELL_UV, PACK_UV */
        state |= (1u << 3) | (1u << 25);
        uvcell = 0x0001;
    }
    if (sim->fault == BMS_SIM_FAULT_CELL_OV && p == 0) {
        flags |= (1u << 11) | (1u << 25);
        state |= (1u << 4) | (1u << 26);
        ovcell = 0x0001;
    }
    sp->regs[PB7170_REG_ALRT_FLG0] = flags;
    sp->regs[PB7170_REG_ALRT_FLG1] = 0;
    sp->regs[PB7170_REG_ALRT_STAT0] = state;
    sp->regs[PB7170_REG_ALRT_STAT1] = 0;
    sp->regs[PB7170_REG_ALRT_OVCELL] = ovcell;
    sp->regs[PB7170_REG_ALRT_UVCELL] = uvcell;
    sp->regs[PB7170_REG_BLSW_STAT] =
        sp->balance_timer ? sp->balance_mask : 0;
}

static float diag_cell_offset(const bms_sim *sim, uint32_t p, uint8_t addr)
{
    if (p != 0)
        return 0.0f;
    /* AN2022-02: Ein gebrochener Abgriff C4 (0-basiert 3) hebt die
     * Pull-up-Messung von Zelle 4 und die Pull-down-Messung von Zelle 5 um
     * je 800 mV (8000 LSB zu 100 uV) an. DATA[3] wird dadurch stark
     * negativ, DATA[4] stark positiv - genau das erwartete Muster. */
    if (sim->fault == BMS_SIM_FAULT_WIREBREAK) {
        uint16_t mode = sim->packs[p].regs[0x50];
        if (mode == 0xFFFFu && addr == (PB7170_REG_CELL1 + 3))
            return 8000.0f;
        if (mode == 0x0000u && sim->packs[p].regs[0x51] == 0xFFFFu &&
            addr == (PB7170_REG_CELL1 + 4))
            return 8000.0f;
        return 0.0f;
    }
    /* Oberster Abgriff: SUM liegt 200 mV unter VBLK (125 LSB zu 1,6 mV). */
    if (sim->fault == BMS_SIM_FAULT_WIREBREAK_TOP && addr == PB7170_REG_SUM)
        return -125.0f;
    return 0.0f;
}

static int sim_select(void *ctx, uint32_t pack)
{
    bms_sim *sim = ctx;
    if (!sim || pack >= sim->pack_count)
        return BMS_ERR_ARG;
    /* Fehlerbild "mux": Der CS-Multiplexer faellt im laufenden Betrieb aus,
     * die Umschaltung auf den zweiten String scheitert ab
     * SIM_MUX_FAULT_STEP Schritten. Dann bleibt der zuletzt gewaehlte String
     * aktiv - genau wie in der Hardware. Lesen und Schreiben fuer den
     * falschen String landen damit beim vorherigen AFE, was der Daemon
     * erkennen muss. */
    if (sim->fault == BMS_SIM_FAULT_MUX && pack == 1 &&
        sim->step > SIM_MUX_FAULT_STEP)
        return BMS_ERR_IO;
    sim->selected = pack;
    return BMS_OK;
}

static int sim_read(void *ctx, uint32_t pack, uint8_t addr, uint16_t *out,
                    uint8_t count)
{
    bms_sim *sim = ctx;
    if (!sim || !out || pack >= sim->pack_count)
        return BMS_ERR_ARG;
    if (sim->fault == BMS_SIM_FAULT_COMM)
        return BMS_ERR_IO;
    if ((unsigned)addr + count > 256u)
        return BMS_ERR_RANGE;

    /* Zugriff geht auf den ueber den CS-Mux gewaehlten String, nicht auf den
     * angefragten: so verhaelt sich die Simulation wie die echte Hardware. */
    for (uint8_t i = 0; i < count; i++) {
        uint8_t a = (uint8_t)(addr + i);
        float value = (float)sim->packs[sim->selected].regs[a];
        value += diag_cell_offset(sim, sim->selected, a);
        out[i] = value < 0.0f ? 0u : sat_u16(value);
    }
    return BMS_OK;
}

static int sim_write(void *ctx, uint32_t pack, uint8_t addr, uint16_t value)
{
    bms_sim *sim = ctx;
    if (!sim || pack >= sim->pack_count)
        return BMS_ERR_ARG;
    sim_pack *sp = &sim->packs[sim->selected];

    switch (addr) {
    case PB7170_REG_MOS_TRIG:
        sp->mos = value & 0x7u;
        break;
    case PB7170_REG_BLSWEN:
        sp->balance_mask = value;
        break;
    case PB7170_REG_BLSW_CMD:
        sp->balance_timer = value;
        break;
    default:
        /* Konfigurations- und sonstige Register nur speichern. Die
         * Mess- und Alarmregister werden bei jedem Simulationsschritt aus
         * dem Modell neu erzeugt. */
        sp->regs[addr] = value;
        break;
    }
    return BMS_OK;
}

bms_sim *bms_sim_create(const bms_global_config *global,
                        const bms_pack_config *packs, uint32_t pack_count,
                        uint32_t seed, char *err, size_t err_len)
{
    if (!global || !packs || pack_count == 0 || pack_count > BMS_MAX_PACKS) {
        if (err && err_len)
            snprintf(err, err_len, "ungueltige Simulationsparameter");
        return NULL;
    }

    bms_sim *sim = calloc(1, sizeof(*sim));
    if (!sim) {
        if (err && err_len)
            snprintf(err, err_len, "Speicher fuer Simulation fehlt");
        return NULL;
    }
    sim->global = *global;
    memcpy(sim->cfg, packs, pack_count * sizeof(packs[0]));
    sim->pack_count = pack_count;
    sim->seed = seed ? seed : 0x12345678u;
    sim->rng_state = sim->seed ^ 0x9E3779B9u;
    sim->load_current = 30.0f;
    sim->profile = 0;
    sim->fault = BMS_SIM_FAULT_NONE;

    uint32_t rng = sim->seed;
    /* Gemeinsames Zellmuster für alle Strings: parallele Strings sind
     * elektrisch sehr ähnlich, sonst würden schon kleine OCV-Unterschiede
     * große Ausgleichsströme treiben. */
    float pattern[BMS_CELLS_PER_PACK];
    for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
        pattern[i] = (rng_unit(&rng) - 0.5f) * 2.0f * SIM_INITIAL_SOC_SPREAD;

    for (uint32_t p = 0; p < pack_count; p++) {
        sim_pack *sp = &sim->packs[p];
        sp->resistance_scale = 1.0f - SIM_RESISTANCE_SPREAD +
                               rng_unit(&rng) * 2.0f * SIM_RESISTANCE_SPREAD;
        for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
            sp->soc[i] = bms_clampf(SIM_INITIAL_SOC + pattern[i], 0.0f, 100.0f);
            sp->v_rc[i] = 0.0f;
        }
        for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++)
            sp->temperature[i] = SIM_AMBIENT_C + 0.4f * (float)i +
                                 0.5f * (float)p;
        sp->die_temperature = 32.0f;
        sp->regs[PB7170_REG_TOP_STATUS] = PB7170_TOP_STATUS_POWERUP;
        sp->regs[PB7170_REG_LOCK_USER] = 0;
        /* Eine Zelle auf Vollladung: dort startet das Balancing. */
        sp->soc[5] = bms_clampf(sp->soc[5] + 1.5f, 0.0f, 100.0f);
        sp->soc[11] = bms_clampf(sp->soc[11] - 1.5f, 0.0f, 100.0f);
        for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
            sp->cell_voltage[i] = simulated_cell_ocv(sim, p, i);
        sp->pack_voltage = bms_sum_array(sp->cell_voltage, BMS_CELLS_PER_PACK);
    }

    sim->bus_voltage = sim->packs[0].pack_voltage;
    for (uint32_t p = 0; p < pack_count; p++)
        update_measurement_registers(sim, p);
    return sim;
}

void bms_sim_destroy(bms_sim *sim)
{
    free(sim);
}

int bms_sim_transport(bms_sim *sim, bms_afe_transport *out)
{
    if (!sim || !out)
        return BMS_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->ctx = sim;
    out->select = sim_select;
    out->read = sim_read;
    out->write = sim_write;
    return BMS_OK;
}

float bms_sim_bus(const bms_sim *sim)
{
    return sim ? sim->bus_voltage : 0.0f;
}

float bms_sim_true_soc(const bms_sim *sim, uint32_t pack)
{
    if (!sim || pack >= sim->pack_count)
        return 0.0f;
    return bms_avg_array(sim->packs[pack].soc, BMS_CELLS_PER_PACK);
}

float bms_sim_pack_voltage(const bms_sim *sim, uint32_t pack)
{
    if (!sim || pack >= sim->pack_count)
        return 0.0f;
    return sim->packs[pack].pack_voltage;
}

float bms_sim_pack_current(const bms_sim *sim, uint32_t pack)
{
    if (!sim || pack >= sim->pack_count)
        return 0.0f;
    return sim->packs[pack].current;
}

void bms_sim_set_profile(bms_sim *sim, int enabled)
{
    if (sim)
        sim->profile = enabled ? 1 : 0;
}

void bms_sim_set_load(bms_sim *sim, float amps)
{
    if (sim)
        sim->load_current = amps;
}

void bms_sim_set_fault(bms_sim *sim, bms_sim_fault fault)
{
    if (sim)
        sim->fault = fault;
}

int bms_sim_bus_voltage(bms_sim *sim, float *voltage)
{
    if (!sim || !voltage)
        return BMS_ERR_ARG;
    if (sim->fault == BMS_SIM_FAULT_BUS_INVALID)
        return BMS_ERR_UNAVAILABLE;
    if (!bms_float_valid(sim->bus_voltage, sim->global.bus_voltage_min,
                         sim->global.bus_voltage_max))
        return BMS_ERR_RANGE;
    *voltage = sim->bus_voltage;
    return BMS_OK;
}

void bms_sim_step(bms_sim *sim, float dt_s)
{
    if (!sim || dt_s <= 0.0f || dt_s > 10.0f)
        return;

    sim->step++;
    float t = (float)sim->step * dt_s;

    /* SCH_CNT zaehlt 62,5-ms-Basisframes, unabhaengig von der Zykluszeit. */
    sim->sch_accum_s += dt_s;
    while (sim->sch_accum_s >= 0.0625f) {
        sim->sch_accum_s -= 0.0625f;
        sim->sch_cnt = (sim->sch_cnt + 1u) & 0x1Fu;
    }

    /* Last- und PV-Profil mit Rauschen: der Summenstrom schwankt und
     * wechselt regelmäßig das Vorzeichen. */
    float load = sim->load_current;
    float solar = 0.0f;
    if (sim->profile) {
        load = sim->load_current + 16.0f * sinf(t / 8.0f) +
               6.0f * sinf(t / 2.9f + 0.7f) +
               noise_next(sim, &sim->load_noise);
        solar = sim->load_current + 15.0f * sinf(t / 13.0f + 1.9f) +
                5.0f * sinf(t / 4.3f + 2.4f) +
                noise_next(sim, &sim->solar_noise);
        if (load < 0.0f)
            load = 0.0f;
        if (solar < 0.0f)
            solar = 0.0f;
    }
    float net = load - solar; /* positiv = entladen */

    uint32_t connected = 0;
    uint32_t precharging = 0;
    int charging = net < -0.05f;
    int discharging = net > 0.05f;
    for (uint32_t p = 0; p < sim->pack_count; p++) {
        sim_pack *sp = &sim->packs[p];
        if (pack_carries_current(sp, charging, discharging))
            connected++;
        else if (sp->mos & BMS_MOS_PRE)
            precharging++;
    }

    float tau = SIM_PRE_RESISTANCE_OHM * SIM_BUS_CAP_FARAD;

    if (connected > 0) {
        /* Parallele Strings: gemeinsame Busspannung, Stromverteilung nach
         * Innenwiderstand und Leerlaufspannung. Dadurch fließt in jedem
         * String ein anderer Strom (Toleranzen, leicht abweichende OCV). */
        float sum_g = 0.0f;
        float sum_g_ocv = 0.0f;
        for (uint32_t p = 0; p < sim->pack_count; p++) {
            sim_pack *sp = &sim->packs[p];
            if (!pack_carries_current(sp, charging, discharging))
                continue;
            float g = 1.0f / pack_resistance(sim, p);
            sum_g += g;
            sum_g_ocv += g * simulated_pack_ocv(sim, p);
        }
        float bus_src = (sum_g_ocv - net) / sum_g;
        if (bus_src < 0.0f)
            bus_src = 0.0f;
        /* Gemessene Busspannung inkl. Leitungswiderstand; die Ströme werden
         * aus der inneren Busspannung bestimmt, damit die Summe exakt passt. */
        sim->bus_voltage = bus_src - net * SIM_BUS_WIRE_OHM;
        if (sim->bus_voltage < 0.0f)
            sim->bus_voltage = 0.0f;

        for (uint32_t p = 0; p < sim->pack_count; p++) {
            sim_pack *sp = &sim->packs[p];
            float r_cell = sim->cfg[p].nominal_resistance_ohm *
                           sp->resistance_scale;
            if (!pack_carries_current(sp, charging, discharging)) {
                sp->current = 0.0f;
                if ((sp->mos & BMS_MOS_PRE) && bus_src > 0.1f)
                    sp->current = (bus_src - sp->pack_voltage) /
                                  SIM_PRE_RESISTANCE_OHM;
                for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
                    sp->cell_voltage[i] = simulated_cell_ocv(sim, p, i);
                sp->pack_voltage =
                    bms_sum_array(sp->cell_voltage, BMS_CELLS_PER_PACK);
                continue;
            }
            sp->current =
                (bus_src - simulated_pack_ocv(sim, p)) / pack_resistance(sim, p);
            float v = 0.0f;
            for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
                float r_rc = r_cell * 0.15f;
                float tau_rc = 30.0f;
                sp->v_rc[i] += (sp->current * r_rc - sp->v_rc[i]) *
                               dt_s / tau_rc;
                sp->cell_voltage[i] = simulated_cell_ocv(sim, p, i) +
                                      sp->current * r_cell + sp->v_rc[i];
                v += sp->cell_voltage[i];
            }
            sp->pack_voltage = v;
        }
    } else if (precharging > 0) {
        float target = 0.0f;
        for (uint32_t p = 0; p < sim->pack_count; p++) {
            sim_pack *sp = &sim->packs[p];
            if (sp->mos & BMS_MOS_PRE)
                target += sp->pack_voltage;
        }
        target /= (float)precharging;
        sim->bus_voltage +=
            (target - sim->bus_voltage) * (1.0f - expf(-dt_s / tau));
        for (uint32_t p = 0; p < sim->pack_count; p++) {
            sim_pack *sp = &sim->packs[p];
            if (sp->mos & BMS_MOS_PRE) {
                sp->current =
                    (sim->bus_voltage - sp->pack_voltage) / SIM_PRE_RESISTANCE_OHM;
                for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
                    sp->cell_voltage[i] = simulated_cell_ocv(sim, p, i) +
                        sp->current * sim->cfg[p].nominal_resistance_ohm *
                            sp->resistance_scale;
                sp->pack_voltage =
                    bms_sum_array(sp->cell_voltage, BMS_CELLS_PER_PACK);
            } else {
                sp->current = 0.0f;
            }
        }
    } else {
        sim->bus_voltage *= expf(-dt_s / SIM_BUS_BLEED_TAU_S);
        if (sim->bus_voltage < 0.01f)
            sim->bus_voltage = 0.0f;
        for (uint32_t p = 0; p < sim->pack_count; p++)
            sim->packs[p].current = 0.0f;
    }

    for (uint32_t p = 0; p < sim->pack_count; p++) {
        sim_pack *sp = &sim->packs[p];
        const bms_pack_config *cfg = &sim->cfg[p];
        float dt_h = dt_s / 3600.0f;
        for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++) {
            sp->soc[i] +=
                sp->current * dt_h / cfg->nominal_capacity_ah * 100.0f;
            sp->soc[i] = bms_clampf(sp->soc[i], 0.0f, 100.0f);
        }
        float heat = sp->current * sp->current * 1.5e-5f;
        for (unsigned i = 0; i < BMS_NTC_PER_PACK; i++) {
            float target = SIM_AMBIENT_C + 0.4f * (float)i + heat;
            sp->temperature[i] +=
                (target - sp->temperature[i]) * dt_s / 120.0f;
            sp->temperature[i] += 0.002f * sinf(t * 0.05f + (float)i);
        }
        sp->die_temperature +=
            ((35.0f + heat * 20.0f) - sp->die_temperature) * dt_s / 60.0f;
        if (sp->balance_timer > 0) {
            sp->balance_timer--;
            for (unsigned i = 0; i < BMS_CELLS_PER_PACK; i++)
                if (sp->balance_mask & (1u << i))
                    sp->soc[i] -= SIM_BALANCE_SOC_STEP;
        }
        update_measurement_registers(sim, p);
    }
}

#endif /* BMS_WITH_SIM */
