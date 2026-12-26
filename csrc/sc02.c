/* sc02.c -- see sc02.h.

   A float port of the chip model in tgeczy/ssi263-speech (src/csrc/ssi263.c, itself a line-by-line port of
   ssi263/chip.py), MIT, (c) Tamas Geczy.  What changed, and nothing else:

     - the reference's 194 parameters are frozen at its defaults (sc02_tables.h, generated from params.py);
       the branches those defaults switch off are gone, so this file is the default engine and only that;
     - the per-sample arithmetic is float; filter coefficients are computed once, in double, into tables
       (the tract's coefficients depend only on 4-bit codes, never on the clock: every resonance is a ratio to the
       filter clock fc, so a tone change retimes the tract and nothing else);
     - the host-rate FIR is streaming and symmetric, in a mirrored ring, so a call returns exactly n samples;
     - no malloc, no skip(), no state dump.

   Where the reference's behaviour is a modelled rule rather than something known about the silicon (the early A/R,
   the hard G, the closure timing), its own comments say so; they are marked "as reference" below. */
#include "sc02.h"

#include <math.h>
#include <string.h>

#include "sc02_tables.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum { F1, F2, F3, NAS, VA, FA, NFIELDS };

#define OS SC02_OVERSAMPLE
#define NTAPS SC02_FIR_TAPS
#define HALF (NTAPS / 2)
#define GN SC02_GLOTTAL_N
#define SC02_BASS_HZ 300.0f        /* sc02_set_bass: the shelf's corner */
#define SC02_BASS_MAKEUP 0.5f      /* and the fraction of the boost (in dB) taken off the whole, so peaks stay put */
#define PENDING_MAX 32     /* writes held for a stop's end (the reference allows 256; a phoneme needs <= 6) */
#define EDGE 1e-6f         /* the area sampler's "a fine sample is full" tolerance, in fine-sample periods */

typedef struct { float g, a1, a2; } coef_t;
typedef struct { float g, a1, a2, y1, y2, x1, x2; } sec_t;

/* ---- shared coefficient tables (built once; they do not depend on the instance) --------------------------- */
static coef_t T_f1[16], T_f2[16][16], T_f3[16];   /* the voice: bilinear sections; F2 by [NAS][code] */
static coef_t N_f2[16][16], N_f3[16];             /* the noise path: all-pole sections, same tuning */
static coef_t V_f4, V_f5, N_f4, N_f5;
static bool tables_ready;

static void make_coef(coef_t *k, double theta, double bw_ratio, int zeros)
{
    double r = exp(-M_PI * bw_ratio);
    double a1 = 2.0 * r * cos(theta), a2 = r * r;
    k->a1 = (float)a1;
    k->a2 = (float)a2;
    k->g = (float)((1.0 - a1 + a2) / (zeros ? 4.0 : 1.0));
}

/* as reference theta(): (2 sin(theta/2))^2 = K (C0 + sum of the code's bit weights), f = theta/(2 pi) * fc */
static double theta_of(int fi, int code)
{
    double sum = 0.0, cap, v, s;
    int i;
    for (i = 0; i < 4; i++)
        if ((code >> i) & 1)
            sum += sc02_f_w[fi * 4 + i];
    cap = sc02_f_C0[fi] + sum;
    v = sc02_f_K[fi] * cap;
    v = v < 0.0 ? 0.0 : v;
    s = sqrt(v) / 2.0;
    s = s < 0.999 ? s : 0.999;
    return 2.0 * asin(s);
}

static void build_tables(void)
{
    int code, nas;
    if (tables_ready)
        return;
    for (code = 0; code < 16; code++) {
        make_coef(&T_f1[code], theta_of(0, code), sc02_bw_ratio[0], 1);
        make_coef(&T_f3[code], theta_of(2, code), sc02_bw_ratio[2], 1);
        make_coef(&N_f3[code], theta_of(2, code), sc02_bw_ratio[2], 0);
        for (nas = 0; nas < 16; nas++) {
            double b2 = sc02_bw_ratio[1] * (1.0 + SC02_NAS_F2_BW_GAIN * nas);
            make_coef(&T_f2[nas][code], theta_of(1, code), b2, 1);
            make_coef(&N_f2[nas][code], theta_of(1, code), b2, 0);
        }
    }
    make_coef(&V_f4, 2 * M_PI * SC02_F4_RATIO, sc02_bw_ratio[3], 1);
    make_coef(&V_f5, 2 * M_PI * SC02_F5_RATIO, sc02_bw_ratio[4], 1);
    make_coef(&N_f4, 2 * M_PI * SC02_NOISE_PATH_F4_RATIO, sc02_noise_path_bw45[0], 0);
    make_coef(&N_f5, 2 * M_PI * SC02_NOISE_PATH_F5_RATIO, sc02_noise_path_bw45[1], 0);
    tables_ready = true;
}

/* ---- sections ---------------------------------------------------------------------------------------------- */
static inline void set_coef(sec_t *s, const coef_t *k) { s->g = k->g; s->a1 = k->a1; s->a2 = k->a2; }

/* bilinear (zeros at z = -1): the voice's */
static inline float step_bil(sec_t *s, float x)
{
    float y = s->g * (x + 2.0f * s->x1 + s->x2) + s->a1 * s->y1 - s->a2 * s->y2;
    s->x2 = s->x1;
    s->x1 = x;
    s->y2 = s->y1;
    s->y1 = y;
    return y;
}

/* all-pole: the noise path's */
static inline float step_pole(sec_t *s, float x)
{
    float y = s->g * x + s->a1 * s->y1 - s->a2 * s->y2;
    s->y2 = s->y1;
    s->y1 = y;
    return y;
}

/* ---- the chip ----------------------------------------------------------------------------------------------- */
typedef struct {
    /* bus side */
    int regs[5];
    int mode;                    /* -1 until the first CTL 1 -> 0 */
    bool strict;                 /* no early A/R, no held writes */
    /* controller */
    bool timer_done;
    int phoneme;
    float elapsed, duration;     /* XCK cycles */
    int target[NFIELDS];
    float cur[NFIELDS];
    int latch[NFIELDS];
    int amp_target;
    float amp_cur;
    bool closing, releases;
    bool released, early_req, apply_due, onto_silence;   /* as reference: release_lookahead */
    bool hold_ok, hold_open;                              /* as reference: hold_release (the hard G) */
    int last_real;
    int npending;
    uint8_t pend_addr[PENDING_MAX], pend_val[PENDING_MAX];
    float clo;
    float w2, w5, g2, g5;        /* the voice-path noise weights and gains: only their sum is read (onto_silence) */
    float nw2, nw5, ng2, ng5;    /* the noise path's */
    int imm;
    float trans;
    int trans_target;
    bool snap_pitch;
    /* sources */
    float phase, pending_pulse;
    uint32_t lfsr;
    float noise_val;
    uint32_t tick;
    int gl_idx, gl_quiet;
    float gl_hist[2 * GN];
    /* tract */
    sec_t sec[5];                /* the voice: F1..F5 */
    sec_t nsec[4];               /* the noise path: F2..F5 */
    float hp_x1, hp_y1, hp_r;
    float carrier[8];
    /* output stage */
    float fine_rate;             /* fine samples per second: out_rate * OS */
    float xck;
    float out_pos, out_acc, pend_v, pend_rem;
    int dcount, fir_idx;
    float fir_hist[2 * NTAPS];
    float h[HALF + 1];
    float pcm_gain;
    float out_rate;
    /* optional output lowpass (sc02_set_lowpass): two cascaded 2-pole Butterworth sections, transposed direct form II */
    int lp_on;
    float lp_b0, lp_b1, lp_b2, lp_a1, lp_a2;
    float lp_z[2][2];
    /* optional bass boost (sc02_set_bass): a low shelf, then a gain that keeps the peaks where they were */
    int bs_on;
    float bs_b0, bs_b1, bs_b2, bs_a1, bs_a2, bs_g;
    float bs_z[2];
} chip_t;

typedef char sc02_state_fits[sizeof(chip_t) <= sizeof(sc02_t) ? 1 : -1];

#define CHIP(c) ((chip_t *)(c))
#define CCHIP(c) ((const chip_t *)(c))

static inline const uint8_t *rom_entry(int code) { return sc02_rom + 9 * (code & 0x3F); }

/* as reference _open: closure-clear, voiced and noiseless */
static inline bool entry_open(const uint8_t *e) { return e[6] && e[VA] > 0 && e[FA] == 0; }

static inline bool powered(const chip_t *c) { return !(c->regs[3] & 0x80); }

static const uint8_t *pending_entry(const chip_t *c)
{
    int i;
    for (i = c->npending - 1; i >= 0; i--)
        if (c->pend_addr[i] == 0)
            return rom_entry(c->pend_val[i] & 0x3F);
    return NULL;
}

static bool pending_open(const chip_t *c)
{
    const uint8_t *e = pending_entry(c);
    return e && entry_open(e);
}

static bool pending_has_r0(const chip_t *c)
{
    int i;
    for (i = 0; i < c->npending; i++)
        if (c->pend_addr[i] == 0)
            return true;
    return false;
}

static bool code_in(const int *set, int code)
{
    int i;
    if (code < 0)
        return false;
    for (i = 0; i < 4; i++)
        if (set[i] == code)
            return true;
    return false;
}

/* the 4-bit code a counter value latches to (reference latch_quantize "round": half to even) */
static inline int latch_code(float cur)
{
    int v = (int)rintf(cur);
    return v < 0 ? 0 : v > 15 ? 15 : v;
}

static void latch_all(chip_t *c, bool force)
{
    int f;
    bool changed = false;
    for (f = 0; f < NFIELDS; f++) {
        int v = latch_code(c->cur[f]);
        if (v != c->latch[f] || force) {
            c->latch[f] = v;
            changed = true;
        }
    }
    if (changed) {
        set_coef(&c->sec[0], &T_f1[c->latch[F1]]);
        set_coef(&c->sec[1], &T_f2[c->latch[NAS]][c->latch[F2]]);
        set_coef(&c->sec[2], &T_f3[c->latch[F3]]);
        set_coef(&c->nsec[0], &N_f2[c->latch[NAS]][c->latch[F2]]);
        set_coef(&c->nsec[1], &N_f3[c->latch[F3]]);
    }
}

/* mode 1 at rate 15 only (the BASIC tones): how far a formant field moves this tick, or -1 to slew as everywhere
   else.  The reference's 'pa_slew' (v0.18): formants land at once while a phoneme sounds; PA holds the tract until
   the VA and FA latches are both zero, then slews. */
static inline float tract_step(const chip_t *c, int f, float d, int va, int fa)
{
    if (f >= VA || c->mode != 1 || (c->regs[2] >> 4) != 15)
        return -1.0f;
    if (c->phoneme == 0)
        return (va == 0 && fa == 0) ? -1.0f : 0.0f;
    return fabsf(d);
}

static void update_inflection(chip_t *c)
{
    int r1 = c->regs[1], r2 = c->regs[2];
    c->imm = ((r2 >> 3) & 1) * 2048 + (r2 & 7);
    if (c->mode == 3) {
        int nw = (r1 >> 3) * 64;
        if (c->snap_pitch && nw != c->trans_target) {
            c->trans = (float)nw;
            c->snap_pitch = false;
        }
        c->trans_target = nw;
    } else {
        c->trans_target = r1 * 8;
        c->trans = (float)c->trans_target;
    }
}

/* Controller time is counted in XCK cycles, as the chip counts it: a filter-clock tick is exactly 2 (256 - FF) of
   them, a frame 4096 (16 - rate).  Sums of whole numbers are exact in a float up to 2^24, so the timers cannot
   drift and nothing in the controller depends on the clock's frequency; only the audio rate and the closure
   ramps (specified in milliseconds) need seconds. */
static inline float frame_cycles(const chip_t *c)
{
    return SC02_FRAME_XCK_CYCLES * (float)(16 - (c->regs[2] >> 4));
}

static void load_phoneme(chip_t *c)
{
    const uint8_t *e;
    int f;
    float frame;
    bool held = !c->strict && c->releases && !c->released && c->clo <= 0.5f;   /* late_release_burst */
    int prev_fa = c->target[FA];
    float pw2 = c->w2, pw5 = c->w5, pnw2 = c->nw2, pnw5 = c->nw5;

    /* nothing sounding as this phoneme loads (reference closure_onto_silence) */
    c->onto_silence = c->amp_cur < 0.5f || (c->latch[VA] == 0 && c->latch[FA] == 0 && c->g2 + c->g5 < 0.5f);
    c->phoneme = c->regs[0] & 0x3F;
    e = rom_entry(c->phoneme);
    for (f = 0; f < NFIELDS; f++)
        c->target[f] = e[f];
    c->closing = !e[6];
    c->releases = c->closing && e[7] == 1;
    /* the hard G (reference hold_release): a hold after K/KV, only a hold of 2+ frames, from THIS phoneme's own
       mode and R0; it asks early and may open, `releases` is untouched */
    c->hold_ok = !c->strict && c->closing && !c->releases
                 && code_in(sc02_hold_release_phonemes, c->phoneme) && code_in(sc02_hold_release_after, c->last_real)
                 && (float)(c->mode == 1 ? 1 : 4 - (c->regs[0] >> 6)) >= SC02_HOLD_RELEASE_MIN_FRAMES;
    c->hold_open = false;
    if (c->phoneme)
        c->last_real = c->phoneme;
    c->w2 = sc02_noise_route_b02[(e[8] ? 1 : 0) * 2 + 0];
    c->w5 = sc02_noise_route_b02[(e[8] ? 1 : 0) * 2 + 1];
    c->nw2 = sc02_noise_path_route_b02[(e[8] ? 1 : 0) * 2 + 0];
    c->nw5 = sc02_noise_path_route_b02[(e[8] ? 1 : 0) * 2 + 1];
    if (held && !c->closing) {
        /* the stop was held to its end: it releases here, its own noise the burst */
        float b2 = prev_fa * pw2, b5 = prev_fa * pw5, nb2 = prev_fa * pnw2, nb5 = prev_fa * pnw5;
        if (b2 > c->g2) c->g2 = b2;
        if (b5 > c->g5) c->g5 = b5;
        if (nb2 > c->ng2) c->ng2 = nb2;
        if (nb5 > c->ng5) c->ng5 = nb5;
    }
    c->released = false;
    c->early_req = false;
    c->apply_due = false;
    c->npending = 0;
    c->elapsed = 0.0f;
    c->timer_done = false;
    frame = frame_cycles(c);
    c->duration = (c->mode == 1) ? frame : frame * (float)(4 - (c->regs[0] >> 6));
}

void sc02_write(sc02_t *cc, unsigned reg, unsigned value);

/* as reference _apply_pending: the writes held for a releasing stop's end land now */
static void apply_pending(chip_t *c)
{
    uint8_t a[PENDING_MAX], v[PENDING_MAX];
    int i, n = c->npending;
    memcpy(a, c->pend_addr, (size_t)n);
    memcpy(v, c->pend_val, (size_t)n);
    c->npending = 0;
    c->early_req = false;
    c->apply_due = false;
    for (i = 0; i < n; i++)
        sc02_write((sc02_t *)c, a[i], v[i]);
}

/* ---- public: setup and bus ----------------------------------------------------------------------------------- */
static void firwin(float *h_half, double cutoff, double fs)
{
    double h[NTAPS], c = (NTAPS - 1) / 2.0, total = 0.0;
    int i;
    for (i = 0; i < NTAPS; i++) {
        double x = 2.0 * cutoff / fs * (i - c);
        double s = x == 0 ? 1.0 : sin(M_PI * x) / (M_PI * x);
        h[i] = s * (0.54 - 0.46 * cos(2.0 * M_PI * i / (NTAPS - 1)));
        total += h[i];
    }
    for (i = 0; i <= HALF; i++)
        h_half[i] = (float)(h[i] / total);
}

void sc02_init(sc02_t *cc, const sc02_config_t *cfg)
{
    chip_t *c = CHIP(cc);
    double out_rate = (double)cfg->out_rate_hz;
    double area = 0.0, c8, c4;
    int i;

    build_tables();
    memset(c, 0, sizeof *c);
    c->xck = cfg->xck_hz ? (float)cfg->xck_hz : SC02_XCK_HZ;
    c->strict = cfg->strict_ar;
    c->pcm_gain = cfg->pcm_gain > 0.0f ? cfg->pcm_gain : SC02_DEFAULT_PCM_GAIN;
    c->regs[3] = 0x80;                       /* CTL set at power-up */
    c->mode = -1;
    c->last_real = -1;
    for (i = 0; i < NFIELDS; i++)
        c->latch[i] = -1;
    c->clo = 1.0f;
    c->w2 = c->nw2 = SC02_NOISE_INTO_F2;
    c->w5 = c->nw5 = SC02_NOISE_INTO_F5;
    c->lfsr = 1;
    c->noise_val = 1.0f;
    c->gl_quiet = GN;
    set_coef(&c->sec[3], &V_f4);
    set_coef(&c->sec[4], &V_f5);
    set_coef(&c->nsec[2], &N_f4);
    set_coef(&c->nsec[3], &N_f5);
    for (i = 0; i < GN; i++)
        area += sc02_glottal[i];             /* already unit-area; kept so a changed table still normalises */
    (void)area;
    c->hp_r = (float)(1.0 - 2.0 * M_PI * SC02_HP_RATIO);
    c8 = 0.1 * pow(10.0, SC02_CARRIER_REL_DB / 20.0);
    c4 = c8 * pow(10.0, SC02_CARRIER_H2_DB / 20.0);
    for (i = 0; i < 8; i++)
        c->carrier[i] = (float)(c8 * sin(2 * M_PI * i / 8.0) + c4 * sin(2 * M_PI * i / 4.0));
    c->fine_rate = (float)(out_rate * OS);
    c->out_rate = (float)out_rate;
    /* as reference: below 40 kHz hold the cutoff at 90 % of the host Nyquist */
    firwin(c->h, SC02_OUTPUT_LOWPASS_HZ >= 0.5 * out_rate ? 0.45 * out_rate : SC02_OUTPUT_LOWPASS_HZ,
           out_rate * OS);
    c->fir_idx = 0;
    latch_all(c, true);
}

void sc02_write(sc02_t *cc, unsigned reg, unsigned value)
{
    chip_t *c = CHIP(cc);
    int old, addr = (int)(reg & 7);
    if (addr >= 4)
        addr = 4;
    value &= 0xFF;
    if (c->apply_due)
        apply_pending(c);
    if (c->early_req && !c->timer_done) {
        if (addr == 3 && (value & 0x80)) {
            apply_pending(c);                            /* power down: nothing waits */
        } else if (c->npending < PENDING_MAX) {
            c->pend_addr[c->npending] = (uint8_t)addr;
            c->pend_val[c->npending] = (uint8_t)value;
            c->npending++;
            return;
        } else {
            apply_pending(c);
        }
    }
    old = c->regs[addr];
    c->regs[addr] = (int)value;
    if (addr == 0) {
        if (powered(c) && c->mode >= 0)
            load_phoneme(c);
    } else if (addr == 1 || addr == 2) {
        update_inflection(c);
    } else if (addr == 3) {
        if ((old & 0x80) && !(value & 0x80)) {
            c->mode = c->regs[0] >> 6;
            update_inflection(c);
        }
        c->amp_target = (int)(value & 0x0F);
        if (value & 0x80) {
            /* power-down, after any held writes have landed: the hard G's context and state end */
            c->last_real = -1;
            c->hold_ok = c->hold_open = false;
        }
    }
}

unsigned sc02_read_reg(const sc02_t *cc, unsigned reg) { return reg < 5 ? (unsigned)CCHIP(cc)->regs[reg] : 0u; }

bool sc02_request(const sc02_t *cc)
{
    const chip_t *c = CCHIP(cc);
    if (!(powered(c) && c->mode > 0))
        return false;
    if (c->apply_due || pending_has_r0(c))
        return false;
    return c->timer_done || c->early_req;
}

void sc02_set_xck(sc02_t *cc, uint32_t xck_hz)
{
    if (xck_hz)
        CHIP(cc)->xck = (float)xck_hz;
}
void sc02_set_snap_pitch(sc02_t *cc, bool on) { CHIP(cc)->snap_pitch = on; }

void sc02_set_tract(sc02_t *cc, unsigned phoneme)
{
    chip_t *c = CHIP(cc);
    const uint8_t *e = rom_entry((int)phoneme);
    c->cur[F1] = e[F1];
    c->cur[F2] = e[F2];
    c->cur[F3] = e[F3];
    c->cur[NAS] = e[NAS];
    latch_all(c, false);
}

void sc02_set_bass(sc02_t *cc, float db)
{
    chip_t *c = CHIP(cc);
    float A, w, cw, sw, alpha, sq, a0;
    if (!(db > 0.0f)) { c->bs_on = 0; return; }
    if (db > 24.0f) db = 24.0f;
    /* the RBJ cookbook low shelf, shelf slope 1, at SC02_BASS_HZ */
    A = powf(10.0f, db / 40.0f);
    w = 6.28318531f * SC02_BASS_HZ / c->out_rate;
    cw = cosf(w); sw = sinf(w);
    alpha = sw / 2.0f * sqrtf(2.0f);
    sq = 2.0f * sqrtf(A) * alpha;
    a0 = (A + 1.0f) + (A - 1.0f) * cw + sq;
    c->bs_b0 = A * ((A + 1.0f) - (A - 1.0f) * cw + sq) / a0;
    c->bs_b1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * cw) / a0;
    c->bs_b2 = A * ((A + 1.0f) - (A - 1.0f) * cw - sq) / a0;
    c->bs_a1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * cw) / a0;
    c->bs_a2 = ((A + 1.0f) + (A - 1.0f) * cw - sq) / a0;
    c->bs_g = powf(10.0f, -db * SC02_BASS_MAKEUP / 20.0f);
    if (!c->bs_on) memset(c->bs_z, 0, sizeof c->bs_z);
    c->bs_on = 1;
}

void sc02_set_lowpass(sc02_t *cc, float hz)
{
    chip_t *c = CHIP(cc);
    float w, cw, alpha, a0;
    if (!(hz > 0.0f) || hz >= 0.45f * c->out_rate) {     /* off (or above what the output can carry anyway) */
        c->lp_on = 0;
        return;
    }
    /* each section: the RBJ cookbook lowpass with Q = 1/sqrt(2); two of them give 24 dB an octave above hz, -6 dB at hz */
    w = 6.28318531f * hz / c->out_rate;
    cw = cosf(w);
    alpha = sinf(w) / (2.0f * 0.70710678f);
    a0 = 1.0f + alpha;
    c->lp_b0 = (1.0f - cw) / 2.0f / a0;
    c->lp_b1 = (1.0f - cw) / a0;
    c->lp_b2 = c->lp_b0;
    c->lp_a1 = -2.0f * cw / a0;
    c->lp_a2 = (1.0f - alpha) / a0;
    if (!c->lp_on) memset(c->lp_z, 0, sizeof c->lp_z);
    c->lp_on = 1;
}
uint32_t sc02_ticks(const sc02_t *cc) { return CCHIP(cc)->tick; }

/* ---- the run loop ---------------------------------------------------------------------------------------------- */
/* one fine-rate sample into the streaming FIR; every OS-th one (the first included, as the reference's phase 0)
   produces a host-rate output */
static inline bool fir_push(chip_t *c, float s, float *y)
{
    bool out = false;
    c->fir_idx = c->fir_idx == 0 ? NTAPS - 1 : c->fir_idx - 1;
    c->fir_hist[c->fir_idx] = c->fir_hist[c->fir_idx + NTAPS] = s;
    if (c->dcount == 0) {
        const float *x = c->fir_hist + c->fir_idx;      /* newest first, NTAPS contiguous */
        float acc = c->h[HALF] * x[HALF];
        int j;
        for (j = 0; j < HALF; j++)
            acc += c->h[j] * (x[j] + x[NTAPS - 1 - j]);
        *y = acc;
        out = true;
    }
    c->dcount = c->dcount + 1 == OS ? 0 : c->dcount + 1;
    return out;
}

/* Area-sample a held value v for rem fine-sample periods.  Returns false (with the rest kept in pend_*) if n
   outputs are reached first. */
static bool area_sample(chip_t *c, float v, float rem, float *out, size_t n, size_t *nout)
{
    while (rem > 0.0f) {
        float take, y;
        if (*nout >= n) {
            c->pend_v = v;
            c->pend_rem = rem;
            return false;
        }
        take = 1.0f - c->out_pos;
        if (rem < take)
            take = rem;
        c->out_acc += v * take;
        c->out_pos += take;
        rem -= take;
        if (c->out_pos >= 1.0f - EDGE) {
            if (fir_push(c, c->out_acc, &y)) {
                if (c->bs_on) {
                    float o = c->bs_b0 * y + c->bs_z[0];
                    c->bs_z[0] = c->bs_b1 * y - c->bs_a1 * o + c->bs_z[1];
                    c->bs_z[1] = c->bs_b2 * y - c->bs_a2 * o;
                    y = o * c->bs_g;
                }
                if (c->lp_on) {
                    int k;
                    for (k = 0; k < 2; k++) {
                        float *z = c->lp_z[k], o = c->lp_b0 * y + z[0];
                        z[0] = c->lp_b1 * y - c->lp_a1 * o + z[1];
                        z[1] = c->lp_b2 * y - c->lp_a2 * o;
                        y = o;
                    }
                }
                out[(*nout)++] = y;
            }
            c->out_acc = 0.0f;
            c->out_pos = 0.0f;
        }
    }
    return true;
}

/* One filter-clock tick of a powered chip; returns the held output value for it. */
static float tick_powered(chip_t *c, float dt, float dts)
{
    /* dt: this tick in XCK cycles; dts: in seconds (only for the closure ramps) */
    const float frame = frame_cycles(c);
    const float step = sc02_art_codes_per_frame[(c->regs[3] >> 4) & 7] * dt / frame;
    const bool look = !c->strict;
    float d, cstep, scale, rel, cdel, I, inc, pulse, ph, x, nzn, nn2, nn5, hp, amp;
    float astp, t2, t5, tn2, tn5;
    bool rel_now;
    int f, n;
    const int *la;

    /* -- controller: timer, transition counters, glide -- */
    if (c->mode >= 0) {
        c->elapsed += dt;
        if (!c->timer_done && c->elapsed >= c->duration) {
            c->timer_done = true;
            if (!c->phoneme)
                c->last_real = -1;                   /* a PA ran its time: a real pause, not a prime */
            if (c->npending)
                c->apply_due = true;
        }
    }
    for (f = 0; f < NFIELDS; f++) {
        d = (float)c->target[f] - c->cur[f];
        if (d != 0.0f) {
            float st = ((f == VA || f == FA) ? step * SC02_ART_AMP_MULT : step) * sc02_field_speed_mult[f];
            float tst = tract_step(c, f, d, c->latch[VA], c->latch[FA]);
            if (tst >= 0.0f)
                st = tst;
            c->cur[f] = fabsf(d) <= st ? (float)c->target[f] : c->cur[f] + copysignf(st, d);
        }
    }
    if (c->duration > 0.0f) {
        float astep = 15.0f * SC02_AMP_SLEW_PER_PHONEME * dt / c->duration;
        d = (float)c->amp_target - c->amp_cur;
        if (d != 0.0f)
            c->amp_cur = fabsf(d) <= astep ? (float)c->amp_target : c->amp_cur + copysignf(astep, d);
    }
    d = (float)c->trans_target - c->trans;
    if (d != 0.0f) {
        int rate = c->regs[2] >> 4;
        float gstep = (sc02_glide_field_mult[c->regs[1] & 7]
                       / (SC02_GLIDE_XCK_CYCLES_PER_COUNT * (float)(16 - rate))) * dt;
        c->trans = fabsf(d) <= gstep ? (float)c->trans_target : c->trans + copysignf(gstep, d);
    }

    /* -- the closure gate (stops) and the early request (as reference: closure_*, release_lookahead) -- */
    cstep = dts * 1000.0f / SC02_CLOSURE_RAMP_MS;
    scale = frame > 0.0f ? c->duration / (4.0f * frame) : 1.0f;
    rel = c->releases ? SC02_CLOSURE_RELEASE_FRAMES * frame * scale : 0.0f;
    cdel = c->releases ? SC02_CLOSURE_DELAY_FRAMES : SC02_CLOSURE_HOLD_DELAY_FRAMES;
    if (c->onto_silence)
        cdel = 0.0f;
    rel_now = rel > 0.0f && c->elapsed >= c->duration - rel;
    if (look && c->releases) {
        /* ask for the next phoneme ahead of the release point; release only into an open one */
        if (c->mode > 0 && !c->early_req && !c->timer_done
                && c->elapsed >= c->duration - rel - SC02_LOOKAHEAD_LEAD_FRAMES * frame * scale)
            c->early_req = true;
        if (rel_now && !c->released)
            c->released = pending_open(c);
        rel_now = rel_now && c->released;
    }
    if (c->hold_ok) {
        /* the hard G: the same early request and held writes, its own release point; the gate opens only once
           the held writes load an open phoneme */
        float hrel = SC02_HOLD_RELEASE_FRAMES * frame * scale;
        if (c->mode > 0 && !c->early_req && !c->timer_done
                && c->elapsed >= c->duration - hrel - SC02_LOOKAHEAD_LEAD_FRAMES * frame * scale)
            c->early_req = true;
        if (!c->hold_open && c->elapsed >= c->duration - hrel && pending_open(c))
            c->hold_open = true;
        if (c->hold_open)
            cstep = dts * 1000.0f / SC02_HOLD_RELEASE_RAMP_MS;
        rel_now = rel_now || c->hold_open;
    }
    if (c->closing && c->elapsed >= cdel * frame * scale && !rel_now) {
        float t = c->clo - cstep;
        c->clo = t > 0.0f ? t : 0.0f;
    } else if ((!c->closing || rel_now) && c->clo < 1.0f) {
        float t = c->clo + cstep;
        c->clo = t < 1.0f ? t : 1.0f;
    }
    latch_all(c, false);
    la = c->latch;

    /* -- sources: the glottal pulse train -- */
    I = (float)c->imm + c->trans;
    inc = dt / (SC02_PITCH_XCK_DIV * (4096.0f - I));     /* ticks per glottal period, inverted */
    pulse = c->pending_pulse;
    c->pending_pulse = 0.0f;
    ph = c->phase + inc;
    n = (int)ph;
    if (n) {
        int k;
        for (k = 1; k <= n; k++) {                       /* pulse_place 'fractional' */
            float a = ((float)k - c->phase) / inc;       /* where in this tick crossing k falls */
            pulse += 1.0f - a;
            c->pending_pulse += a;
        }
        ph -= (float)n;
    }
    c->phase = ph;
    /* the source wave, restarted by every pulse: a FIR over the pulse weights (skipped while it is all zero) */
    c->gl_idx = c->gl_idx == 0 ? GN - 1 : c->gl_idx - 1;
    c->gl_hist[c->gl_idx] = c->gl_hist[c->gl_idx + GN] = pulse;
    if (pulse != 0.0f)
        c->gl_quiet = 0;
    else if (c->gl_quiet < GN)
        c->gl_quiet++;
    if (c->gl_quiet < GN) {
        const float *g = c->gl_hist + c->gl_idx;
        float acc = 0.0f;
        int j;
        for (j = 0; j < GN; j++)
            acc += sc02_glottal[j] * g[j];
        pulse = acc;
    } else {
        pulse = 0.0f;
    }
    x = pulse * (float)la[VA] / 15.0f;

    /* -- noise: a 15-bit LFSR, one step per tick -- */
    {
        uint32_t bit = ((c->lfsr >> (SC02_LFSR_BITS - 1)) ^ (c->lfsr >> (SC02_LFSR_BITS - 2))) & 1u;
        c->lfsr = ((c->lfsr << 1) | bit) & ((1u << SC02_LFSR_BITS) - 1u);
        c->noise_val = bit ? 1.0f : -1.0f;
    }

    /* -- per-path noise gains, glided (as reference noise_route_mode 'per_path') -- */
    astp = step * SC02_ART_AMP_MULT;
    t2 = (float)c->target[FA] * c->w2;
    t5 = (float)c->target[FA] * c->w5;
    tn2 = (float)c->target[FA] * c->nw2;
    tn5 = (float)c->target[FA] * c->nw5;
    {
        bool rel_noise = c->elapsed >= c->duration - SC02_CLOSURE_RELEASE_FRAMES * frame * scale;
        if (look && c->releases)
            rel_noise = rel_noise && c->released;
        if (c->closing && (!c->releases || !rel_noise)) {
            t2 = t5 = tn2 = tn5 = 0.0f;                  /* a stop's own noise waits behind the closed gate */
        } else if (c->closing && c->releases
                   && c->elapsed >= c->duration - (SC02_CLOSURE_RELEASE_FRAMES - SC02_BURST_HOLD_FRAMES) * frame * scale) {
            t2 *= SC02_BURST_TAIL_LEVEL;
            t5 *= SC02_BURST_TAIL_LEVEL;
            tn2 *= SC02_BURST_TAIL_LEVEL;
            tn5 *= SC02_BURST_TAIL_LEVEL;
        }
    }
    d = t2 - c->g2;  c->g2 = fabsf(d) <= astp ? t2 : c->g2 + copysignf(astp, d);
    d = t5 - c->g5;  c->g5 = fabsf(d) <= astp ? t5 : c->g5 + copysignf(astp, d);
    d = tn2 - c->ng2; c->ng2 = fabsf(d) <= astp ? tn2 : c->ng2 + copysignf(astp, d);
    d = tn5 - c->ng5; c->ng5 = fabsf(d) <= astp ? tn5 : c->ng5 + copysignf(astp, d);
    nzn = c->noise_val * SC02_NOISE_PATH_GAIN / 15.0f;
    nn2 = c->ng2;
    nn5 = c->ng5;
    if (la[VA] > 0) {
        /* the noise swells with each glottal pulse while voiced (reference noise_voice_swell) */
        float sw = 1.0f + SC02_NOISE_VOICE_SWELL * cosf(6.28318530717958647692f * c->phase);
        nzn = nzn * sw / 1.22474487139f;                 /* sqrt(1 + swell^2 / 2), swell = 1 */
    }

    /* -- the voice's F1..F5 cascade; the noise has F2..F5 of its own; the two are summed -- */
    x = step_bil(&c->sec[4], step_bil(&c->sec[3], step_bil(&c->sec[2], step_bil(&c->sec[1], step_bil(&c->sec[0], x)))));
    {
        float fn2 = step_pole(&c->nsec[0], nn2 * nzn);
        float xn = step_pole(&c->nsec[3], step_pole(&c->nsec[2], step_pole(&c->nsec[1], fn2)) + nn5 * nzn);
        x = x + xn;
    }

    /* -- high-pass, then volume and the closure gate -- */
    hp = x - c->hp_x1 + c->hp_r * c->hp_y1;
    c->hp_x1 = x;
    c->hp_y1 = hp;
    amp = c->amp_cur / 15.0f;                            /* amp_steps 'smooth' */
    return SC02_OUTPUT_GAIN * hp * amp * c->clo;
}

/* One filter-clock tick (powered or not) and its area-sampling into the host-rate stream. */
static inline void tick_and_sample(chip_t *c, float *out, size_t n, size_t *nout)
{
    const float dt = 2.0f * (float)(256 - c->regs[4]);   /* XCK cycles per tick */
    const float dts = dt / c->xck;                       /* seconds per tick, 1 / fc */
    float v = 0.0f;
    if (powered(c)) {
        v = tick_powered(c, dt, dts);
        v += c->carrier[c->tick & 7];
    }
    c->tick++;
    area_sample(c, v, dts * c->fine_rate, out, n, nout);
}

static size_t render(chip_t *c, float *out, size_t n, bool stop_on_request)
{
    size_t nout = 0;

    /* finish the held sample a previous call stopped inside */
    if (c->pend_rem > 0.0f) {
        float rem = c->pend_rem;
        c->pend_rem = 0.0f;
        if (!area_sample(c, c->pend_v, rem, out, n, &nout))
            return nout;
    }
    while (nout < n) {
        if (c->apply_due)
            apply_pending(c);                            /* as a host writing at this tick boundary */
        if (stop_on_request && sc02_request((const sc02_t *)c))
            break;
        tick_and_sample(c, out, n, &nout);
    }
    return nout;
}

size_t sc02_render_f32(sc02_t *c, float *out, size_t n) { return render(CHIP(c), out, n, false); }
size_t sc02_render_until_request_f32(sc02_t *c, float *out, size_t n) { return render(CHIP(c), out, n, true); }

static inline int16_t to_i16(float y, float gain)
{
    float v = y * gain;
    if (v > 1.0f) v = 1.0f;
    else if (v < -1.0f) v = -1.0f;
    return (int16_t)(v * 32767.0f);
}

void sc02_f32_to_i16(const sc02_t *cc, const float *in, int16_t *out, size_t n)
{
    float g = CCHIP(cc)->pcm_gain;
    size_t i;
    for (i = 0; i < n; i++)
        out[i] = to_i16(in[i], g);
}

static size_t render_i16(chip_t *c, int16_t *out, size_t n, bool stop_on_request)
{
    float tmp[64];
    size_t done = 0;
    while (done < n) {
        size_t want = n - done < 64 ? n - done : 64, got, i;
        got = render(c, tmp, want, stop_on_request);
        for (i = 0; i < got; i++)
            out[done + i] = to_i16(tmp[i], c->pcm_gain);
        done += got;
        if (got < want)
            break;                                       /* stopped at a request */
    }
    return done;
}

size_t sc02_render_i16(sc02_t *c, int16_t *out, size_t n) { return render_i16(CHIP(c), out, n, false); }
size_t sc02_render_until_request_i16(sc02_t *c, int16_t *out, size_t n) { return render_i16(CHIP(c), out, n, true); }

/* ---- names and helpers ----------------------------------------------------------------------------------------- */
const char *sc02_phoneme_name(unsigned code) { return code < 64 ? sc02_names[code] : NULL; }

int sc02_phoneme_code(const char *name)
{
    int i;
    for (i = 0; i < 64; i++) {
        const char *a = sc02_names[i], *b = name;
        while (*a && *b && ((*a | 0x20) == (*b | 0x20)))
            a++, b++;
        if (!*a && !*b)
            return i;
    }
    return -1;
}

void sc02_power_on(sc02_t *c, unsigned mode, const sc02_attrs_t *a)
{
    sc02_write(c, 4, a->tone);
    sc02_write(c, 2, (unsigned)(a->rate << 4) | (a->r2lo & 0x0F));
    sc02_write(c, 1, a->r1);
    sc02_write(c, 3, 0x80u | (unsigned)((a->artic & 7) << 4) | (a->amp & 15));
    sc02_write(c, 0, (mode & 3) << 6);                   /* the mode, latched when CTL falls */
    sc02_write(c, 3, (unsigned)((a->artic & 7) << 4) | (a->amp & 15));
}

float sc02_pitch_regs(const sc02_t *cc, float hz, uint8_t *r1, uint8_t *r2lo)
{
    const chip_t *c = CCHIP(cc);
    float want = 4096.0f - c->xck / (SC02_PITCH_XCK_DIV * hz);   /* the inflection value I that gives hz */
    int best_i = 0, best_hi = 0, best_lo = 0, b11, hi, lo, cand;
    float best_err = 1e9f;
    for (b11 = 0; b11 < 2; b11++) {
        for (hi = 0; hi < 32; hi++) {
            for (lo = 0; lo < 8; lo++) {
                float err;
                cand = b11 * 2048 + hi * 64 + lo;
                err = fabsf((float)cand - want);
                if (err < best_err) {
                    best_err = err;
                    best_i = cand;
                    best_hi = hi;
                    best_lo = (b11 << 3) | lo;
                }
            }
        }
    }
    *r1 = (uint8_t)(best_hi << 3);                       /* pitch glide field left at 0 */
    *r2lo = (uint8_t)best_lo;
    return c->xck / (SC02_PITCH_XCK_DIV * (4096.0f - (float)best_i));
}

float sc02_regs_pitch(const sc02_t *cc, uint8_t r1, uint8_t r2lo)
{
    int i = ((r2lo >> 3) & 1) * 2048 + (r1 >> 3) * 64 + (r2lo & 7);
    return CCHIP(cc)->xck / (SC02_PITCH_XCK_DIV * (float)(4096 - i));
}
