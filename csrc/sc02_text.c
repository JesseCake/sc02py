/* sc02_text.c -- see sc02_text.h.  The rule matcher follows NRL Report 7948 (Elovitz et al., 1976). */
#include <stdint.h>
#include <string.h>

#include "sc02_text.h"
#include "sc02_text_tables.h"   /* GENERATED: rules, dictionary, ARPA -> SC-02 map */

#define MAX_PH 64   /* phonemes kept per word */
#define SC02_TEXT_MAX_DECIMALS 12   /* decimal digits spoken after "point" */

/* ---- output buffer ----------------------------------------------------------------------------------------------- */
typedef struct { char *p; size_t cap, len; int bad; } ob_t;

static void ob_add(ob_t *o, const char *s)
{
    size_t n = strlen(s), sep = o->len ? 1 : 0;
    if (!n) return;
    if (o->len + sep + n + 1 > o->cap) { o->bad = 1; return; }
    if (sep) o->p[o->len++] = ' ';
    memcpy(o->p + o->len, s, n);
    o->len += n;
    o->p[o->len] = 0;
}
static void ob_gap(ob_t *o, unsigned n) { while (n--) ob_add(o, "PA"); }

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
/* entry: prefix length, suffix length, suffix letters, then one byte per phoneme: index | stress << 6 | (last ? 0x80 : 0) */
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
            do { ph[np++] = (uint8_t)(*p & 0x7F); } while (!(*p++ & 0x80) && np < MAX_PH);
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
    return m;
}

static void say_phones(ob_t *o, const uint8_t *ph, int n, const sc02_text_cfg_t *cfg)
{
    int i;
    for (i = 0; i < n; i++) {
        unsigned idx = ph[i] & 0x3F, st = (ph[i] >> 6) & 1, have = contexts(ph, n, i, cfg), e;
        for (e = sc02_map_start[idx]; e < sc02_map_start[idx + 1]; e++)
            if ((have & sc02_map_entries[e].mask) == sc02_map_entries[e].mask) {
                ob_add(o, (st || !sc02_arpa_vowel[idx]) ? sc02_map_entries[e].s : sc02_map_entries[e].u);   /* consonants: always s */
                break;
            }
    }
}

/* ---- words ------------------------------------------------------------------------------------------------------- */
static void say_word(ob_t *o, const char *w, size_t wl, const sc02_text_cfg_t *cfg)
{
    uint8_t ph[MAX_PH];
    int n;
    const char *u = cfg->user_lookup ? cfg->user_lookup(w, cfg->user_ctx) : NULL;
    if (u) ob_add(o, u);
    else {
        n = dict_word(w, wl, ph);
        if (!n) n = rules_word(w, ph);
        say_phones(o, ph, n, cfg);
    }
    ob_gap(o, cfg->word_gap);
}
static void say_lit(ob_t *o, const char *w, const sc02_text_cfg_t *cfg) { say_word(o, w, strlen(w), cfg); }

static const char *const ONES[20] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                     "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
static const char *const TENS[10] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

static void say_below_1000(ob_t *o, unsigned v, const sc02_text_cfg_t *cfg)
{
    if (v >= 100) { say_lit(o, ONES[v / 100], cfg); say_lit(o, "hundred", cfg); v %= 100; }
    if (v >= 20)  { say_lit(o, TENS[v / 10], cfg); v %= 10; if (v) say_lit(o, ONES[v], cfg); }
    else if (v)   say_lit(o, ONES[v], cfg);
}

/* digits at *pp; consumes them (and a decimal part) */
static void say_number(ob_t *o, const char **pp, const sc02_text_cfg_t *cfg)
{
    const char *s = *pp, *e = s;
    size_t n;
    while (*e >= '0' && *e <= '9') e++;
    n = (size_t)(e - s);
    if (n > 9 || (n > 1 && *s == '0')) {
        /* too long, or zero-padded: digit by digit.  At most 18 digits per token so the token stays bounded; a longer run
           is taken 9 at a time, always leaving 10 or more, so the rest is again read digit by digit. */
        if (n > 18) { e = s + (n - 10 < 9 ? n - 10 : 9); }
        for (; s < e; s++) say_lit(o, ONES[*s - '0'], cfg);
        if (*e >= '0' && *e <= '9') { *pp = e; return; }               /* more digits follow: the next token */
    } else {
        unsigned v = 0;
        for (; s < e; s++) v = v * 10 + (unsigned)(*s - '0');
        if (v == 0) say_lit(o, "zero", cfg);
        else {
            if (v >= 1000000) { say_below_1000(o, v / 1000000, cfg); say_lit(o, "million", cfg); v %= 1000000; }
            if (v >= 1000)    { say_below_1000(o, v / 1000, cfg);    say_lit(o, "thousand", cfg); v %= 1000; }
            if (v)            say_below_1000(o, v, cfg);
        }
    }
    if (*e == '.' && e[1] >= '0' && e[1] <= '9') {                      /* 3.14 -> three point one four */
        int k = 0;
        say_lit(o, "point", cfg);
        for (e++; *e >= '0' && *e <= '9'; e++)
            if (k++ < SC02_TEXT_MAX_DECIMALS) say_lit(o, ONES[*e - '0'], cfg);   /* further decimals are skipped */
    }
    *pp = e;
}

/* ---- public ------------------------------------------------------------------------------------------------------ */
void sc02_text_cfg_init(sc02_text_cfg_t *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->word_gap = 1; cfg->comma_gap = 2; cfg->sentence_gap = 4; cfg->dark_l = 1;
}

static int is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

int sc02_text_next(const char **text, char *out, size_t cap, const sc02_text_cfg_t *cfg)
{
    sc02_text_cfg_t def;
    const char *s = *text;
    ob_t o;
    if (!cfg) { sc02_text_cfg_init(&def); cfg = &def; }
    if (cap) out[0] = 0;
    o.p = out; o.cap = cap; o.len = 0; o.bad = 0;
    for (;;) {
        char c = *s;
        if (o.bad) return -1;
        if (!c) { *text = s; return 0; }
        if (is_letter(c)) {
            char w[32]; size_t n = 0;
            while (is_letter(*s) || (*s == '\'' && n && is_letter(s[1]))) {
                if (n < 30) { char d = *s; w[n++] = (d >= 'A' && d <= 'Z') ? (char)(d + 32) : d; }
                s++;
            }
            w[n] = 0;
            say_word(&o, w, n, cfg);
            break;
        }
        if (c >= '0' && c <= '9') { say_number(&o, &s, cfg); break; }
        if (c == ',' || c == ';' || c == ':') { ob_gap(&o, cfg->comma_gap); s++; if (o.len) break; continue; }
        if (c == '.' || c == '!' || c == '?') { ob_gap(&o, cfg->sentence_gap); s++; if (o.len) break; continue; }
        if (c == '&') { say_lit(&o, "and", cfg); s++; break; }
        if (c == '%') { say_lit(&o, "percent", cfg); s++; break; }
        if (c == '@') { say_lit(&o, "at", cfg); s++; break; }
        if (c == '+') { say_lit(&o, "plus", cfg); s++; break; }
        if (c == '=') { say_lit(&o, "equals", cfg); s++; break; }
        s++;                                                   /* space or anything else: skip */
    }
    if (o.bad) return -1;                                      /* *text untouched: the caller can retry with more room */
    *text = s;
    return (int)o.len;
}

long sc02_text_to_phonemes(const char *text, char *out, size_t cap, const sc02_text_cfg_t *cfg)
{
    char tok[SC02_TEXT_BUF];
    size_t len = 0;
    int n;
    if (!cap) return -1;
    out[0] = 0;
    while ((n = sc02_text_next(&text, tok, sizeof tok, cfg)) > 0) {
        size_t sep = len ? 1 : 0;
        if (len + sep + (size_t)n + 1 > cap) return -1;
        if (sep) out[len++] = ' ';
        memcpy(out + len, tok, (size_t)n + 1);
        len += (size_t)n;
    }
    return n < 0 ? -1 : (long)len;
}
