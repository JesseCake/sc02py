/* sc02_seq -- a queue in front of the chip, so you can hand it phonemes instead of answering A/R yourself.

   The chip speaks one phoneme at a time and raises A/R when it wants the next.  The sequencer holds a small queue of
   register rows, writes the next row each time A/R rises, and renders the audio in between.  Push from wherever your
   input arrives (a UART handler, USB, a second core, plain code); call sc02_seq_render_* from your audio-fill loop.
   One producer and one consumer is safe without a lock; two of either is not.

   Input can be rows (full control) or text -- sc02_seq_say("@pitch=110 HF EH1 L OU") -- which is also the format to
   pipe over a serial link from another computer or microcontroller. */
#ifndef SC02_SEQ_H
#define SC02_SEQ_H

#include "sc02.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SC02_SEQ_DEPTH
#define SC02_SEQ_DEPTH 64 /* rows queued; a power of two, at most 128 */
#endif

typedef struct {
    uint8_t r[5]; /* values for R0..R4.  Written R1, R2, R3, R4, then R0 (the phoneme load) last. */
} sc02_row_t;

typedef struct {
    sc02_t *chip;
    sc02_attrs_t attrs;  /* the settings rows are built from; change them between sc02_seq_push calls */
    uint8_t dur;         /* DR1 DR0 for pushed phonemes: 0 longest (4 frames) .. 3 shortest (1 frame); default 2 */
    uint8_t mode;        /* 1..3 */
    bool powered;
    bool silenced;       /* a PA has been written to end the utterance (render side only) */
    volatile uint8_t head, tail;
    volatile uint8_t cut, cut_at; /* sc02_seq_interrupt: drop rows before cut_at at the next render */
    float base_hz;       /* the pitch @semi counts from: the last @pitch (or the initial pitch) */
    uint8_t base_bank;   /* R2 bit 3 (inflection bit 11) for @pitch/@semi: they never change it, see apply_setting */
    sc02_row_t q[SC02_SEQ_DEPTH];
} sc02_seq_t;

/* attrs may be NULL for: rate 10 (the data sheet's typical "A"), articulation 5, full amplitude, tone 0xE4, pitch about 100 Hz.  mode 0 means 3. */
void sc02_seq_init(sc02_seq_t *s, sc02_t *chip, unsigned mode, const sc02_attrs_t *attrs);

/* Queue one row / one phoneme (built from attrs and dur).  false if the queue is full: render, then retry. */
bool sc02_seq_push_row(sc02_seq_t *s, const sc02_row_t *row);
bool sc02_seq_push(sc02_seq_t *s, unsigned phoneme);

/* Text: whitespace-separated tokens, each a phoneme name ("HF", "EH1", ":A", case-insensitive), optionally with its own
   duration as the data book writes it ("EH1.1": DR bits 0..3, overriding @dur for that phoneme only), or a setting
     @rate=0..15   @artic=0..7   @amp=0..15   @tone=0..255   @dur=0..3   @pitch=<Hz, decimals allowed>   @r1=<byte>  @r2=<0..15>
     @semi=<-36..36>  pitch in semitones from the last @pitch (+3 three up, -2 two down, 0 back to it, +0.5): what the text
                      layer's intonation writes, so a later @pitch moves the whole tune
     @glide=0..7      how fast the chip glides to a new pitch (R1 bits 2..0; 0 slowest).  @pitch sets it for you, so glides
                      sound the same at any pitch (the chip's own speed in semitones doubles with the pitch); write @glide
                      after @pitch to choose your own
   Settings apply to the phonemes after them.  Commas count as spaces. */
typedef enum {
    SC02_SAY_OK = 0,
    SC02_SAY_BAD_TOKEN = 1,   /* an unknown phoneme or a malformed / out-of-range setting */
    SC02_SAY_QUEUE_FULL = 2   /* the queue filled: render some audio, then call again with *rest */
} sc02_say_result_t;

/* Takes as much of text as it can.  *rest (may be NULL) is set to the first token not taken (the end of text when all
   was taken); *pushed (may be NULL) gets the number of phonemes queued by this call.  Settings before a failing
   token have already taken effect; a failing token has not. */
sc02_say_result_t sc02_seq_say_ex(sc02_seq_t *s, const char *text, const char **rest, int *pushed);
/* The simple form: returns the number of phonemes queued if all of text was taken, else -(index of the first token
   not taken + 1). */
int sc02_seq_say(sc02_seq_t *s, const char *text);

size_t sc02_seq_pending(const sc02_seq_t *s);   /* rows queued, not yet written to the chip */
size_t sc02_seq_space(const sc02_seq_t *s);
/* The queue is empty and the last phoneme has finished: the utterance is over (the chip rests on PA). */
bool sc02_seq_idle(const sc02_seq_t *s);

/* Cut off what is playing: rows queued so far are dropped, and at the next render the next row pushed after this call
   starts at once (not when the current phoneme ends); if none has been pushed by then, a pause starts at once.  For a
   new note while a word is still sounding (interrupt, then push the new word), or for a gate's note-off (interrupt
   alone).  Safe from the producer's side. */
void sc02_seq_interrupt(sc02_seq_t *s);

/* Apply the current attrs (after "@rate=..." or "@semi=..." with no phonemes) to the sound playing now and to every row
   still queued, not just to phonemes pushed from here on.  For live controls: a mod wheel on the rate, pitch bend.
   Call it from the thread that renders (it touches the queue and writes the chip). */
void sc02_seq_apply_now(sc02_seq_t *s);

/* Render exactly n samples.  Feeds the chip from the queue whenever A/R rises, rests on PA when the queue runs dry,
   and returns silence until the first push. */
size_t sc02_seq_render_f32(sc02_seq_t *s, float *out, size_t n);
size_t sc02_seq_render_i16(sc02_seq_t *s, int16_t *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
