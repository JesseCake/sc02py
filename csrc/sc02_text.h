/* sc02_text -- English text to SC-02 phonemes, small enough for a microcontroller.

   How a word is spoken:   your own lookup (optional)  ->  exception dictionary  ->  NRL letter-to-sound rules.
   The dictionary holds only words the rules get wrong (about 1,700 of the 5,000 commonest words by default, 19 KB); the rules
   (346 of them, ~7 KB) say everything else, so any string of letters gets some pronunciation.  Both are tables generated
   by gen_text_tables.py; the ARPAbet -> SC-02 choices are in sc02_map.py.  No heap, no globals, no state.

   Output is the text sc02_seq_say() reads:  "HF EH1 L OU PA ...".  Feed it word by word (sc02_text_next) so it never needs
   more than a small buffer, or all at once (sc02_text_to_phonemes).  Digits are spoken as numbers (up to 999,999,999;
   longer or zero-padded strings digit by digit, up to 12 decimals); & % @ + = are spoken; , ; : and . ! ? give pauses; anything else is skipped. */
#ifndef SC02_TEXT_H
#define SC02_TEXT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SC02_TEXT_BUF 1024  /* room sc02_text_next needs for any single token at the default gaps (the longest is a nine-digit
                                number with twelve decimals, about 900 characters) */

typedef struct {
    unsigned char word_gap;       /* PA phonemes after each word (default 1) */
    unsigned char comma_gap;      /* at , ; :  (default 2) */
    unsigned char sentence_gap;   /* at . ! ?  (default 4) */
    unsigned char dark_l;         /* 1 (default): an L after a vowel and not before one is LF, the chip's dark L */
    /* Optional: called with each lower-case word (letters and inner apostrophes, at most 30 of them) before the dictionary.
       Return an SC-02 phoneme string such as "V OU T R AE1 K S" to say the word that way, or NULL to carry on.
       The string must stay valid until the next call. */
    const char *(*user_lookup)(const char *word, void *ctx);
    void *user_ctx;
} sc02_text_cfg_t;

void sc02_text_cfg_init(sc02_text_cfg_t *cfg);   /* the defaults above; a NULL cfg anywhere below means the same */

/* Speak the next token (a word, a number or a pause) of *text and advance *text past it.
   Returns the number of characters written to out (NUL-terminated, no leading or trailing space), 0 at the end of the text
   (nothing written), or -1 if cap is too small (nothing consumed): give it SC02_TEXT_BUF bytes and that cannot happen. */
int sc02_text_next(const char **text, char *out, size_t cap, const sc02_text_cfg_t *cfg);

/* All of text at once, tokens separated by spaces.  Returns the length, or -1 if out is too small (out is then cut off). */
long sc02_text_to_phonemes(const char *text, char *out, size_t cap, const sc02_text_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
#endif
