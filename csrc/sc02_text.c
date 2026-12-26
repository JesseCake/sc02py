/* sc02_text.c -- see sc02_text.h.  The rule matcher follows NRL Report 7948 (Elovitz et al., 1976). */
#include <stdint.h>
#include <string.h>

#include "sc02_text.h"
#include "sc02_text_tables.h"   /* GENERATED: rules, dictionary, ARPA -> SC-02 map */

#define MAX_PH 64   /* phonemes kept per word */
#define SC02_TEXT_MAX_DECIMALS 12   /* decimal digits spoken after "point" */
#define SC02_TEXT_MAX_RAW 400       /* characters inside [ ] passed through; a longer block is skipped */

/* ---- output buffer ----------------------------------------------------------------------------------------------- */
/* the pitch plan for the word being spoken (semitones from the base pitch): see the intonation notes in sc02_map.py */
enum { FIN_NONE, FIN_FALL, FIN_RISE };
typedef struct { int B, P, fin, target; } plan_t;

typedef struct {
    char *p; size_t cap, len; int bad;
    sc02_text_state_t *st;   /* NULL: no intonation */
    plan_t pl;
    int emph, post;          /* this word is *emphasised*; it comes after an emphasised word in its sentence */
} ob_t;

static void ob_addn(ob_t *o, const char *s, size_t n)
{
    size_t sep = o->len ? 1 : 0;
    if (!n) return;
    if (o->len + sep + n + 1 > o->cap) { o->bad = 1; return; }
    if (sep) o->p[o->len++] = ' ';
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = 0;
}
static void ob_add(ob_t *o, const char *s) { ob_addn(o, s, strlen(s)); }
static void ob_gap(ob_t *o, unsigned n) { while (n--) ob_add(o, "PA"); }

#define NO_SEMI 127
static void ob_semi(ob_t *o, int v)                     /* "@semi=+3", unless the pitch is already there */
{
    char b[12], *q = b + 6;
    int a = v < 0 ? -v : v;
    if (!o->st || o->st->semi == v) return;
    memcpy(b, "@semi=", 6);
    if (v) *q++ = v < 0 ? '-' : '+';
    if (a >= 10) *q++ = (char)('0' + a / 10);
    *q++ = (char)('0' + a % 10);
    ob_addn(o, b, (size_t)(q - b));
    o->st->semi = (signed char)v;
}

/* ---- NRL rules --------------------------------------------------------------------------------------------------- */
#define IS_VOW(c)  ((c) == 'A' || (c) == 'E' || (c) == 'I' || (c) == 'O' || (c) == 'U' || (c) == 'Y')
#define IS_CON(c)  ((c) >= 'A' && (c) <= 'Z' && !IS_VOW(c))
#define IS_VCD(c)  ((c) == 'B' || (c) == 'D' || (c) == 'V' || (c) == 'G' || (c) == 'J' || (c) == 'L' || (c) == 'M' || \
                    (c) == 'N' || (c) == 'R' || (c) == 'W' || (c) == 'Z')
#define IS_FRONT(c) ((c) == 'E' || (c) == 'I' || (c) == 'Y')

static int left_ok(const char *pat, const char *t, const char *p)   /* t = start of the padded word, p = start of the match */
{
    const char *i = p - 1;
    for (int k = (int)strlen(pat) - 1; k >= 0; k--) {
        char c = pat[k];
        if (c == '#')      { if (i < t || !IS_VOW(*i)) return 0; i--; while (i >= t && IS_VOW(*i)) i--; }
        else if (c == ':') { while (i >= t && IS_CON(*i)) i--; }
        else if (c == '^') { if (i < t || !IS_CON(*i)) return 0; i--; }
        else if (c == '.') { if (i < t || !IS_VCD(*i)) return 0; i--; }
        else if (c == '+') { if (i < t || !IS_FRONT(*i)) return 0; i--; }
        else               { if (i < t || *i != c) return 0; i--; }
    }
    return 1;
}

static int right_ok(const char *pat, const char *i)
{
    for (; *pat; pat++) {
        char c = *pat;
        if (c == '#')      { if (!IS_VOW(*i)) return 0; i++; while (IS_VOW(*i)) i++; }
        else if (c == ':') { while (IS_CON(*i)) i++; }
        else if (c == '^') { if (!IS_CON(*i)) return 0; i++; }
        else if (c == '.') { if (!IS_VCD(*i)) return 0; i++; }
        else if (c == '+') { if (!IS_FRONT(*i)) return 0; i++; }
        else if (c == '%') {
            if      (!strncmp(i, "ELY", 3)) i += 3;
            else if (!strncmp(i, "ER", 2) || !strncmp(i, "ES", 2) || !strncmp(i, "ED", 2)) i += 2;
            else if (*i == 'E') i += 1;
            else if (!strncmp(i, "ING", 3)) i += 3;
            else return 0;
        }
        else               { if (*i != c) return 0; i++; }
    }
    return 1;
}

/* ---- stress for rule-spelled words: one vowel takes it (STRESS_SUFFIXES etc. in tools/sc02_map.py) -------------------- */
static int ends_with(const char *w, size_t wl, const char *suf)
{
    size_t sl = strlen(suf);
    if (sl > wl) return 0;
    for (size_t i = 0; i < sl; i++)
        if (w[wl - sl + i] != suf[i] - 32) return 0;            /* w is upper case, the tables lower case */
    return 1;
}

static int is_vowel_letter(char c) { return IS_VOW(c); }

/* w: the word's letters in upper case (wl of them); ph: its rule phonemes, none stressed yet */
static void mark_stress(const char *w, size_t wl, uint8_t *ph, int np)
{
    int vow[MAX_PH], full[MAX_PH], n = 0, nf = 0, k = -1, i;
    size_t base = wl;
    for (i = 0; i < np; i++)
        if (sc02_arpa_vowel[ph[i]]) {
            if (ph[i] != SC02_ARPA_AX) full[nf++] = n;
            vow[n++] = i;
        }
    if (!n) return;
    if (!nf) full[nf++] = 0;
    for (i = 0; i < SC02_N_STRESS_SUFFIX && k < 0; i++)
        if (ends_with(w, wl, sc02_stress_suffix[i]) && n >= sc02_stress_suffix_k[i]) k = n - sc02_stress_suffix_k[i];
    if (k < 0) {
        for (i = 0; i < SC02_N_NEUTRAL_SUFFIX; i++) {
            size_t sl = strlen(sc02_neutral_suffix[i]);
            if (ends_with(w, wl, sc02_neutral_suffix[i]) && wl > sl + 2) { base = wl - sl; break; }
        }
        for (i = 0; i < SC02_N_UNSTRESSED_PREFIX && k < 0; i++) {
            const char *pre = sc02_unstressed_prefix[i];
            size_t pl = strlen(pre), j;
            int match = base > pl + 2 && !is_vowel_letter(w[pl]) && n >= 2;
            for (j = 0; match && j < pl; j++) match = w[j] == pre[j] - 32;
            if (match) k = nf > 1 ? full[1] : full[0];
        }
    }
    if (k < 0) k = full[0];
    ph[vow[k]] |= 0x40;
}

/* word: lower- or upper-case letters and apostrophes (apostrophes are dropped).  Returns the phoneme count. */
static int rules_word(const char *word, uint8_t *ph)
{
    char t[40];
    size_t n = 1;
    int np = 0;
    const char *p;
    t[0] = ' ';
    for (; *word && n < 33; word++) {
        char c = *word;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c >= 'A' && c <= 'Z') t[n++] = c;
    }
    t[n] = ' '; t[n + 1] = 0;
    for (p = t + 1; p < t + n; ) {
        unsigned r, hit = 0;
        for (r = sc02_nrl_start[*p - 'A']; r < sc02_nrl_start[*p - 'A' + 1]; r++) {
            const sc02_nrl_rule_t *q = &sc02_nrl_rules[r];
            size_t ml = strlen(q->m);
            if (!strncmp(p, q->m, ml) && left_ok(q->l, t, p) && right_ok(q->r, p + ml)) {
                const unsigned char *o;
                for (o = (const unsigned char *)q->o; *o && np < MAX_PH; o++) {
                    unsigned idx = (unsigned)*o - 1;
                    if (np && !sc02_arpa_vowel[idx] && (ph[np - 1] & 0x3F) == idx) continue;   /* "apples": one P, not two */
                    ph[np++] = (uint8_t)idx;
                }
                p += ml; hit = 1; break;
            }
        }
        if (!hit) p++;
    }
    mark_stress(t + 1, n - 1, ph, np);
    return np;
}

/* ---- exception dictionary ---------------------------------------------------------------------------------------- */
/* entry: prefix length, suffix length, suffix letters, then one byte per phoneme: index | primary stress << 6 | (last ? 0x80 : 0),
   or 40 + the vowel's place in sc02_vowel_list for a secondary-stressed vowel.  Decoded: bit 6 stressed, bit 7 secondary. */
static int dict_word(const char *w, size_t wl, uint8_t *ph)
{
    unsigned k = (unsigned)(w[0] - 'a');
    const uint8_t *p, *end;
    char cur[32];
    if (k > 25 || wl > 31) return 0;
    p = sc02_dict + sc02_dict_first[k];
    end = sc02_dict + sc02_dict_first[k + 1];
    while (p < end) {
        unsigned pre = p[0], suf = p[1];
        size_t cl = pre + suf, m = cl < wl ? cl : wl;
        int c;
        memcpy(cur + pre, p + 2, suf);
        p += 2 + suf;
        c = memcmp(cur, w, m);
        if (!c) c = (cl > wl) - (cl < wl);
        if (c == 0) {
            int np = 0;
            do {
                unsigned low = *p & 0x3F;                 /* 40.. : a vowel with secondary stress (bits 6 and 7 set here) */
                ph[np++] = low >= 40 ? (uint8_t)(sc02_vowel_list[low - 40] | 0xC0) : (uint8_t)(*p & 0x7F);
            } while (!(*p++ & 0x80) && np < MAX_PH);
            return np;
        }
        if (c > 0) return 0;                          /* sorted: we are past it */
        while (!(*p++ & 0x80)) { }                    /* skip this entry's phonemes */
    }
    return 0;
}

/* ---- phonemes -> SC-02 names: for each phoneme the first map entry whose contexts all hold ---------------------------- */
static unsigned contexts(const uint8_t *ph, int n, int i, const sc02_text_cfg_t *cfg)
{
    int prv = i > 0 ? ph[i - 1] & 0x3F : -1, nxt = i + 1 < n ? ph[i + 1] & 0x3F : -1, nxt2 = i + 2 < n ? ph[i + 2] & 0x3F : -1;
    int coda_next = nxt2 < 0 || !sc02_arpa_vowel[nxt2];
    unsigned m = 0;
    if (i == 0) m |= SC02_CTX_START;
    if (i == n - 1) m |= SC02_CTX_FINAL;
    if (prv >= 0 && !sc02_arpa_vowel[prv]) m |= SC02_CTX_AFTER_CONS;
    if (prv == SC02_ARPA_S) m |= SC02_CTX_AFTER_S;
    if (prv == SC02_ARPA_ER) m |= SC02_CTX_AFTER_ER;
    if (nxt >= 0 && sc02_arpa_vowel[nxt]) m |= SC02_CTX_BEFORE_VOWEL;
    if (nxt >= 0 && sc02_arpa_voiceless[nxt]) m |= SC02_CTX_BEFORE_VOICELESS;
    if (nxt >= 0 && sc02_arpa_front[nxt]) m |= SC02_CTX_BEFORE_FRONT;
    if (nxt == SC02_ARPA_S) m |= SC02_CTX_BEFORE_S;
    if (nxt == SC02_ARPA_W) m |= SC02_CTX_BEFORE_W;
    if (nxt == SC02_ARPA_L) m |= SC02_CTX_BEFORE_L | (coda_next ? SC02_CTX_BEFORE_CODA_L : 0);
    if (nxt == SC02_ARPA_R && coda_next) m |= SC02_CTX_BEFORE_CODA_R;
    if (nxt < 0 || !sc02_arpa_vowel[nxt]) m |= SC02_CTX_CODA;
    if (cfg->dark_l) m |= SC02_CTX_DARK;
    if (nxt == SC02_ARPA_ER) m |= SC02_CTX_BEFORE_ER;
    if (nxt == SC02_ARPA_R) m |= SC02_CTX_BEFORE_R;
    if (nxt == SC02_ARPA_OW || nxt == SC02_ARPA_OY || nxt == SC02_ARPA_UH
        || (nxt == SC02_ARPA_AO && nxt2 == SC02_ARPA_R && (i + 3 >= n || !sc02_arpa_vowel[ph[i + 3] & 0x3F])))
        m |= SC02_CTX_BEFORE_ROUND;                    /* home, hood, horse: rounded lips (not hot or hall, which are open) */
    return m;
}

/* one map string, with the pitch moved to target partway through it: after its first phoneme, or by splitting a lone phoneme
   in two.  Only the last word of a sentence or phrase is split, and it is said longer, as speech slows at the end of one:
   X.0 -> X.1 X.1, X.1 -> X.1 X.2, X.2 -> X.2 X.2 (a several-phoneme string is lengthened before it gets here) */
static void say_split(ob_t *o, const char *s, int target)
{
    const char *sp = strchr(s, ' ');
    size_t n = strlen(s);
    if (sp) { ob_addn(o, s, (size_t)(sp - s)); ob_semi(o, target); ob_add(o, sp + 1); return; }
    if (n > 2 && s[n - 2] == '.' && s[n - 1] >= '0' && s[n - 1] <= '2') {
        static const char HALF[3][2] = {{'1', '1'}, {'1', '2'}, {'2', '2'}};
        char t[16];
        int d = s[n - 1] - '0';
        if (n < sizeof t) {
            memcpy(t, s, n + 1);
            t[n - 1] = HALF[d][0]; ob_add(o, t);
            ob_semi(o, target);
            t[n - 1] = HALF[d][1]; ob_add(o, t);
            return;
        }
    }
    ob_add(o, s);
    ob_semi(o, target);
}

/* flat: no accent (a function word, or a word inside a number) */
/* a map string with every duration one step longer (EH.2 -> EH.1, X.0 stays), and a lone X.0 followed by X.3 (it can't get
   longer itself): for the stressed vowel of an emphasised word, and of the last word of a sentence or phrase */
static const char *lengthen(const char *s, char *buf, size_t cap)
{
    size_t i, n = strlen(s);
    if (n >= cap) return s;
    memcpy(buf, s, n + 1);
    if (!strchr(s, ' ') && n > 2 && s[n - 2] == '.' && s[n - 1] == '0' && 2 * n + 1 < cap) {
        buf[n] = ' ';
        memcpy(buf + n + 1, s, n);
        buf[2 * n] = '3';
        buf[2 * n + 1] = 0;
        return buf;
    }
    for (i = 1; i + 1 <= n; i++)
        if (buf[i - 1] == '.' && buf[i] >= '1' && buf[i] <= '3' && (i + 1 == n || buf[i + 1] == ' ')) buf[i]--;
    return buf;
}

/* a map string with its long durations one step shorter (EH.0 -> EH.1, EH.1 -> EH.2; .2 and .3 stay, as anything under 50 ms
   can vanish): for the vowels of a small word ("and", "of", "to") inside a sentence, which CMUdict marks stressed but people
   say quickly.  Isolated words never get here, so tools/text_ref.py has no copy. */
static const char *shorten(const char *s, char *buf, size_t cap)
{
    size_t i, n = strlen(s);
    if (n >= cap) return s;
    memcpy(buf, s, n + 1);
    for (i = 1; i + 1 <= n; i++)
        if (buf[i - 1] == '.' && buf[i] >= '0' && buf[i] <= '1' && (i + 1 == n || buf[i + 1] == ' ')) buf[i]++;
    return buf;
}

static void say_phones(ob_t *o, const uint8_t *ph, int n, int flat, const sc02_text_cfg_t *cfg)
{
    signed char at[MAX_PH];
    int i, sv = -1, sv2 = -1, fv = -1, split = -1, split_to = 0;
    for (i = 0; i < n; i++) {
        at[i] = NO_SEMI;
        if (!sc02_arpa_vowel[ph[i] & 0x3F]) continue;
        if (fv < 0) fv = i;
        if ((ph[i] & 0xC0) == 0x40 && sv < 0) sv = i;                /* primary stress */
        if ((ph[i] & 0xC0) == 0xC0 && sv2 < 0) sv2 = i;              /* secondary */
    }
    if (sv < 0) sv = sv2 >= 0 ? sv2 : fv;
    if (o->st && n > 0) {
        const plan_t *p = &o->pl;
        int on, nv = -1;
        at[0] = (signed char)p->B;
        if (sv >= 0) {
            on = sv > 0 && !sc02_arpa_vowel[ph[sv - 1] & 0x3F] ? sv - 1 : sv;   /* the move starts on the consonant before */
            for (i = sv + 1; i < n && nv < 0; i++) if (sc02_arpa_vowel[ph[i] & 0x3F]) nv = i;
            if (p->fin == FIN_NONE) {
                if (!flat) { at[on] = (signed char)p->P; if (sv + 1 < n) at[sv + 1] = (signed char)p->B; }
            } else {
                at[on] = (signed char)(p->fin == FIN_FALL ? p->P : p->B);
                if (nv >= 0) at[sv + 1] = (signed char)p->target;            /* move over the syllables after it */
                else { split = sv; split_to = p->target; }                  /* or within the stressed vowel itself */
            }
        }
    }
    for (i = 0; i < n; i++) {
        unsigned idx = ph[i] & 0x3F, st = (ph[i] >> 6) & 1, have = contexts(ph, n, i, cfg), e;
        if (o->st && at[i] != NO_SEMI) ob_semi(o, at[i]);
        for (e = sc02_map_start[idx]; e < sc02_map_start[idx + 1]; e++)
            if ((have & sc02_map_entries[e].mask) == sc02_map_entries[e].mask) {
                const char *s = (st || !sc02_arpa_vowel[idx]) ? sc02_map_entries[e].s : sc02_map_entries[e].u;   /* consonants: always s */
                char lb[48];
                if (i == sv && (o->emph || (o->st && o->pl.fin != FIN_NONE)) && (i != split || strchr(s, ' ')))
                    s = lengthen(s, lb, sizeof lb);               /* a lone phoneme being split is lengthened by the split */
                else if (flat && o->st && o->pl.fin == FIN_NONE && sc02_arpa_vowel[idx])
                    s = shorten(s, lb, sizeof lb);                /* a small word inside a sentence: said quickly */
                if (i == split) say_split(o, s, split_to);
                else ob_add(o, s);
                break;
            }
    }
}

/* ---- words ------------------------------------------------------------------------------------------------------- */
static int in_list(const char *w, const char *const *list, int n)
{
    int i;
    for (i = 0; i < n; i++) if (!strcmp(w, list[i])) return 1;
    return 0;
}

static void say_word(ob_t *o, const char *w, size_t wl, int flat, const sc02_text_cfg_t *cfg)
{
    uint8_t ph[MAX_PH];
    int n;
    const char *u = cfg->user_lookup ? cfg->user_lookup(w, cfg->user_ctx) : NULL;
    if (u) { ob_semi(o, o->pl.B); ob_add(o, u); }
    else {
        n = dict_word(w, wl, ph);
        if (!n) n = rules_word(w, ph);
        say_phones(o, ph, n, flat, cfg);
    }
    ob_gap(o, cfg->word_gap);
}

static const char *const ONES[20] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                     "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
static const char *const TENS[10] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

#define MAX_NUM_WORDS 48
typedef struct { const char *w[MAX_NUM_WORDS]; int n; } words_t;
static void add_w(words_t *ws, const char *w) { if (ws->n < MAX_NUM_WORDS) ws->w[ws->n++] = w; }

static void below_1000(words_t *ws, unsigned v)
{
    if (v >= 100) { add_w(ws, ONES[v / 100]); add_w(ws, "hundred"); v %= 100; }
    if (v >= 20)  { add_w(ws, TENS[v / 10]); v %= 10; if (v) add_w(ws, ONES[v]); }
    else if (v)   add_w(ws, ONES[v]);
}

/* the words for the digits at *pp; consumes them (and a decimal part) */
static void number_words(words_t *ws, const char **pp)
{
    const char *s = *pp, *e = s;
    size_t n;
    ws->n = 0;
    while (*e >= '0' && *e <= '9') e++;
    n = (size_t)(e - s);
    if (n > 9 || (n > 1 && *s == '0')) {
        /* too long, or zero-padded: digit by digit.  At most 18 digits per token so the token stays bounded; a longer run
           is taken 9 at a time, always leaving 10 or more, so the rest is again read digit by digit. */
        if (n > 18) { e = s + (n - 10 < 9 ? n - 10 : 9); }
        for (; s < e; s++) add_w(ws, ONES[*s - '0']);
        if (*e >= '0' && *e <= '9') { *pp = e; return; }               /* more digits follow: the next token */
    } else {
        unsigned v = 0;
        for (; s < e; s++) v = v * 10 + (unsigned)(*s - '0');
        if (v == 0) add_w(ws, "zero");
        else {
            if (v >= 1000000) { below_1000(ws, v / 1000000); add_w(ws, "million"); v %= 1000000; }
            if (v >= 1000)    { below_1000(ws, v / 1000);    add_w(ws, "thousand"); v %= 1000; }
            if (v)            below_1000(ws, v);
        }
    }
    if (*e == '.' && e[1] >= '0' && e[1] <= '9') {                      /* 3.14 -> three point one four */
        int k = 0;
        add_w(ws, "point");
        for (e++; *e >= '0' && *e <= '9'; e++)
            if (k++ < SC02_TEXT_MAX_DECIMALS) add_w(ws, ONES[*e - '0']);   /* further decimals are skipped */
    }
    *pp = e;
}

/* ---- intonation -------------------------------------------------------------------------------------------------- */
static int is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

/* After a word: how many words follow it before the sentence ends (stopping at 6), the punctuation straight after it
   (',' for , ; :  '.' '!' '?'  'E' for the end of the text, 0 if another word comes first) and how the sentence ends
   (0 if not within those 6 words). */
static int look_ahead(const char *p, char *imm, char *endc)
{
    int k = 0, first = 1;
    *imm = 0; *endc = 0;
    for (;;) {
        char c = *p;
        if (!c || c == '.' || c == '!' || c == '?') {
            c = c ? c : 'E';
            if (first) *imm = c;
            *endc = c;
            return k;
        }
        if (c == ',' || c == ';' || c == ':') { if (first) *imm = ','; first = 0; p++; continue; }
        if (is_letter(c)) { while (is_letter(*p) || (*p == '\'' && is_letter(p[1]))) p++; }
        else if (is_digit(c)) { while (is_digit(*p) || (*p == '.' && is_digit(p[1]))) p++; }
        else if (c == '&' || c == '%' || c == '@' || c == '+' || c == '=') p++;
        else if (c == '[' && strchr(p, ']')) p = strchr(p, ']') + 1;
        else { p++; continue; }
        first = 0;
        if (++k >= 6) return k;
    }
}

static void make_plan(ob_t *o, const char *after, const sc02_text_cfg_t *cfg)
{
    int R = cfg->intonation, h = R / 2, q = (R + 2) / 4, T, k;
    char imm, endc;
    plan_t *p = &o->pl;
    if (!o->st) return;
    k = look_ahead(after, &imm, &endc);
    T = (h * (k < 5 ? k : 5) + 2) / 5;                     /* the top line: falls through the last five words */
    p->B = T - q;
    p->P = T + (endc == '!' || o->emph ? R : h);   /* "!" and *emphasis*: twice the accent */
    if (o->post && !o->emph) p->P = p->B;          /* after an emphasised word: no accents to the sentence's end */
    if (o->emph && p->fin == FIN_RISE && p->target < p->P) p->target = p->P;   /* an emphasised rise goes as high */
    if (!imm)             { p->fin = FIN_NONE; p->target = 0; }
    else if (imm == ',')  { p->fin = FIN_RISE; p->target = T + h; }
    else if (imm == '?' && !o->st->wh) { p->fin = FIN_RISE; p->target = R; }
    else                  { p->fin = FIN_FALL; p->target = -h; }
}

/* ---- public ------------------------------------------------------------------------------------------------------ */
void sc02_text_cfg_init(sc02_text_cfg_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->word_gap = 1; cfg->comma_gap = 2; cfg->sentence_gap = 4; cfg->dark_l = 1; cfg->intonation = 4;
}

static void say_symbol(ob_t *o, const char **s, const char *w, const sc02_text_cfg_t *cfg)
{
    (*s)++;
    if (o->st) o->st->mid = 1;
    make_plan(o, *s, cfg);
    say_word(o, w, strlen(w), 0, cfg);
}

int sc02_text_next_ex(const char **text, char *out, size_t cap, const sc02_text_cfg_t *cfg, sc02_text_state_t *st)
{
    sc02_text_cfg_t def;
    const char *s = *text;
    ob_t o;
    sc02_text_state_t keep;
    int emph_here = 0;                                         /* a '*' opened in this call (when there is no state) */
    if (!cfg) { sc02_text_cfg_init(&def); cfg = &def; }
    if (cap) out[0] = 0;
    memset(&o, 0, sizeof o);
    o.p = out; o.cap = cap;
    if (st) keep = *st;                                        /* restored if the token does not fit */
    if (st && cfg->intonation > 0) {
        o.st = st;
        if (!st->started) { st->semi = NO_SEMI; st->started = 1; }
    }
    for (;;) {
        char c = *s;
        if (o.bad) break;
        if (!c) { *text = s; return 0; }
        if (is_letter(c) || is_digit(c) || c == '&' || c == '%' || c == '@' || c == '+' || c == '=') {
            o.emph = st ? st->emph : emph_here;
            o.post = st && st->post && !o.emph;
        }
        if (c == '*') {                                        /* *emphasis*: a '*' before a word opens, after one closes */
            int opens = is_letter(s[1]) || is_digit(s[1]);
            if (st) {
                if (opens) st->emph = 1;
                else if (st->emph) { st->emph = 0; st->post = 1; }
            } else if (opens) emph_here = 1;
            s++;
            continue;
        }
        if (c == '[') {                                        /* [phonemes and @settings]: passed straight through */
            const char *e = strchr(s + 1, ']'), *q = s + 1;
            int phon = 0;
            if (!e) { s++; continue; }
            if ((size_t)(e - q) <= SC02_TEXT_MAX_RAW) {
                while (q < e) {
                    const char *t;
                    while (q < e && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r' || *q == ',')) q++;
                    t = q;
                    while (q < e && !(*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r' || *q == ',')) q++;
                    if (q > t) { ob_addn(&o, t, (size_t)(q - t)); if (*t != '@') phon = 1; }
                }
                if (phon) ob_gap(&o, cfg->word_gap);
                if (o.st) { o.st->semi = NO_SEMI; if (phon) o.st->mid = 1; }   /* it may have moved the pitch */
            }
            s = e + 1;
            if (o.len) break;
            continue;
        }
        if (is_letter(c)) {
            char w[32]; size_t n = 0;
            while (is_letter(*s) || (*s == '\'' && n && is_letter(s[1]))) {
                if (n < 30) { char d = *s; w[n++] = (d >= 'A' && d <= 'Z') ? (char)(d + 32) : d; }
                s++;
            }
            w[n] = 0;
            if (o.st && !o.st->mid) { o.st->mid = 1; o.st->wh = (unsigned char)in_list(w, sc02_wh_words, SC02_N_WH_WORDS); }
            make_plan(&o, s, cfg);
            say_word(&o, w, n, !o.emph && in_list(w, sc02_function_words, SC02_N_FUNCTION_WORDS), cfg);
            break;
        }
        if (is_digit(c)) {
            words_t ws;
            int i;
            if (o.st) o.st->mid = 1;
            number_words(&ws, &s);
            make_plan(&o, s, cfg);
            for (i = 0; i < ws.n; i++) {
                plan_t keep_pl = o.pl;
                if (i < ws.n - 1) o.pl.fin = FIN_NONE;         /* only the last word takes the token's ending */
                say_word(&o, ws.w[i], strlen(ws.w[i]), !o.emph && (i < ws.n - 1 || o.pl.fin == FIN_NONE), cfg);
                o.pl = keep_pl;
            }
            break;
        }
        if (c == ',' || c == ';' || c == ':') { ob_gap(&o, cfg->comma_gap); s++; if (o.len) break; continue; }
        if (c == '.' || c == '!' || c == '?') {
            if (o.st) o.st->mid = 0;
            if (st) { st->emph = 0; st->post = 0; }
            ob_gap(&o, cfg->sentence_gap); s++; if (o.len) break; continue;
        }
        if (c == '&') { say_symbol(&o, &s, "and", cfg); break; }
        if (c == '%') { say_symbol(&o, &s, "percent", cfg); break; }
        if (c == '@') { say_symbol(&o, &s, "at", cfg); break; }
        if (c == '+') { say_symbol(&o, &s, "plus", cfg); break; }
        if (c == '=') { say_symbol(&o, &s, "equals", cfg); break; }
        s++;                                                   /* space or anything else: skip */
    }
    if (o.bad) {                                               /* *text untouched: the caller can retry with more room */
        if (o.st) *st = keep;
        return -1;
    }
    *text = s;
    return (int)o.len;
}

int sc02_text_next(const char **text, char *out, size_t cap, const sc02_text_cfg_t *cfg)
{
    return sc02_text_next_ex(text, out, cap, cfg, NULL);
}

long sc02_text_to_phonemes(const char *text, char *out, size_t cap, const sc02_text_cfg_t *cfg)
{
    char tok[SC02_TEXT_BUF];
    size_t len = 0;
    int n;
    if (!cap) return -1;
    out[0] = 0;
    sc02_text_state_t st;
    memset(&st, 0, sizeof st);
    while ((n = sc02_text_next_ex(&text, tok, sizeof tok, cfg, &st)) > 0) {
        size_t sep = len ? 1 : 0;
        if (len + sep + (size_t)n + 1 > cap) return -1;
        if (sep) out[len++] = ' ';
        memcpy(out + len, tok, (size_t)n + 1);
        len += (size_t)n;
    }
    return n < 0 ? -1 : (long)len;
}
