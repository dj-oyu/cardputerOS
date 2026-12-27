/* CHIMERA for CardputerOS: kanji to kana with accents. See ch_dic.h.
 *
 * The words are found as MeCab does: of all ways to cut a sentence into words of the dictionary, the one with the least sum of
 * the words' costs and those of every two neighbours. The words are joined into accent phrases, and their accents combined, by
 * the rules of the dictionary (Open JTalk's). */
#include "ch_dic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define PAGE 4096u
#define PAGES 384 /* 1.5 MB: enough that a sentence reads no page twice */
#define MAX_TEXT 768  /* bytes of a sentence */
#define MAX_NODES 12000
#define MAX_WORDS 256

/* the kinds of words, as mkdic.py numbers them */
enum {
    NOUN = 1, ADJECTIVE = 1 << 1, VERB = 1 << 2, ADVERB = 1 << 3, CONJUNCTION = 1 << 4, ADNOMINAL = 1 << 5, PARTICLE = 1 << 6,
    AUXILIARY = 1 << 7, PREFIX = 1 << 8, SYMBOL = 1 << 9, INTERJECTION = 1 << 10, FILLER = 1 << 11, SUFFIX = 1 << 12,
    NA_STEM = 1 << 13, ADVERBIAL = 1 << 14, SAHEN = 1 << 15, DEPENDENT = 1 << 16, CONNECTIVE = 1 << 17, NUMBER = 1 << 18,
    COUNTER = 1 << 19, RENYO = 1 << 20, FAMILY = 1 << 21, GIVEN = 1 << 22, COMMON = 1 << 23,
};

struct ch_dic {
    ch_dic_reader read;
    void *ctx;
    uint32_t size, trie, n_units, tokens, n_tokens, sounds, n_sounds, costs, n, noun;
    uint32_t *classes;
    char *rules;
    const char *rule[256];
    bool failed;
    uint32_t page[PAGES]; /* 1 + its number */
    uint8_t (*cache)[PAGE];
};

typedef struct {
    uint16_t left, right;
    int16_t cost;
    uint8_t accent, moras;
    uint32_t sounds; /* and the rule, << 24 */
} token;

typedef struct {
    token t;
    int32_t total, before; /* the best way to its end; the node before on it */
    int32_t next;          /* the next one ending at the same place */
    uint16_t from, len;    /* len 0: the end */
    bool known;
} node;

/* ================================================================ the file */

static void get(ch_dic *d, uint32_t off, void *to, uint32_t n)
{
    uint8_t *out = to;
    while (n) {
        uint32_t p = off / PAGE, in = off % PAGE, k = PAGE - in < n ? PAGE - in : n, at = p % PAGES;
        if (d->page[at] != p + 1) {
            uint32_t left = p * PAGE < d->size ? d->size - p * PAGE : 0;
            d->page[at] = 0;
            memset(d->cache[at], 0, PAGE);
            if (!left || !d->read(d->ctx, p * PAGE, d->cache[at], left < PAGE ? left : PAGE)) {
                d->failed = true;
                memset(out, 0, n);
                return;
            }
            d->page[at] = p + 1;
        }
        memcpy(out, d->cache[at] + in, k);
        out += k;
        off += k;
        n -= k;
    }
}

void ch_dic_close(ch_dic *d)
{
    if (!d)
        return;
    free(d->classes);
    free(d->rules);
    free(d->cache);
    free(d);
}

ch_dic *ch_dic_open(ch_dic_reader read, void *ctx, uint32_t size)
{
    uint32_t h[14];
    ch_dic *d = calloc(1, sizeof(*d));
    if (!d || size < 64)
        goto bad;
    d->read = read;
    d->ctx = ctx;
    d->size = size;
    if (!(d->cache = malloc(PAGES * PAGE)))
        goto bad;
    get(d, 0, h, sizeof(h));
    if (d->failed || memcmp(h, "CJD1", 4))
        goto bad;
    for (int i = 1; i < 13; i += 2)
        if (h[i] > size || h[i + 1] > size - h[i])
            goto bad;
    d->trie = h[1];
    d->n_units = h[2] / 8;
    d->tokens = h[3];
    d->n_tokens = h[4] / 12;
    d->sounds = h[5];
    d->n_sounds = h[6];
    d->costs = h[11];
    d->n = h[13];
    if (!d->n || d->n > 8192 || h[8] != d->n * 4 || h[12] != d->n * d->n * 2 || !h[10] || h[10] > 1 << 16 || !d->n_units)
        goto bad;
    d->classes = malloc(h[8]);
    d->rules = malloc(h[10]);
    if (!d->classes || !d->rules)
        goto bad;
    get(d, h[7], d->classes, h[8]);
    get(d, h[9], d->rules, h[10]);
    if (d->failed || d->rules[h[10] - 1])
        goto bad;
    int k = 0;
    for (uint32_t at = 0; at < h[10] && k < 256; at += (uint32_t)strlen(d->rules + at) + 1)
        d->rule[k++] = d->rules + at;
    while (k < 256)
        d->rule[k++] = "*";
    while (d->noun < d->n && !(d->classes[d->noun] & COMMON))
        d->noun++;
    if (d->noun < d->n)
        return d;
bad:
    ch_dic_close(d);
    return NULL;
}

/* ================================================================ characters */

static uint32_t utf8(const char *s, int *len)
{
    const uint8_t *p = (const uint8_t *)s;
    int n = p[0] < 0x80 ? 1 : p[0] < 0xc0 ? 0 : p[0] < 0xe0 ? 2 : p[0] < 0xf0 ? 3 : p[0] < 0xf8 ? 4 : 0;
    uint32_t c = n < 2 ? p[0] : p[0] & (0x7fu >> n);
    *len = 1;
    if (!n)
        return 0xfffd;
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80)
            return 0xfffd;
        c = c << 6 | (p[i] & 0x3f);
    }
    *len = n;
    return c;
}

static int put_utf8(char *out, uint32_t c)
{
    if (c < 0x80)
        return out[0] = (char)c, 1;
    if (c < 0x800)
        return out[0] = (char)(0xc0 | c >> 6), out[1] = (char)(0x80 | (c & 0x3f)), 2;
    if (c < 0x10000) {
        out[0] = (char)(0xe0 | c >> 12);
        out[1] = (char)(0x80 | (c >> 6 & 0x3f));
        out[2] = (char)(0x80 | (c & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | c >> 18);
    out[1] = (char)(0x80 | (c >> 12 & 0x3f));
    out[2] = (char)(0x80 | (c >> 6 & 0x3f));
    out[3] = (char)(0x80 | (c & 0x3f));
    return 4;
}

static bool hiragana(uint32_t c)
{
    return c >= 0x3041 && c <= 0x3096;
}
static bool katakana(uint32_t c)
{
    return (c >= 0x30a1 && c <= 0x30f6) || c == 0x30fc;
}

/* ================================================================ words */

typedef struct {
    ch_dic *d;
    const char *s;
    int len, n;
    node *v;
    int32_t ends[MAX_TEXT + 1]; /* the nodes that end there; -1: none */
} lattice;

static int32_t link_cost(ch_dic *d, uint32_t right, uint32_t left)
{
    int16_t c;
    if (right >= d->n || left >= d->n)
        return 30000;
    get(d, d->costs + 2 * (right + d->n * left), &c, 2);
    return c;
}

static void place(lattice *l, int from, int len, token t, bool known)
{
    if (l->n == MAX_NODES)
        return;
    node *q = &l->v[l->n];
    int32_t best = INT32_MAX, before = -1;
    for (int32_t i = l->ends[from]; i >= 0; i = l->v[i].next) {
        int32_t c = l->v[i].total + link_cost(l->d, l->v[i].t.right, t.left);
        if (c < best) {
            best = c;
            before = i;
        }
    }
    if (before < 0)
        return;
    *q = (node){.t = t, .total = best + t.cost, .before = before, .from = (uint16_t)from, .len = (uint16_t)len, .known = known};
    q->next = l->ends[from + len];
    l->ends[from + len] = l->n++;
}

/* every word of the dictionary that begins at from; false: none */
static bool look_up(lattice *l, int from)
{
    ch_dic *d = l->d;
    struct {
        int32_t base;
        uint32_t check;
    } u;
    bool any = false;
    get(d, d->trie, &u, 8);
    uint32_t b = (uint32_t)u.base;
    for (int i = from;; i++) {
        if (b >= d->n_units)
            break;
        get(d, d->trie + 8 * b, &u, 8);
        if (u.check == b && u.base < 0 && i > from) {
            uint32_t value = (uint32_t)(-(u.base + 1)), first = value >> 8;
            for (uint32_t k = 0; k < (value & 0xff) && first + k < d->n_tokens; k++) {
                token t;
                get(d, d->tokens + 12 * (first + k), &t, sizeof(t));
                place(l, from, i - from, t, true);
                any = true;
            }
        }
        if (i == l->len)
            break;
        uint32_t p = b + (uint8_t)l->s[i] + 1;
        if (p >= d->n_units)
            break;
        get(d, d->trie + 8 * p, &u, 8);
        if (u.check != b)
            break;
        b = (uint32_t)u.base;
    }
    return any;
}

typedef struct {
    uint32_t class;
    char kana[96]; /* the sounds, as in the file */
    int accent, moras;
    const char *rule;
    const char *text;
    int len;
    int joins; /* 1, 0: joins the word before, or not; -1: by the rules */
} word;

/* ア.. -> the file's byte, 0: not kana */
static uint8_t kana_byte(uint32_t c)
{
    if (hiragana(c))
        c += 0x60;
    return katakana(c) ? (uint8_t)(c - 0x30a0) : 0;
}

static bool small(uint8_t k) /* ァィゥェォャュョヮ: part of the mora before */
{
    return k == 1 || k == 3 || k == 5 || k == 7 || k == 9 || k == 0x43 || k == 0x45 || k == 0x47 || k == 0x4e;
}

static int count_moras(const char *kana)
{
    int n = 0;
    for (; *kana; kana++)
        n += (uint8_t)*kana < 0x60 && !small((uint8_t)*kana);
    return n;
}

/* the best words for the sentence; their number, < 0: failed */
static int cut(lattice *l, word *out, int max, int *unread)
{
    ch_dic *d = l->d;
    memset(l->ends, 0xff, sizeof(l->ends));
    l->v[0] = (node){.before = -1, .next = -1};
    l->n = 1;
    l->ends[0] = 0;
    for (int at = 0, k; at < l->len; at += k) {
        uint32_t c = utf8(l->s + at, &k);
        if (l->ends[at] < 0)
            continue;
        bool any = look_up(l, at);
        if (any && !katakana(c))
            continue;
        /* not in the dictionary: katakana to their end as one noun, else a character */
        int len = k;
        token t = {(uint16_t)d->noun, (uint16_t)d->noun, 12000, 0, 0, 0};
        if (katakana(c)) {
            for (int m; at + len < l->len && katakana(utf8(l->s + at + len, &m)); len += m)
                ;
            t.cost = 9500;
        }
        place(l, at, len, t, false);
    }
    int32_t best = INT32_MAX, end = -1;
    for (int32_t i = l->ends[l->len]; i >= 0; i = l->v[i].next) {
        int32_t c = l->v[i].total + link_cost(d, l->v[i].t.right, 0);
        if (c < best) {
            best = c;
            end = i;
        }
    }
    if (end < 0 || d->failed)
        return -1;
    int n = 0, w = 0;
    for (int32_t i = end; i > 0; i = l->v[i].before)
        n++;
    if (n > max)
        return -1;
    w = n;
    for (int32_t i = end; i > 0; i = l->v[i].before) {
        const node *q = &l->v[i];
        word *o = &out[--w];
        memset(o, 0, sizeof(*o));
        o->text = l->s + q->from;
        o->len = q->len;
        o->class = d->classes[q->t.left < d->n ? q->t.left : 0];
        o->joins = -1;
        if (q->known) {
            uint32_t s = q->t.sounds & 0xffffff;
            uint32_t len = s < d->n_sounds ? d->n_sounds - s : 0;
            get(d, d->sounds + s, o->kana, len < sizeof(o->kana) - 1 ? len : sizeof(o->kana) - 1);
            o->accent = q->t.accent;
            o->rule = d->rule[q->t.sounds >> 24];
        } else {
            int k = 0;
            for (int at = 0, m; at < q->len; at += m) {
                uint8_t b = kana_byte(utf8(o->text + at, &m));
                if (b && k < COUNT(o->kana) - 1)
                    o->kana[k++] = (char)b;
            }
            if (!k)
                ++*unread;
            o->rule = "C1";
            int moras = count_moras(o->kana);
            o->accent = moras > 3 ? moras - 2 : moras ? 1 : 0; /* as most borrowed words */
        }
        o->moras = count_moras(o->kana);
    }
    return d->failed ? -1 : n;
}

/* ================================================================ accents */

static bool is(const word *w, const char *text)
{
    return w->len == (int)strlen(text) && !memcmp(w->text, text, (size_t)w->len);
}

/* does b join the accent phrase of a? The rules in the dictionary's documentation; a later one overrules */
static bool joins(const word *a, const word *b)
{
    uint32_t p = a->class, c = b->class;
    const uint32_t ALONE = ADVERB | CONJUNCTION | ADNOMINAL, WITH = PARTICLE | AUXILIARY;
    bool te = (p & CONNECTIVE) && (is(a, "て") || is(a, "で"));
    bool j = true;
    if ((p & ADJECTIVE) && (c & NOUN))
        j = false;
    if ((p & NOUN) && (p & NA_STEM) && (c & NOUN))
        j = false;
    if ((p & VERB) && (c & (ADJECTIVE | NOUN)))
        j = false;
    if ((p | c) & ALONE)
        j = false;
    if ((p & NOUN && p & ADVERBIAL) || (c & NOUN && c & ADVERBIAL))
        j = false;
    if (c & WITH)
        j = true;
    if ((p & WITH) && !(c & WITH))
        j = false;
    if ((p & SUFFIX) && (c & NOUN))
        j = false;
    if ((c & ADJECTIVE) && (c & DEPENDENT) && (((p & (VERB | ADJECTIVE)) && (p & RENYO)) || te))
        j = true;
    if ((c & VERB) && (c & DEPENDENT) && (((p & VERB) && (p & RENYO)) || ((p & NOUN) && (p & SAHEN))))
        j = true;
    if ((p & NOUN) && ((c & (VERB | ADJECTIVE)) || ((c & NOUN) && (c & NA_STEM))))
        j = false;
    if ((p | c) & SYMBOL)
        j = false;
    if (c & PREFIX)
        j = false;
    if ((p & FAMILY) && (c & NOUN))
        j = false;
    if ((p & NOUN) && (c & GIVEN))
        j = false;
    if (c & SUFFIX)
        j = true;
    return j;
}

/* The accent of a phrase of m moras with accent a when w joins it after a word of class p. Rules: "C1".., or for each kind of
 * word before "動詞%F2@1/...". */
static int combine(int a, int m, const word *w, uint32_t p)
{
    static const struct {
        const char *name;
        uint32_t class;
    } KIND[] = {{"動詞", VERB | AUXILIARY | INTERJECTION}, {"形容詞", ADJECTIVE}, {"名詞", NOUN}, {"助詞", PARTICLE}};
    const char *r = w->rule;
    int add = 0;
    if (strchr(r, '%')) {
        const char *found = NULL;
        for (int i = 0; i < COUNT(KIND); i++)
            if (p & KIND[i].class)
                for (const char *s = r; s; s = strchr(s, '/'), s = s ? s + 1 : NULL) {
                    size_t n = strlen(KIND[i].name);
                    if (!strncmp(s, KIND[i].name, n) && s[n] == '%') {
                        found = s + n + 1;
                        break;
                    }
                }
        if (!found)
            return a;
        r = found;
        if (r[0] && r[1] && r[2] == '@')
            add = atoi(r + 3);
    }
    switch (r[0]) {
    case 'F':
        switch (r[1]) {
        case '2':
            return a ? a : m + add;
        case '3':
            return a ? m + add : a;
        case '4':
            return m + add;
        case '5':
            return 0;
        }
        return a;
    case 'C':
        switch (r[1]) {
        case '1':
            return w->accent ? m + w->accent : w->class & SUFFIX ? a : 0;
        case '2':
            return m + 1;
        case '3':
            return m;
        case '4':
            return 0;
        }
        return a;
    case 'P':
        if (r[1] == '1' && r[2] == '4')
            return w->accent ? m + w->accent : a;
        if (r[1] == '6')
            return 0;
        return w->accent ? m + w->accent : r[1] == '2' ? m + 1 : 0;
    }
    return a;
}

/* ================================================================ numbers */

static const char *const DIGITS[] = {"〇", "一", "二", "三", "四", "五", "六", "七", "八", "九"};

/* Digits at p, wide or not -> kanji; the bytes taken. "12800" 一万二千八百, "3.5" 三点五, "090" 〇九〇 */
static int digits(const char *p, char *out)
{
    static const char *const POWER[] = {"", "十", "百", "千"}, *const BIG[] = {"", "万", "億", "兆"};
    char d[17];
    int n = 0, at = 0, k;
    *out = 0;
    for (;;) {
        uint32_t c = utf8(p + at, &k), after;
        if (c == ',' && n) { /* 12,800 */
            int k2, i = 0;
            for (int q = at + 1; i < 4 && (after = utf8(p + q, &k2), after >= '0' && after <= '9'); q += k2)
                i++;
            if (i != 3)
                break;
            at++;
            continue;
        }
        c = c >= 0xff10 && c <= 0xff19 ? c - 0xfee0 : c;
        if (c < '0' || c > '9')
            break;
        if (n == 16)
            break;
        d[n++] = (char)(c - '0');
        at += k;
    }
    if (n > 1 && d[0] == 0) {
        for (int i = 0; i < n; i++)
            strcat(out, DIGITS[(int)d[i]]);
    } else if (n == 1 && !d[0]) {
        strcat(out, DIGITS[0]);
    } else {
        bool any = false; /* in this group of four */
        for (int i = 0; i < n; i++) {
            int place = (n - 1 - i) % 4, big = (n - 1 - i) / 4;
            if (d[i]) {
                if (d[i] > 1 || !place || (place == 3 && big))
                    strcat(out, DIGITS[(int)d[i]]);
                strcat(out, POWER[place]);
                any = true;
            }
            if (!place) {
                if (any)
                    strcat(out, BIG[big]);
                any = false;
            }
        }
    }
    uint32_t c = utf8(p + at, &k);
    int k2;
    uint32_t next = c ? utf8(p + at + k, &k2) : 0;
    if (n && (c == '.' || c == 0xff0e) && ((next >= '0' && next <= '9') || (next >= 0xff10 && next <= 0xff19))) {
        strcat(out, "点");
        for (at += k; n < 32; n++, at += k) {
            c = utf8(p + at, &k);
            c = c >= 0xff10 && c <= 0xff19 ? c - 0xfee0 : c;
            if (c < '0' || c > '9')
                break;
            strcat(out, DIGITS[c - '0']);
        }
    }
    return at;
}

/* katakana with ' for the accent -> a word's sounds */
static void set_kana(word *w, const char *kana)
{
    int n = 0, k;
    w->accent = 0;
    for (const char *p = kana; *p; p += k) {
        uint32_t c = utf8(p, &k);
        w->kana[n] = 0;
        if (c == '\'')
            w->accent = count_moras(w->kana);
        else
            w->kana[n++] = (char)(c - 0x30a0);
    }
    w->kana[n] = 0;
    w->moras = count_moras(w->kana);
}

/* the digit 1..9 of a word, 10 十, 100 百, 1000 千, 10000 for 万 and more; -1: something else */
static int value(const word *w)
{
    if (!(w->class & NUMBER) && !is(w, "万"))
        return -1;
    for (int i = 0; i < 10; i++)
        if (is(w, DIGITS[i]))
            return i;
    return is(w, "十") ? 10 : is(w, "百") ? 100 : is(w, "千") ? 1000 : is(w, "万") || is(w, "億") || is(w, "兆") ? 10000 : -1;
}

/* the last sound of a number changes before some counters: iti, roku, hati, zyuu, hyaku */
static bool shorten(word *w, int last)
{
    int n = (int)strlen(w->kana);
    if (last != 1 && last != 6 && last != 8 && last != 10 && last != 100)
        return false;
    if (n < 2)
        return false;
    w->kana[n - 1] = 0x23; /* ッ */
    return true;
}

static void count(word *w, word *c, int last, bool alone)
{
    static const struct {
        const char *counter;
        int last;
        bool alone; /* only for the number itself */
        const char *kana;
    } SPECIAL[] = { /* the last digit's word before the counter */
        {"人", 4, 0, "ヨ"}, {"時", 4, 0, "ヨ"}, {"年", 4, 0, "ヨ"}, {"円", 4, 0, "ヨ"}, {"時間", 4, 0, "ヨ"}, {"月", 4, 0, "シ"},
        {"時", 7, 0, "シチ"}, {"月", 7, 0, "シチ"}, {"日", 7, 0, "シチ"}, {"時", 9, 0, "ク"}, {"時間", 9, 0, "ク"}, {"月", 9, 0, "ク"},
    }, WHOLE[] = { /* the number and the counter in one */
        {"人", 1, 1, "ヒト'リ"}, {"人", 2, 1, "フタリ'"}, {"日", 1, 1, "ツイタチ'"}, {"日", 2, 1, "フツカ"}, {"日", 3, 1, "ミッカ"},
        {"日", 4, 0, "ヨッカ"}, {"日", 5, 1, "イツカ"}, {"日", 6, 1, "ムイカ"}, {"日", 7, 1, "ナノカ"}, {"日", 8, 1, "ヨーカ"},
        {"日", 9, 1, "ココノカ"}, {"日", 10, 1, "トーカ"},
    };
    for (int i = 0; i < COUNT(WHOLE); i++)
        if (is(c, WHOLE[i].counter) && last == WHOLE[i].last && (alone || !WHOLE[i].alone)) {
            set_kana(w, WHOLE[i].kana);
            c->kana[0] = 0;
            c->moras = 0;
            c->joins = 1;
            return;
        }
    for (int i = 0; i < COUNT(SPECIAL); i++)
        if (is(c, SPECIAL[i].counter) && last == SPECIAL[i].last)
            set_kana(w, SPECIAL[i].kana);
    c->joins = 1;
    uint8_t k = (uint8_t)c->kana[0];
    bool h = k == 0x2f || k == 0x32 || k == 0x35 || k == 0x38 || k == 0x3b, p = k == 0x31 || k == 0x34 || k == 0x37 || k == 0x3a || k == 0x3d;
    bool ka = k >= 0x0b && k <= 0x13 && k % 2, sa = k >= 0x15 && k <= 0x1d && k % 2;
    bool ta = k == 0x1f || k == 0x21 || k == 0x24 || k == 0x26 || k == 0x28, three = last == 3 || last == 1000 || last == 10000;
    if (h) {
        bool minutes = is(c, "分") || is(c, "泊") || is(c, "発");
        if (shorten(w, last) || (minutes && (last == 3 || last == 4)))
            c->kana[0] += 2;
        else if (three && (is(c, "本") || is(c, "匹") || is(c, "杯")))
            c->kana[0] += 1;
    } else if (ka && (last != 100 || k == 0x0b)) {
        shorten(w, last);
        if (last == 3 && is(c, "階"))
            c->kana[0] += 1;
    } else if ((sa || ta) && last != 6 && last != 100) {
        shorten(w, last);
    } else if (p && (last == 8 || last == 10)) {
        shorten(w, last);
    }
}

/* the words of a number read together: 三百 is not サンヒャク */
static int numbers(word *w, int n)
{
    static const char *const READ[3][9] = {
        {"ジュ'ー", "ニ'ジュー", "サ'ンジュー", "ヨ'ンジュー", "ゴジュ'ー", "ロクジュ'ー", "ナナ'ジュー", "ハチジュ'ー", "キュ'ージュー"},
        {"ヒャク'", "ニ'ヒャク", "サ'ンビャク", "ヨ'ンヒャク", "ゴヒャク'", "ロッピャク'", "ナナ'ヒャク", "ハッピャク'", "キュ'ーヒャク"},
        {"セ'ン", "ニセ'ン", "サンゼ'ン", "ヨンセ'ン", "ゴセ'ン", "ロクセ'ン", "ナナセ'ン", "ハッセ'ン", "キューセ'ン"}};
    for (int i = 0; i < n;) {
        int v = value(&w[i]), from = i, last = v;
        if (v < 0) {
            i++;
            continue;
        }
        const word *p = i ? &w[i - 1] : NULL; /* a number begins a phrase, but not after a prefix ("the first") */
        int begin = p && (is(p, "約") || ((p->class & NOUN) && !(p->class & NUMBER))) ? 0 : -1;
        bool powers = false, twenty = false; /* anything but digits in a row */
        for (int k = i; k < n && value(&w[k]) >= 0; k++)
            powers |= value(&w[k]) >= 10;
        while (i < n && (v = value(&w[i])) >= 0) {
            int next = i + 1 < n ? value(&w[i + 1]) : -1;
            bool pair = v > 0 && v < 10 && next >= 10 && next <= 1000;
            last = v;
            if (pair || (v >= 10 && v <= 1000)) {
                last = pair ? next : v;
                set_kana(&w[i], READ[last == 10 ? 0 : last == 100 ? 1 : 2][pair ? v - 1 : 0]);
                twenty = pair && v == 2 && next == 10;
                if (pair) {
                    w[i].len += w[i + 1].len;
                    memmove(&w[i + 1], &w[i + 2], (size_t)(n - i - 2) * sizeof(*w));
                    n--;
                }
                w[i].class |= NUMBER;
                w[i].joins = i > from ? 0 : begin;
            } else if (v == 10000) {
                set_kana(&w[i], is(&w[i], "万") ? "マ'ン" : is(&w[i], "億") ? "オ'ク" : "チョ'ー");
                if (is(&w[i], "兆") && i > from)
                    shorten(&w[i - 1], value(&w[i - 1]));
                w[i].rule = "C1";
                w[i].joins = i > from ? 1 : begin;
            } else {
                if (!v)
                    set_kana(&w[i], "ゼ'ロ");
                w[i].joins = i == from ? begin : powers ? 0 : 1;
            }
            i++;
        }
        if (i == n)
            break;
        if ((w[i].class & COUNTER) || is(&w[i], "時間") || is(&w[i], "パーセント") || is(&w[i], "分")) {
            if (twenty && last == 10 && i - from == 1 && is(&w[i], "日")) {
                set_kana(&w[i - 1], "ハツカ");
                w[i].kana[0] = 0;
                w[i].moras = 0;
                w[i].joins = 1;
            } else {
                count(&w[i - 1], &w[i], last, i - from == 1);
            }
        } else if (is(&w[i], "点") && i + 1 < n && value(&w[i + 1]) >= 0) { /* 三点五 */
            if (last == 0)
                set_kana(&w[i - 1], "レー");
            set_kana(&w[i], "テン");
            shorten(&w[i - 1], last == 1 || last == 8 || last == 10 ? last : 0);
            w[i].joins = 1;
            w[i].rule = "C3";
        }
    }
    return n;
}

/* ================================================================ a sentence */

typedef struct {
    char *out;
    int n, size;
} text;

static void put(text *t, const char *s)
{
    int n = (int)strlen(s);
    if (t->n + n < t->size)
        memcpy(t->out + t->n, s, (size_t)n + 1);
    t->n += n;
}

/* the kana of a phrase with its accent */
static void put_phrase(text *t, const char *kana, int accent)
{
    int m = 0;
    for (const char *k = kana; *k;) {
        const char *e = k + 1;
        while (*e && small((uint8_t)*e))
            e++;
        if ((uint8_t)*k >= 0x60) {
            k++;
            continue;
        }
        if ((uint8_t)*e == 0x60)
            put(t, "_");
        for (; k < e; k++) {
            char c[5] = {0};
            put_utf8(c, 0x30a0u + (uint8_t)*k);
            put(t, c);
        }
        if (++m == accent)
            put(t, "'");
    }
}

static void speak(text *t, word *w, int n)
{
    char kana[512];
    int len = 0, accent = 0, moras = 0;
    bool open = false;
    for (int i = 0; i <= n; i++) {
        const word *q = i < n ? &w[i] : NULL;
        if (q && !q->moras)
            continue; /* brackets and such; but the phrase ends */
        const word *p = i ? &w[i - 1] : NULL;
        while (p > w && !p->moras && p->joins == 1)
            p--;
        if (!q || !p || !p->moras || !(q->joins >= 0 ? q->joins : joins(p, q))) {
            if (moras) {
                if (open)
                    put(t, "/");
                put_phrase(t, kana, accent);
                open = true;
            }
            if (!q)
                break;
            len = moras = 0;
            accent = q->accent;
        } else {
            accent = combine(accent, moras, q, p->class);
        }
        int k = (int)strlen(q->kana);
        if (len + k >= COUNT(kana))
            k = COUNT(kana) - 1 - len;
        memcpy(kana + len, q->kana, (size_t)k);
        kana[len += k] = 0;
        moras += q->moras;
    }
}

/* what comes from words that the dictionary counts as one, and what depends on the word after */
static int refine(word *w, int n, int max)
{
    for (int i = 0; i < n; i++) {
        char *more = strchr(w[i].kana, 0x61);
        if (more) { /* two words in one */
            if (n < max) {
                memmove(&w[i + 2], &w[i + 1], (size_t)(n - i - 1) * sizeof(*w));
                n++;
                w[i + 1] = w[i];
                w[i + 1].accent = more[1] ? (uint8_t)more[1] - 0x70 : 0;
                size_t rest = more[1] ? strlen(more + 2) : 0;
                memmove(w[i + 1].kana, w[i + 1].kana + (more - w[i].kana) + (more[1] ? 2 : 1), rest + 1);
                w[i + 1].moras = count_moras(w[i + 1].kana);
                w[i + 1].joins = 0;
            }
            *more = 0;
            w[i].moras = count_moras(w[i].kana);
        }
        if (i && is(&w[i], "う") && (w[i].class & AUXILIARY) && (w[i - 1].class & (VERB | AUXILIARY)) && w[i - 1].moras)
            strcpy(w[i].kana, "\x5c"); /* ー */
    }
    return n;
}

static int sentence(lattice *l, word *w, const char *s, int len, text *t, int *unread)
{
    l->s = s;
    l->len = len;
    int n = cut(l, w, MAX_WORDS - 8, unread);
    if (n < 0)
        return -1;
    speak(t, w, numbers(w, refine(w, n, MAX_WORDS)));
    return 0;
}

int ch_dic_kana(ch_dic *d, const char *in, char *out, int size)
{
    text t = {out, 0, size};
    int unread = 0, r = 0, n = 0;
    lattice *l = malloc(sizeof(*l));
    word *w = malloc(sizeof(*w) * MAX_WORDS);
    node *v = malloc(sizeof(*v) * MAX_NODES);
    char *s = malloc(MAX_TEXT + 8);
    if (size > 0)
        *out = 0;
    d->failed = false;
    if (!l || !w || !v || !s || size < 1) {
        r = -1;
        goto done;
    }
    l->d = d;
    l->v = v;
    for (const char *p = in; !r;) {
        int k;
        uint32_t c = *p ? utf8(p, &k) : 0;
        const char *pause = NULL;
        if (c == 0x3001 || c == ',' || c == 0xff0c || c == '\n')
            pause = "、";
        else if (c == 0x3002 || c == '.' || c == 0xff0e || c == '!' || c == 0xff01)
            pause = "。";
        else if (c == '?' || c == 0xff1f)
            pause = "？";
        if (!c || pause || n > MAX_TEXT - 200) {
            if (n)
                r = sentence(l, w, s, n, &t, &unread);
            n = 0;
            if (pause && t.n)
                put(&t, pause);
            if (!c)
                break;
            if (pause) {
                p += k;
                continue;
            }
        }
        if ((c >= '0' && c <= '9') || (c >= 0xff10 && c <= 0xff19)) {
            char kanji[160];
            p += digits(p, kanji);
            size_t m = strlen(kanji);
            if (n + m > MAX_TEXT - 1)
                m = 0;
            memcpy(s + n, kanji, m);
            n += (int)m;
            continue;
        }
        if (c > ' ' && c < 0x7f)
            c += 0xfee0; /* the dictionary has the wide ones */
        if (c > ' ')
            n += put_utf8(s + n, c);
        p += k;
    }
done:
    free(l);
    free(w);
    free(v);
    free(s);
    return r || d->failed || t.n >= size ? -1 : unread;
}
