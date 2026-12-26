/* sc02 -- a Votrax SC-02 / Silicon Systems SSI-263 voice as a small C library.

   A float, no-malloc port of the chip model in tgeczy/ssi263-speech (MIT, Tamas Geczy), with the reference's
   default parameters frozen in.  It reimplements what the chip does; it does not emulate any CPU or board.

   Three ways to use it, from lowest to highest level:

     1. sc02_*         the chip.  Write its five registers, watch A/R, pull audio.   (this header)
     2. sc02_seq_*     a sequencer.  Queue register rows or phoneme names; it feeds the chip whenever
                       A/R asks and renders.  Bridge UART/USB/SPI/another core into the queue.   (sc02_seq.h)
     3. your own       a text-to-phoneme stage in front of 2.  The chip knows phonemes, never words.

   Threading: one sc02_t is not re-entrant.  Call everything on it from one context (e.g. the audio-fill loop),
   or guard it; a queue between contexts is what sc02_seq is for. */
#ifndef SC02_H
#define SC02_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Output oversampling of the host-rate stage (reference: 4, a 193-tap FIR).  2 halves that stage's cost at some
   cost in fidelity; it is a build-time choice because it sizes the state. */
#ifndef SC02_OVERSAMPLE
#define SC02_OVERSAMPLE 4
#endif
#define SC02_FIR_TAPS (48 * SC02_OVERSAMPLE + 1)

/* The chip's state lives in a caller-owned block, so a static sc02_t needs no heap.  sc02.c checks at compile
   time that the real state fits. */
#define SC02_STATE_BYTES (768 + 12 * SC02_FIR_TAPS)
typedef union {
    uint64_t align_;
    uint8_t bytes_[SC02_STATE_BYTES];
} sc02_t;

typedef struct {
    uint32_t out_rate_hz; /* audio rate you will play at, e.g. 22050 (required) */
    uint32_t xck_hz;      /* the chip's master clock; 0 = 1 MHz (the reference's, what the old firmwares use) */
    bool strict_ar;       /* false (default): the reference's model, which asserts A/R early before a stop's end
                             and holds the host's writes until the stop finishes -- best sound, but not how a
                             plain bus host would see the chip.  true: A/R only at the phoneme's end, writes
                             always land at once (see "strict_ar" in README.md for what that costs). */
    float pcm_gain;       /* multiplies the float output in sc02_render_i16; 0 = default (SC02_DEFAULT_PCM_GAIN) */
} sc02_config_t;

#define SC02_DEFAULT_PCM_GAIN 1.0f

void sc02_init(sc02_t *c, const sc02_config_t *cfg);

/* Register write, as on the bus.  reg = RS2..RS0: 0 = R0 (DR1 DR0 + phoneme 5..0), 1 = R1, 2 = R2 (rate + pitch low
   bits), 3 = R3 (CTL power-down, articulation, amplitude), 4..7 = R4 (filter frequency, the "tone").
   Power-up: write R4, R2, R1 and R3 with CTL set (bit 7), then R0 with the mode in DR1 DR0 (1..3; 3 = full
   inflection, what the Votrax-era firmwares use), then R3 with CTL clear.  sc02_power_on() does this. */
void sc02_write(sc02_t *c, unsigned reg, unsigned value);
unsigned sc02_read_reg(const sc02_t *c, unsigned reg); /* last value written, 0..4 */

/* A/R is asserted (the real pin is active low): the phoneme just finished and the chip wants the next one.
   Always false in mode 0 and while powered down. */
bool sc02_request(const sc02_t *c);

/* Retune the master clock (a variable-oscillator host).  A phoneme already playing keeps its length. */
void sc02_set_xck(sc02_t *c, uint32_t xck_hz);
/* Host feature, not chip behaviour: the next pitch change lands at once instead of gliding. */
void sc02_set_snap_pitch(sc02_t *c, bool on);
/* Host feature, not chip behaviour: put the vocal tract (F1, F2, F3, nasal) straight into a phoneme's shape, as if it had
   been sounding.  For a cold start: the model powers up with every formant at 0, and a first phoneme then glides up from
   there for ~65 ms through a low F3, which is R's colour ("I" heard as "rye").  The sequencer calls this with the first
   phoneme as it powers the chip up.  Loudness and the phoneme playing are untouched. */
void sc02_set_tract(sc02_t *c, unsigned phoneme);
/* Host feature, not chip behaviour: a lowpass on the output, for the duller sound of the boards and speakers these chips
   were heard through (the model itself is bright, up to the output's own limit).  hz is the cutoff (-6 dB; it falls 24 dB an
   octave above it); 2500-4000 sounds like an old cabinet or toy.  0 turns it off (the default).  Takes effect at once. */
void sc02_set_lowpass(sc02_t *c, float hz);
/* Host feature, not chip behaviour: a bass boost.  The chip's voice is a click per pitch period with very little energy at
   the pitch itself, so even low pitches sound thin; this lifts everything below about 300 Hz by db (0 = off, the default; at
   most 24; 6-12 is plenty) and turns the whole down by half as much so the loudest moments stay about as loud. */
void sc02_set_bass(sc02_t *c, float db);
/* Filter-clock ticks run so far (wraps at 2^32), for timestamping A/R. */
uint32_t sc02_ticks(const sc02_t *c);

/* Render exactly n samples at out_rate_hz.  Float is the model's native output (peaks well under 1.0);
   i16 applies pcm_gain, clips and scales. */
size_t sc02_render_f32(sc02_t *c, float *out, size_t n);
size_t sc02_render_i16(sc02_t *c, int16_t *out, size_t n);
/* Up to n samples, stopping early at the first filter-clock tick where A/R is asserted; returns how many were
   written.  This is how a host that answers A/R runs the chip: render until it asks, write, repeat. */
size_t sc02_render_until_request_f32(sc02_t *c, float *out, size_t n);
size_t sc02_render_until_request_i16(sc02_t *c, int16_t *out, size_t n);

/* Convert float output to 16-bit PCM exactly as sc02_render_i16 does (pcm_gain, clip, scale). */
void sc02_f32_to_i16(const sc02_t *c, const float *in, int16_t *out, size_t n);

/* The 64 phoneme codes, by the data book's names ("PA", "E", "E1", ... "LB").  Code 0 is PA, the pause. */
const char *sc02_phoneme_name(unsigned code);   /* NULL if code > 63 */
int sc02_phoneme_code(const char *name);        /* case-insensitive; -1 if unknown */

/* Convenience: the power-up sequence with the given attributes, ready for phonemes.  mode 1..3. */
typedef struct {
    uint8_t rate;  /* 0..15, R2 bits 7..4: higher = faster (frame = 4096 (16 - rate) / XCK) */
    uint8_t artic; /* 0..7,  R3 bits 6..4: how fast the articulation transitions run */
    uint8_t amp;   /* 0..15, R3 bits 3..0 */
    uint8_t tone;  /* 0..255, R4: filter frequency; fc = XCK / (2 (256 - tone)); 0xE4 = the firmwares' default */
    uint8_t r1;    /* R1: in mode 3 bits 7..3 = pitch (x64), bits 2..0 = pitch glide rate; see sc02_pitch_regs */
    uint8_t r2lo;  /* R2 bits 3..0: pitch bit 11 (bit 3) and pitch bits 2..0; see sc02_pitch_regs */
} sc02_attrs_t;

void sc02_power_on(sc02_t *c, unsigned mode, const sc02_attrs_t *a);

/* Pick R1 / R2-low-bits for a pitch near hz in mode 3 (F0 = XCK / (8 (4096 - I)), I = bit11*2048 + (R1>>3)*64 +
   (R2 & 7)).  The chip's own pitch steps are about a semitone near 100 Hz.  Returns the pitch you actually get. */
float sc02_pitch_regs(const sc02_t *c, float hz, uint8_t *r1, uint8_t *r2lo);
/* The other way: the mode-3 pitch in Hz that R1 and R2's low bits ask for. */
float sc02_regs_pitch(const sc02_t *c, uint8_t r1, uint8_t r2lo);

#ifdef __cplusplus
}
#endif
#endif
