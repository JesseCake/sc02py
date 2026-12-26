/* sc02_seq.c -- see sc02_seq.h.  The host's side of the SSI-263 data book: write the next phoneme's registers when
   A/R rises (the same loop ssi263/drivers.py's play_rows runs), here with a queue so the producer need not be
   fast.  MIT. */
#include "sc02_seq.h"

#include <math.h>
#include <string.h>

#define MASK (SC02_SEQ_DEPTH - 1)
typedef char sc02_seq_depth_is_pow2[(SC02_SEQ_DEPTH & MASK) == 0 && SC02_SEQ_DEPTH <= 128 ? 1 : -1];

#if defined(__GNUC__)
#define LOAD_ACQ(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define STORE_REL(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#else
#define LOAD_ACQ(p) (*(p))
#define STORE_REL(p, v) (*(p) = (v))
#endif

static float regs_hz(const sc02_seq_t *s) { return sc02_regs_pitch(s->chip, s->attrs.r1, s->attrs.r2lo); }

/* Set the pitch registers for hz within one bank of R2 bit 3 (inflection bit 11), keeping the glide field (R1 bits 2..0).
   In mode 3 only R1's five pitch bits glide; bit 11 switches at once, so a change across it (near 60 Hz at 1 MHz) would leap
   up to 2048 counts while the glide runs the other way: a squeal.  A tune therefore stays in the bank its @pitch chose. */
static void set_pitch(sc02_seq_t *s, float hz)
{
    uint8_t glide = s->attrs.r1 & 7, best_r1 = 0, best_r2 = 0;
    float best = 1e9f;
    int hi, lo;
    for (hi = 0; hi < 32; hi++)
        for (lo = 0; lo < 8; lo++) {
            uint8_t r1 = (uint8_t)(hi << 3), r2 = (uint8_t)((s->base_bank << 3) | lo);
            float e = fabsf(logf(sc02_regs_pitch(s->chip, r1, r2) / hz));
            if (e < best) { best = e; best_r1 = r1; best_r2 = r2; }
        }
    s->attrs.r1 = (uint8_t)(best_r1 | glide);
    s->attrs.r2lo = best_r2;
}

/* The glide field for a base pitch.  The chip glides a fixed number of inflection counts per second, and a semitone is
   fewer counts the higher the pitch, so one field glides twice as fast (in semitones) at twice the pitch.  This picks the
   field that keeps glides near field 5 at 100 Hz (a 4-semitone move in about 60 ms at rate 10).  The multipliers are the
   chip's (sc02_glide_field_mult in sc02_tables.h). */
static uint8_t glide_for(float hz)
{
    static const float MULT[8] = {1.0f, 1.14285714f, 1.33333333f, 1.6f, 2.0f, 2.66666667f, 4.0f, 8.0f};
    float want = 2.66666667f * 100.0f / hz, best = 1e9f;
    uint8_t g = 0, k;
    for (k = 0; k < 8; k++) {
        float e = fabsf(logf(MULT[k] / want));
        if (e < best) { best = e; g = k; }
    }
    return g;
}

/* @pitch: pick the bank (the upper one unless hz is well below its bottom, so the tune has room above), then the registers */
static void set_base_pitch(sc02_seq_t *s, float hz)
{
    uint8_t r1, r2lo;
    float bottom = sc02_regs_pitch(s->chip, 0, 8);           /* the lowest pitch with bit 11 set */
    sc02_pitch_regs(s->chip, hz, &r1, &r2lo);                /* exact, either bank */
    s->base_bank = hz >= bottom * 0.94f ? 1 : 0;             /* within a semitone of it: up, keeping the accents */
    if (((r2lo >> 3) & 1) == s->base_bank) {
        s->attrs.r1 = (uint8_t)((r1 & ~7u) | (s->attrs.r1 & 7));
        s->attrs.r2lo = r2lo;
    } else
        set_pitch(s, hz);
    s->attrs.r1 = (uint8_t)((s->attrs.r1 & ~7u) | glide_for(hz));     /* glides that sound the same at any pitch */
    s->base_hz = hz;
}

void sc02_seq_init(sc02_seq_t *s, sc02_t *chip, unsigned mode, const sc02_attrs_t *attrs)
{
    memset(s, 0, sizeof *s);
    s->chip = chip;
    s->mode = (uint8_t)(mode ? (mode & 3) : 3);
    s->dur = 2;
    if (attrs) {
        s->attrs = *attrs;
    } else {
        s->attrs.rate = 10;                      /* the data sheet's typical rate, "A" */
        s->attrs.artic = 5;
        s->attrs.amp = 15;
        s->attrs.tone = 0xE4;
        sc02_pitch_regs(chip, 100.0f, &s->attrs.r1, &s->attrs.r2lo);
    }
    s->base_hz = regs_hz(s);
    s->base_bank = (uint8_t)((s->attrs.r2lo >> 3) & 1);
    if (!attrs) s->attrs.r1 = (uint8_t)((s->attrs.r1 & ~7u) | glide_for(s->base_hz));
}

size_t sc02_seq_pending(const sc02_seq_t *s)
{
    return (size_t)((LOAD_ACQ(&s->tail) - LOAD_ACQ(&s->head)) & MASK);
}
size_t sc02_seq_space(const sc02_seq_t *s) { return SC02_SEQ_DEPTH - 1 - sc02_seq_pending(s); }

bool sc02_seq_push_row(sc02_seq_t *s, const sc02_row_t *row)
{
    uint8_t t = s->tail;
    if (sc02_seq_space(s) == 0)
        return false;
    s->q[t] = *row;
    STORE_REL(&s->tail, (uint8_t)((t + 1) & MASK));
    return true;
}

static sc02_row_t make_row(const sc02_seq_t *s, unsigned phoneme)
{
    sc02_row_t r;
    r.r[0] = (uint8_t)(((s->dur & 3) << 6) | (phoneme & 0x3F));
    r.r[1] = s->attrs.r1;
    r.r[2] = (uint8_t)((s->attrs.rate << 4) | (s->attrs.r2lo & 0x0F));
    r.r[3] = (uint8_t)(((s->attrs.artic & 7) << 4) | (s->attrs.amp & 15));
    r.r[4] = s->attrs.tone;
    return r;
}

bool sc02_seq_push(sc02_seq_t *s, unsigned phoneme)
{
    sc02_row_t r = make_row(s, phoneme);
    return sc02_seq_push_row(s, &r);
}

/* ---- text ---------------------------------------------------------------------------------------------------- */
static bool parse_uint(const char *p, unsigned *v)
{
    unsigned x = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9' && digits < 6) {
        x = x * 10 + (unsigned)(*p++ - '0');
        digits++;
    }
    if (!digits || (*p && *p != '.'))
        return false;
    *v = x;
    return true;
}

/* a decimal number: digits, optionally a point and up to four more ("41.25") */
static bool parse_num(const char *p, float *v)
{
    unsigned whole;
    float frac = 0.0f, scale = 0.1f;
    int k = 0;
    if (!parse_uint(p, &whole))
        return false;
    while (*p >= '0' && *p <= '9') p++;
    if (*p == '.') {
        for (p++; *p >= '0' && *p <= '9' && k < 4; p++, k++, scale *= 0.1f) frac += (float)(*p - '0') * scale;
        if (*p || !k) return false;
    }
    *v = (float)whole + frac;
    return true;
}

static bool apply_setting(sc02_seq_t *s, const char *key, size_t klen, const char *val)
{
    unsigned v;
    float hz = 0.0f;
    if (klen == 4 && !memcmp(key, "semi", 4)) {                  /* signed: +3, -2, 0, +0.5 */
        int neg = *val == '-';
        float st;
        if (*val == '+' || *val == '-') val++;
        if (!parse_num(val, &st) || st > 36.0f) return false;
        hz = s->base_hz * powf(2.0f, (neg ? -st : st) / 12.0f);
        set_pitch(s, hz);                                         /* past the bank's ends: as far as it goes */
        return true;
    }
    if (klen == 5 && !memcmp(key, "pitch", 5)) {                 /* Hz, decimals allowed */
        if (!parse_num(val, &hz) || hz < 30.0f || hz > 2000.0f) return false;
        set_base_pitch(s, hz);
        return true;
    }
    if (!parse_uint(val, &v))
        return false;
    if (klen == 4 && !memcmp(key, "rate", 4) && v <= 15) s->attrs.rate = (uint8_t)v;
    else if (klen == 5 && !memcmp(key, "artic", 5) && v <= 7) s->attrs.artic = (uint8_t)v;
    else if (klen == 3 && !memcmp(key, "amp", 3) && v <= 15) s->attrs.amp = (uint8_t)v;
    else if (klen == 4 && !memcmp(key, "tone", 4) && v <= 255) s->attrs.tone = (uint8_t)v;
    else if (klen == 3 && !memcmp(key, "dur", 3) && v <= 3) s->dur = (uint8_t)v;
    else if (klen == 2 && !memcmp(key, "r1", 2) && v <= 255) { s->attrs.r1 = (uint8_t)v; s->base_hz = regs_hz(s); }
    else if (klen == 2 && !memcmp(key, "r2", 2) && v <= 15) {
        s->attrs.r2lo = (uint8_t)v; s->base_hz = regs_hz(s); s->base_bank = (uint8_t)((v >> 3) & 1);
    }
    else if (klen == 5 && !memcmp(key, "glide", 5) && v <= 7) s->attrs.r1 = (uint8_t)((s->attrs.r1 & ~7u) | v);
    else return false;
    return true;
}

sc02_say_result_t sc02_seq_say_ex(sc02_seq_t *s, const char *text, const char **rest, int *pushed)
{
    int npushed = 0;
    const char *p = text;
    sc02_say_result_t res = SC02_SAY_OK;
    while (*p) {
        char tok[16];
        size_t len = 0;
        const char *start;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')
            p++;
        if (!*p)
            break;
        start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ',') {
            if (len < sizeof tok - 1)
                tok[len] = *p;
            len++;
            p++;
        }
        if (len >= sizeof tok) {
            res = SC02_SAY_BAD_TOKEN;
            p = start;
            break;
        }
        tok[len] = 0;
        if (tok[0] == '@') {
            char *eq = tok + 1;
            while (*eq && *eq != '=')
                eq++;
            if (*eq != '=' || !apply_setting(s, tok + 1, (size_t)(eq - tok - 1), eq + 1)) {
                res = SC02_SAY_BAD_TOKEN;
                p = start;
                break;
            }
        } else {
            /* NAME or NAME.D: D (0..3) is this phoneme's duration, as the data book writes it ("HF.1 EH1.1 UH3.2") */
            uint8_t dur = s->dur;
            bool ok;
            int code;
            if (len > 2 && tok[len - 2] == '.') {
                if (tok[len - 1] < '0' || tok[len - 1] > '3') {
                    res = SC02_SAY_BAD_TOKEN;
                    p = start;
                    break;
                }
                dur = (uint8_t)(tok[len - 1] - '0');
                tok[len - 2] = 0;
            }
            code = sc02_phoneme_code(tok);
            if (code < 0) {
                res = SC02_SAY_BAD_TOKEN;
                p = start;
                break;
            }
            {
                uint8_t saved = s->dur;
                s->dur = dur;
                ok = sc02_seq_push(s, (unsigned)code);
                s->dur = saved;
            }
            if (!ok) {
                res = SC02_SAY_QUEUE_FULL;
                p = start;
                break;
            }
            npushed++;
        }
    }
    if (rest) *rest = p;
    if (pushed) *pushed = npushed;
    return res;
}

int sc02_seq_say(sc02_seq_t *s, const char *text)
{
    const char *rest;
    int pushed, idx = 0;
    const char *q;
    if (sc02_seq_say_ex(s, text, &rest, &pushed) == SC02_SAY_OK)
        return pushed;
    /* the index of the first token not taken: count the tokens before `rest` */
    for (q = text; q < rest; ) {
        while (q < rest && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n' || *q == ',')) q++;
        if (q >= rest) break;
        while (q < rest && !(*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n' || *q == ',')) q++;
        idx++;
    }
    return -(idx + 1);
}

/* ---- rendering ----------------------------------------------------------------------------------------------- */
static bool pop_row(sc02_seq_t *s, sc02_row_t *r)
{
    uint8_t h = s->head;
    if (h == LOAD_ACQ(&s->tail))
        return false;
    *r = s->q[h];
    STORE_REL(&s->head, (uint8_t)((h + 1) & MASK));
    s->silenced = false;                                 /* only the consumer touches `silenced` */
    return true;
}

/* As the data book's examples power the chip: attributes with CTL set, the mode in R0, then CTL clear. */
static void power_up(sc02_seq_t *s, const sc02_row_t *first)
{
    sc02_t *c = s->chip;
    sc02_set_tract(c, first->r[0] & 0x3Fu);              /* start in the first phoneme's shape, not from all-zero */
    sc02_write(c, 4, first->r[4]);
    sc02_write(c, 2, first->r[2]);
    sc02_write(c, 1, first->r[1]);
    sc02_write(c, 3, 0x80u | first->r[3]);
    sc02_write(c, 0, (unsigned)s->mode << 6);
    sc02_write(c, 3, first->r[3]);
    s->powered = true;
}

static void write_row(sc02_t *c, const sc02_row_t *r)
{
    sc02_write(c, 1, r->r[1]);
    sc02_write(c, 2, r->r[2]);
    sc02_write(c, 3, r->r[3]);
    sc02_write(c, 4, r->r[4]);
    sc02_write(c, 0, r->r[0]);                           /* the phoneme loads last */
}

void sc02_seq_interrupt(sc02_seq_t *s)
{
    s->cut_at = LOAD_ACQ(&s->tail);
    STORE_REL(&s->cut, (uint8_t)1);
}

void sc02_seq_apply_now(sc02_seq_t *s)
{
    sc02_row_t now = make_row(s, 0);
    uint8_t i;
    for (i = s->head; i != s->tail; i = (uint8_t)((i + 1) & MASK)) {     /* rows waiting: the new settings too */
        s->q[i].r[1] = now.r[1]; s->q[i].r[2] = now.r[2]; s->q[i].r[3] = now.r[3]; s->q[i].r[4] = now.r[4];
    }
    if (s->powered) {
        sc02_write(s->chip, 1, now.r[1]);
        sc02_write(s->chip, 2, now.r[2]);
        sc02_write(s->chip, 3, now.r[3]);
        sc02_write(s->chip, 4, now.r[4]);
    }
}

/* the consumer's side of sc02_seq_interrupt: drop the rows queued before it, start the next one now (or a pause) */
static void take_cut(sc02_seq_t *s)
{
    sc02_row_t row;
    STORE_REL(&s->cut, (uint8_t)0);
    STORE_REL(&s->head, s->cut_at);
    if (!s->powered) return;
    if (pop_row(s, &row)) write_row(s->chip, &row);
    else if (!s->silenced) { sc02_write(s->chip, 0, (3u << 6)); s->silenced = true; }
}

size_t sc02_seq_render_f32(sc02_seq_t *s, float *out, size_t n)
{
    size_t done = 0;
    if (LOAD_ACQ(&s->cut) && s->powered) take_cut(s);
    else if (LOAD_ACQ(&s->cut)) { STORE_REL(&s->cut, (uint8_t)0); STORE_REL(&s->head, s->cut_at); }
    while (done < n) {
        sc02_row_t row;
        if (!s->powered) {
            if (sc02_seq_pending(s) == 0) {              /* nothing to say yet: silence */
                memset(out + done, 0, (n - done) * sizeof(float));
                return n;
            }
            row = s->q[s->head];                         /* attributes from the first row; it is written below */
            power_up(s, &row);
        }
        done += sc02_render_until_request_f32(s->chip, out + done, n - done);
        if (done >= n)
            break;
        /* A/R: the chip wants the next phoneme */
        if (pop_row(s, &row)) {
            write_row(s->chip, &row);
        } else if (!s->silenced) {
            sc02_write(s->chip, 0, (3u << 6));           /* PA, to end the utterance cleanly */
            s->silenced = true;
        } else {
            done += sc02_render_f32(s->chip, out + done, n - done);   /* resting: A/R stays up, just run */
        }
    }
    return n;
}

size_t sc02_seq_render_i16(sc02_seq_t *s, int16_t *out, size_t n)
{
    float tmp[64];
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < 64 ? n - done : 64;
        sc02_seq_render_f32(s, tmp, k);
        sc02_f32_to_i16(s->chip, tmp, out + done, k);
        done += k;
    }
    return n;
}

bool sc02_seq_idle(const sc02_seq_t *s)
{
    return s->powered && s->silenced && sc02_seq_pending(s) == 0 && sc02_request(s->chip);
}
