/* CHIMERA for CardputerOS: reading text, English and Japanese kana (see ch_sing.h).
 * Ported to C from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge; see LICENSE-chimera.txt).
 *
 * English words come from CMUdict (the built-in part, or a whole one) or from letter-to-sound rules. Kana are read one
 * mora per syllable, as sung in Japanese; upstream only sings them, the timing of spoken kana here is this port's own. */
#include "ch_ja.h"
#include "ch_sing.h"

#include <stdlib.h>

/* ================================================================ English */

static const char *g_dict;

void ch_text_dict(const char *text)
{
    g_dict = text;
}

static bool vowel_ipa(const char *s)
{
    static const char *const V[] = {"ɑ", "æ", "ʌ", "ə",  "ɔ", "aʊ", "aɪ", "ɛ", "ɝ",
                                    "ɚ", "eɪ", "ɪ", "i", "oʊ", "ɔɪ", "ʊ", "u"};
    for (int i = 0; i < CH_COUNT(V); i++)
        if (ch_is(V[i], s))
            return true;
    return false;
}

static void push(ch_segs *out, const char *ipa, int stress)
{
    ch_seg s = ch_seg_new(ipa);
    s.stress = (int8_t)stress;
    ch_segs_add(out, s);
}

/* ARPAbet, up to the end of the line */
static void from_arpabet(const char *p, ch_segs *out)
{
    static const char *const T[][2] = {
        {"AA", "ɑ"}, {"AE", "æ"},  {"AH", "ʌ"}, {"AO", "ɔ"},  {"AW", "aʊ"}, {"AY", "aɪ"}, {"EH", "ɛ"},  {"ER", "ɝ"},
        {"EY", "eɪ"}, {"IH", "ɪ"}, {"IY", "i"}, {"OW", "oʊ"}, {"OY", "ɔɪ"}, {"UH", "ʊ"},  {"UW", "u"},  {"B", "b"},
        {"CH", "tʃ"}, {"D", "d"},  {"DH", "ð"}, {"F", "f"},   {"G", "g"},   {"HH", "h"},  {"JH", "dʒ"}, {"K", "k"},
        {"L", "l"},   {"M", "m"},  {"N", "n"},  {"NG", "ŋ"},  {"P", "p"},   {"R", "ɹ"},   {"S", "s"},   {"SH", "ʃ"},
        {"T", "t"},   {"TH", "θ"}, {"V", "v"},  {"W", "w"},   {"Y", "j"},   {"Z", "z"},   {"ZH", "ʒ"},
    };
    while (*p && *p != '\n' && *p != '\r') {
        int n = (int)strcspn(p, " \r\n"), stress = 0, l = n;
        if (l && p[l - 1] >= '0' && p[l - 1] <= '2')
            stress = p[--l] - '0';
        for (int i = 0; l && i < CH_COUNT(T); i++)
            if ((int)strlen(T[i][0]) == l && !memcmp(T[i][0], p, (size_t)l)) {
                const char *ipa = T[i][1];
                if (!stress && ch_is(ipa, "ʌ"))
                    ipa = "ə";
                if (!stress && ch_is(ipa, "ɝ"))
                    ipa = "ɚ";
                push(out, ipa, vowel_ipa(ipa) ? stress : 0);
            }
        p += n;
        while (*p == ' ')
            p++;
    }
}

/* a word's phones, or NULL */
static const char *look_up(const char *w, int n)
{
    static const char *const HOMOGRAPHS[][2] = {{"wind", "W IH1 N D"},   {"read", "R IY1 D"},     {"live", "L IH1 V"},
                                                {"lead", "L IY1 D"},     {"close", "K L OW1 Z"}, {"wound", "W UW1 N D"}};
    for (int i = 0; i < CH_COUNT(HOMOGRAPHS); i++)
        if ((int)strlen(HOMOGRAPHS[i][0]) == n && !memcmp(HOMOGRAPHS[i][0], w, (size_t)n))
            return HOMOGRAPHS[i][1];
    for (int i = 0; i < ch_n_words; i++)
        if (!strncmp(ch_words[i], w, (size_t)n) && ch_words[i][n] == '\t')
            return ch_words[i] + n + 1;
    for (const char *p = g_dict; p && n > 0; p++) {
        if (!strncmp(p, w, (size_t)n) && p[n] == '\t')
            return p + n + 1;
        p = strchr(p, '\n');
        if (!p)
            break;
    }
    return NULL;
}

/* letter-to-sound rules, tried in order: before, letters, after, phones. '#' the word's edge, 'V' a vowel letter,
 * 'C' a consonant letter */
static const char *const RULES[][4] = {
    {"", "tion", "", "ʃ ə n"}, {"", "sion", "", "ʒ ə n"}, {"", "ture", "", "tʃ ɚ"}, {"", "ough", "#", "oʊ"},
    {"", "augh", "", "ɔ"},     {"", "igh", "", "aɪ"},     {"", "eigh", "", "eɪ"},   {"", "tch", "", "tʃ"},
    {"", "dge", "", "dʒ"},     {"", "sch", "", "s k"},    {"", "ch", "", "tʃ"},     {"", "sh", "", "ʃ"},
    {"", "th", "", "θ"},       {"", "ph", "", "f"},       {"", "wh", "", "w"},      {"", "ck", "", "k"},
    {"", "ng", "#", "ŋ"},      {"", "ng", "", "ŋ g"},     {"", "qu", "", "k w"},    {"#", "kn", "", "n"},
    {"#", "wr", "", "ɹ"},      {"", "gh", "", ""},        {"", "ee", "", "i"},      {"", "ea", "", "i"},
    {"", "oo", "", "u"},       {"", "ou", "", "aʊ"},      {"", "ow", "#", "oʊ"},    {"", "ow", "", "aʊ"},
    {"", "oi", "", "ɔɪ"},      {"", "oy", "", "ɔɪ"},      {"", "ai", "", "eɪ"},     {"", "ay", "", "eɪ"},
    {"", "au", "", "ɔ"},       {"", "aw", "", "ɔ"},       {"", "ie", "#", "aɪ"},    {"", "ie", "", "i"},
    {"", "ei", "", "eɪ"},      {"", "ey", "#", "i"},      {"", "oa", "", "oʊ"},     {"", "ue", "#", "u"},
    {"", "er", "#", "ɚ"},      {"", "er", "C", "ɝ"},      {"", "ir", "", "ɝ"},      {"", "ur", "", "ɝ"},
    {"", "or", "", "ɔ ɹ"},     {"", "ar", "", "ɑ ɹ"},     {"", "le", "#", "ə ɫ"},   {"", "ed", "#", "d"},
    {"", "es", "#", "z"},      {"C", "s", "#", "s"},      {"V", "s", "#", "z"},     {"", "y", "#", "i"},
    {"#", "y", "", "j"},       {"C", "y", "", "aɪ"},      {"", "e", "#", ""},       {"", "a", "CV", "eɪ"},
    {"", "a", "", "æ"},        {"", "e", "", "ɛ"},        {"", "i", "CV", "aɪ"},    {"", "i", "", "ɪ"},
    {"", "o", "CV", "oʊ"},     {"", "o", "", "ɑ"},        {"", "u", "CV", "u"},     {"", "u", "", "ʌ"},
    {"", "y", "", "ɪ"},        {"", "c", "e", "s"},       {"", "c", "i", "s"},      {"", "c", "y", "s"},
    {"", "c", "", "k"},        {"", "g", "e", "dʒ"},      {"", "g", "i", "dʒ"},     {"", "g", "", "g"},
    {"", "x", "", "k s"},      {"", "j", "", "dʒ"},       {"", "q", "", "k"},       {"", "b", "", "b"},
    {"", "d", "", "d"},        {"", "f", "", "f"},        {"", "h", "", "h"},       {"", "k", "", "k"},
    {"", "l", "", "l"},        {"", "m", "", "m"},        {"", "n", "", "n"},       {"", "p", "", "p"},
    {"", "r", "", "ɹ"},        {"", "s", "", "s"},        {"", "t", "", "t"},       {"", "v", "", "v"},
    {"", "w", "", "w"},        {"", "z", "", "z"},
};

static bool letter_v(char c)
{
    return c && strchr("aeiouy", c);
}

static bool context(const char *w, int n, int i, const char *ctx, int dir)
{
    int l = (int)strlen(ctx);
    for (int k = 0; k < l; k++, i += dir) {
        char c = dir > 0 ? ctx[k] : ctx[l - 1 - k], ch = i >= 0 && i < n ? w[i] : 0;
        if (c == '#' ? ch != 0 : c == 'V' ? !letter_v(ch) : c == 'C' ? !ch || letter_v(ch) : ch != c)
            return false;
    }
    return true;
}

static void by_rules(const char *w, int n, ch_segs *out)
{
    bool stressed = false;
    for (int i = 0; i < n;) {
        int step = 1;
        for (int r = 0; r < CH_COUNT(RULES); r++) {
            const char *const *u = RULES[r];
            int l = (int)strlen(u[1]);
            if (i + l > n || memcmp(w + i, u[1], (size_t)l) || !context(w, n, i - 1, u[0], -1) ||
                !context(w, n, i + l, u[2], 1))
                continue;
            for (const char *p = u[3]; *p;) {
                int k = (int)strcspn(p, " ");
                const char *ipa = ch_intern(p, k);
                bool v = vowel_ipa(ipa);
                if (ipa)
                    push(out, ipa, v && !stressed);
                stressed |= v;
                p += k + (p[k] == ' ');
            }
            step = l;
            break;
        }
        i += step;
    }
}

static bool in_list(const char *list, const char *w, int n)
{
    for (const char *p = list; *p;) {
        int l = (int)strcspn(p, " ");
        if (l == n && !memcmp(p, w, (size_t)n))
            return true;
        p += l + (p[l] == ' ');
    }
    return false;
}

/* a lower-case word -> segments; reduce: the weak forms of function words, for speech */
void ch_word(const char *w, int n, bool reduce, ch_segs *out)
{
    static const char FUNCTION[] =
        "a an the of to in on at by for from with as and or but nor so if is am are was were be been do does did has "
        "have had will would can could should shall may might must it its i you he she we they me him her us them my "
        "your his our their this that than then there not no";
    bool plural = n > 2 && w[0] != '\'' && w[n - 1] == '\'' && w[n - 2] == 's';
    while (n && w[0] == '\'') {
        w++;
        n--;
    }
    while (n && w[n - 1] == '\'')
        n--;
    if (!n)
        return;
    int from = out->n;
    const char *phones = look_up(w, n);
    if (phones) {
        from_arpabet(phones, out);
        if (!reduce || !in_list(FUNCTION, w, n))
            return;
        int vowels = 0;
        for (int i = from; i < out->n; i++)
            vowels += vowel_ipa(out->s[i].ipa);
        for (int i = from; i < out->n; i++) {
            ch_seg *s = &out->s[i];
            s->stress = 0;
            if (vowels == 1 && !in_list("you do to who not no", w, n) &&
                (ch_is(s->ipa, "ʌ") || ch_is(s->ipa, "æ") || ch_is(s->ipa, "ɑ") || ch_is(s->ipa, "ɛ") ||
                 ch_is(s->ipa, "ɔ") || ch_is(s->ipa, "u") || ch_is(s->ipa, "ʊ")))
                s->ipa = "ə";
        }
        return;
    }
    if (memchr(w, '-', (size_t)n)) { /* the parts of a compound */
        int end = n + plural; /* the last part may be a plural possessive */
        for (int a = 0; a < end;) {
            int b = a, at = out->n;
            while (b < end && w[b] != '-')
                b++;
            ch_word(w + a, b - a, reduce, out);
            if (reduce && at > from && out->n > at)
                out->s[at].component_start = true;
            a = b + 1;
        }
        return;
    }
    /* a possessive of a known word */
    int stem = n > 3 && w[n - 1] == 's' && w[n - 2] == '\'' ? n - 2
               : plural && n > 2 && w[n - 2] != 's'         ? n - 1
                                                            : 0;
    if (stem && (phones = look_up(w, stem))) {
        from_arpabet(phones, out);
        const char *last = out->n > from ? out->s[out->n - 1].ipa : "";
        if (in_list("s z ʃ ʒ tʃ dʒ", last, (int)strlen(last))) {
            push(out, "ɪ", 0);
            push(out, "z", 0);
        } else {
            push(out, in_list("p t k f θ", last, (int)strlen(last)) ? "s" : "z", 0);
        }
        return;
    }
    by_rules(w, n, out);
}

/* American flapping, and the dark l at the end of a syllable */
static void allophones(ch_seg *s, int n)
{
    for (int i = 1; i + 1 < n; i++)
        if ((ch_is(s[i].ipa, "t") || ch_is(s[i].ipa, "d")) && (vowel_ipa(s[i - 1].ipa) || ch_is(s[i - 1].ipa, "ɹ")) &&
            vowel_ipa(s[i + 1].ipa) && !s[i + 1].stress && !s[i - 1].word_end && !s[i].component_start)
            s[i].ipa = "ɾ";
    for (int i = 0; i < n; i++)
        if (ch_is(s[i].ipa, "l") && (i + 1 >= n || !vowel_ipa(s[i + 1].ipa) || s[i].word_end))
            s[i].ipa = "ɫ";
}

static void number(unsigned n, ch_segs *out)
{
    static const char *const ONES[] = {"zero",    "one",     "two",       "three",    "four",     "five",    "six",
                                       "seven",   "eight",   "nine",      "ten",      "eleven",   "twelve",  "thirteen",
                                       "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
    static const char *const TENS[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
#define SAY(w)                                                                                                         \
    do {                                                                                                               \
        const char *say_ = (w);                                                                                        \
        ch_word(say_, (int)strlen(say_), true, out);                                                                      \
        if (out->n)                                                                                                    \
            out->s[out->n - 1].word_end = true;                                                                        \
    } while (0)
    if (n >= 1000) {
        number(n / 1000, out);
        SAY("thousand");
        n %= 1000;
        if (!n)
            return;
    }
    if (n >= 100) {
        SAY(ONES[n / 100]);
        SAY("hundred");
        n %= 100;
        if (!n)
            return;
    }
    if (n >= 20) {
        SAY(TENS[n / 10]);
        n %= 10;
        if (!n)
            return;
    }
    SAY(ONES[n]);
}

/* ================================================================ syllables of an English word */

static void add_text(ch_syl *s, const char *t, int n)
{
    int at = (int)strlen(s->text), room = (int)sizeof(s->text) - 1 - at;
    if (n > room) /* not in the middle of a character */
        for (n = room; n > 0 && ((uint8_t)t[n] & 0xc0) == 0x80; n--)
            ;
    if (n > 0)
        memcpy(s->text + at, t, (size_t)n);
}

/* a written word cut into n parts at its vowel letters; false: it has fewer than n */
static bool spell(const char *w, int len, int n, int *cut)
{
    int g[16][2], k = 0;
    char low[48];
    if (n < 1 || n > 15 || len > (int)sizeof(low))
        return false;
    for (int i = 0; i < len; i++)
        low[i] = (char)(w[i] | (w[i] >= 'A' && w[i] <= 'Z' ? 0x20 : 0));
    for (int i = 0; i < len && k < 16;) {
        if (!letter_v(low[i])) {
            i++;
            continue;
        }
        g[k][0] = i;
        while (i < len && letter_v(low[i]))
            i++;
        g[k++][1] = i;
    }
    /* a final silent e is no syllable, but a consonant with "le" is ("lit-tle") */
    bool silent = len >= 2 && low[len - 1] == 'e' && !letter_v(low[len - 2]);
    bool le = silent && len >= 3 && low[len - 2] == 'l' && !letter_v(low[len - 3]) && low[len - 3] != 'l';
    if (k > 1 && silent && !le && g[k - 1][0] + 1 == len)
        k--;
    if (k < n)
        return false;
    g[n - 1][1] = g[k - 1][1];
    cut[0] = 0;
    for (int i = 0; i + 1 < n; i++) {
        int a = g[i][1], b = g[i + 1][0], gap = b - a;
        char two[4] = {0};
        if (gap >= 2)
            memcpy(two, low + b - 2, 2);
        cut[i + 1] = gap >= 2 && in_list("th sh ch ph wh ck gh", two, 2) ? b - 2 : a + (gap <= 1 ? 0 : gap / 2);
    }
    cut[n] = len;
    return true;
}

static void copy(ch_seg *to, uint8_t *n, const ch_seg *from, int count)
{
    *n = (uint8_t)(count > CH_CLUSTER ? CH_CLUSTER : count);
    memcpy(to, from, *n * sizeof(*to));
}

/* one part of a word (no hyphens) as syllables; whole: its spelling is cut too */
static void syllables(const char *w, int len, bool whole, ch_syls *out)
{
    ch_segs s = {0};
    char low[48];
    int n = 0, cut[17], first = out->n, start = 0;
    if (len > (int)sizeof(low))
        len = (int)sizeof(low);
    for (int i = 0; i < len; i++)
        low[i] = (char)(w[i] | (w[i] >= 'A' && w[i] <= 'Z' ? 0x20 : 0));
    ch_word(low, len, false, &s);
    for (int i = 0; i < s.n; i++)
        n += ch_is_vowel(s.s[i].ipa);
    bool cuts = whole && spell(w, len, n, cut);
    for (int v = 0; v < s.n; v++) {
        if (!ch_is_vowel(s.s[v].ipa))
            continue;
        int next = v + 1, end = s.n;
        while (next < s.n && !ch_is_vowel(s.s[next].ipa))
            next++;
        if (next < s.n) { /* the longest onset goes to the next syllable */
            end = v + 1;
            while (end < next && !ch_english_onset(&s.s[end], next - end))
                end++;
        }
        int k = out->n - first;
        ch_syl *o = ch_syls_add(out);
        copy(o->onset, &o->n_onset, s.s + start, v - start);
        copy(o->coda, &o->n_coda, s.s + v + 1, end - v - 1);
        o->nucleus = s.s[v];
        if (cuts)
            add_text(o, w + cut[k], cut[k + 1] - cut[k]);
        else
            add_text(o, k ? "~" : w, k ? 1 : len);
        start = end;
    }
    ch_segs_free(&s);
}

/* ================================================================ kana */

static uint32_t utf8(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    int n = s[0] < 0x80 ? 1 : s[0] < 0xe0 ? 2 : s[0] < 0xf0 ? 3 : 4;
    uint32_t c = n == 1 ? s[0] : s[0] & (0x7fu >> n);
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xc0) != 0x80) { /* broken: one byte at a time */
            *p += 1;
            return 0xfffd;
        }
        c = c << 6 | (s[i] & 0x3f);
    }
    *p += n;
    return c;
}

/* hiragana of a kana or a mark that goes on with one, 0 = neither. The marks: ー (also 〜), 0x3099 and 0x309a */
static uint32_t kana(uint32_t c)
{
    static const uint16_t HALF[] = {
        0x3092, 0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3083, 0x3085, 0x3087, 0x3063, 0x30fc, 0x3042, 0x3044, 0x3046,
        0x3048, 0x304a, 0x304b, 0x304d, 0x304f, 0x3051, 0x3053, 0x3055, 0x3057, 0x3059, 0x305b, 0x305d, 0x305f, 0x3061,
        0x3064, 0x3066, 0x3068, 0x306a, 0x306b, 0x306c, 0x306d, 0x306e, 0x306f, 0x3072, 0x3075, 0x3078, 0x307b, 0x307e,
        0x307f, 0x3080, 0x3081, 0x3082, 0x3084, 0x3086, 0x3088, 0x3089, 0x308a, 0x308b, 0x308c, 0x308d, 0x308f, 0x3093,
        0x3099, 0x309a};
    if (c >= 0x3041 && c <= 0x3096)
        return c;
    if (c >= 0x30a1 && c <= 0x30f6)
        return c - 0x60;
    if (c >= 0xff66 && c <= 0xff9f)
        return HALF[c - 0xff66];
    if (c == 0x30fc || c == 0x301c || c == 0xff5e)
        return 0x30fc;
    if (c == 0x309d || c == 0x309e || c == 0x30fd || c == 0x30fe) /* the kana before again (voiced) */
        return c < 0x30fd ? c : c - 0x60;
    if (c == 0x3099 || c == 0x309b)
        return 0x3099;
    return c == 0x309a || c == 0x309c ? 0x309a : 0;
}

static uint32_t voiced(uint32_t c, bool semi)
{
    if (c >= 0x306f && c <= 0x307d && (c - 0x306f) % 3 == 0)
        return c + (semi ? 2 : 1);
    if (semi)
        return c;
    if ((c >= 0x304b && c <= 0x3061 && (c - 0x304b) % 2 == 0) || (c >= 0x3064 && c <= 0x3068 && c % 2 == 0))
        return c + 1;
    return c == 0x3046 ? 0x3094 : c;
}

static const char *const VOWEL5[] = {"a", "i", "ɯ", "e", "o"};

/* the consonant ("" none) and the vowel (0..4) of a full-size kana */
static bool base(uint32_t c, const char **cons, int *vowel)
{
    /* U+3041..U+3096: the consonant's index and the vowel; ' ' = not a base kana */
    static const struct {
        const char *kana;
        const char *cons[5];
    } ROWS[] = {
        {"あいうえお", {"", "", "", "", ""}},      {"かきくけこ", {"k", "k", "k", "k", "k"}},
        {"がぎぐげご", {"g", "g", "g", "g", "g"}}, {"さしすせそ", {"s", "ɕ", "s", "s", "s"}},
        {"ざじずぜぞ", {"z", "dʑ", "z", "z", "z"}}, {"たちつてと", {"t", "tɕ", "ts", "t", "t"}},
        {"だぢづでど", {"d", "dʑ", "z", "d", "d"}}, {"なにぬねの", {"n", "ɲ", "n", "n", "n"}},
        {"はひふへほ", {"h", "ç", "ɸ", "h", "h"}}, {"ばびぶべぼ", {"b", "b", "b", "b", "b"}},
        {"ぱぴぷぺぽ", {"p", "p", "p", "p", "p"}}, {"まみむめも", {"m", "m", "m", "m", "m"}},
        {"らりるれろ", {"ɾ", "ɾ", "ɾ", "ɾ", "ɾ"}}, {"わゐゔゑを", {"w", "", "v", "", ""}},
        {"やーゆーよ", {"j", "", "j", "", "j"}},   {"ゎーーーー", {"w", "", "", "", ""}},
        {"ゕーーゖー", {"k", "", "", "k", ""}},
    };
    for (int r = 0; r < CH_COUNT(ROWS); r++) {
        const char *p = ROWS[r].kana;
        for (int i = 0; i < 5; i++)
            if (utf8(&p) == c && c != 0x30fc) {
                *cons = ROWS[r].cons[i];
                *vowel = i;
                return true;
            }
    }
    return false;
}

/* a small vowel (0..4), or -1; a small ya yu yo as its vowel, or -1 */
static int small_vowel(uint32_t c)
{
    return c >= 0x3041 && c <= 0x3049 && c % 2 ? (int)(c - 0x3041) / 2 : -1;
}
static int small_y(uint32_t c)
{
    return c == 0x3083 ? 0 : c == 0x3085 ? 2 : c == 0x3087 ? 4 : -1;
}

typedef struct {
    enum { MORA, N, SOKUON, LONG, BREAK } kind;
    const char *onset[2];
    int n_onset, vowel; /* vowel 0..4 */
    bool plain;         /* a vowel kana, which may lengthen the vowel before */
    const char *src;
    int len;
} mora;

static int moras(const char *w, int len, mora *out, int max)
{
    struct {
        uint32_t c;
        const char *at;
    } k[64];
    int nk = 0, n = 0;
    const char *end = w + len, *p = w;
    while (p < end && nk < 63) {
        const char *at = p;
        uint32_t raw = utf8(&p), c = raw == '-' ? '-' : kana(raw);
        if ((c == 0x3099 || c == 0x309a) && nk)
            k[nk - 1].c = voiced(k[nk - 1].c, c == 0x309a);
        else if (c && c != 0x3099 && c != 0x309a) {
            bool again = c == 0x309d || c == 0x309e;
            if (again && !nk)
                continue;
            k[nk].c = !again ? c : c == 0x309e ? voiced(k[nk - 1].c, false) : k[nk - 1].c;
            k[nk++].at = at;
        }
    }
    k[nk].c = 0;
    k[nk].at = end;
    for (int i = 0; i < nk && n < max;) {
        uint32_t c = k[i].c, next = k[i + 1].c;
        mora m = {.kind = MORA, .src = k[i].at};
        const char *cons = "";
        i++;
        if (c == 0x3093 || c == 0x3063 || c == 0x30fc || c == '-') {
            m.kind = c == 0x3093 ? N : c == 0x3063 ? SOKUON : c == 0x30fc ? LONG : BREAK;
        } else if (small_y(c) >= 0) {
            m.onset[m.n_onset++] = "j";
            m.vowel = small_y(c);
        } else if (small_vowel(c) >= 0) {
            m.vowel = small_vowel(c);
            m.plain = true;
        } else if (base(c, &cons, &m.vowel)) {
            bool vowel_kana = !*cons, u = c == 0x3046, e = c == 0x3044;
            m.plain = vowel_kana && c != 0x3092;
            if (*cons)
                m.onset[m.n_onset++] = cons;
            int v = small_vowel(next), y = small_y(next);
            if (v >= 0 && (*cons || (u && v != 2) || (e && v == 3))) {
                if (vowel_kana)
                    m.onset[m.n_onset++] = u ? "w" : "j";
                else if (c == 0x304f || c == 0x3050)
                    m.onset[m.n_onset++] = "w";
                m.vowel = v;
                m.plain = false;
                i++;
            } else if (y >= 0 && (*cons ? !ch_is(cons, "j") : e)) {
                bool palatal = ch_is(cons, "ɕ") || ch_is(cons, "tɕ") || ch_is(cons, "dʑ") || ch_is(cons, "ɲ");
                if (ch_is(cons, "ç"))
                    m.onset[0] = "h";
                if (!palatal)
                    m.onset[m.n_onset++] = "j";
                m.vowel = y;
                m.plain = false;
                i++;
            }
        } else {
            continue;
        }
        m.len = (int)(k[i].at - m.src);
        out[n++] = m;
    }
    return n;
}

#define GEMINATE_HOLD 0.25 /* how much longer the consonant after a small tsu is held, sung (s) */

static ch_seg kana_consonant(const char *ipa)
{
    ch_seg s = ch_seg_new(ipa);
    s.vot = ch_is(ipa, "k") ? 0.07 : ch_is(ipa, "p") || ch_is(ipa, "t") ? 0.05 : -1.0;
    if (s.vot >= 0.0)
        s.aspirated = 1;
    return s;
}

/* a mora's onset consonants; first: at the start of a word or after n, where z is an affricate */
static int onset(const mora *m, bool first, ch_seg *o)
{
    for (int i = 0; i < m->n_onset; i++)
        o[i] = kana_consonant(first && ch_is(m->onset[i], "z") ? "dz" : m->onset[i]);
    if (m->n_onset == 2 && ch_is(o[1].ipa, "j")) {
        if (ch_is(o[0].ipa, "g"))
            o[1].dur = 0.03;
        else
            o[0].palatalized = true;
    }
    return m->n_onset;
}

static const char *nasal_before(const mora *next)
{
    const char *c = next && next->kind == MORA && next->n_onset ? next->onset[0] : "";
    if (in_list("p b m", c, (int)strlen(c)))
        return "m";
    return in_list("t d n ts z dz ɾ tɕ dʑ ɲ", c, (int)strlen(c)) ? "n" : "ŋ";
}

static bool can_hold(const mora *next)
{
    return next && next->kind == MORA && next->n_onset && !in_list("j w ɾ", next->onset[0], (int)strlen(next->onset[0]));
}

static double duration(const char *ipa)
{
    ch_phoneme d;
    return ch_phoneme_get(ipa, CH_MALE, &d) ? d.dur : 0.07;
}

/* the greetings end in the particle wa */
static bool greeting(const char *w, int n)
{
    return n == 15 && (!memcmp(w, "こんにちは", 15) || !memcmp(w, "こんばんは", 15));
}

#define MAX_MORAS 48
static int word_moras(const char *w, int n, mora *m)
{
    int k = moras(w, n, m, MAX_MORAS);
    if (k && greeting(w, n))
        m[k - 1].onset[0] = "w";
    return k;
}

/* a word of kana, one syllable for each mora */
static void sing_kana(const char *w, int len, ch_syls *out)
{
    mora m[MAX_MORAS];
    int n = word_moras(w, len, m), first = out->n, head = -1, last_vowel = -1;
    bool geminate = false, after_n = false, sings = false;
    for (int i = 0; i < n; i++) {
        const mora *me = &m[i], *next = i + 1 < n ? &m[i + 1] : NULL;
        bool any = out->n > first;
        ch_seg before = any ? out->s[out->n - 1].nucleus : ch_seg_new("a");
        ch_syl *s;
        switch (me->kind) {
        case BREAK:
            last_vowel = -1;
            geminate = after_n = false;
            continue;
        case LONG:
            if (!any)
                continue;
            s = ch_syls_add(out);
            s->nucleus = before;
            s->melisma = true;
            geminate = after_n = false;
            break;
        case MORA:
            s = ch_syls_add(out);
            if (me->plain && (last_vowel == me->vowel || (me->vowel == 2 && last_vowel == 4))) {
                s->nucleus = before; /* a second half of a long vowel */
                s->melisma = true;
            } else {
                s->n_onset = (uint8_t)onset(me, after_n || !any, s->onset);
                s->nucleus = ch_seg_new(VOWEL5[me->vowel]);
                if (geminate && s->n_onset)
                    s->onset[0].dur = duration(s->onset[0].ipa) * 0.8 + GEMINATE_HOLD;
                head = out->n - 1;
                last_vowel = me->vowel;
                sings = true;
            }
            geminate = after_n = false;
            break;
        case N: {
            const char *hum = nasal_before(next);
            bool humming = any && (ch_is(before.ipa, "m") || ch_is(before.ipa, "n") || ch_is(before.ipa, "ŋ"));
            if (!humming && head >= 0 && sings) { /* the vowel before closes into it */
                ch_syl *h = &out->s[head];
                h->coda[0] = ch_seg_new(hum);
                h->coda[0].dur = 0.08;
                h->n_coda = 1;
                h->closing = 0.2;
                h->nasal_lead = 0.6;
            }
            s = ch_syls_add(out);
            s->nucleus = humming ? before : ch_seg_new(hum);
            s->melisma = humming;
            if (!humming) {
                head = out->n - 1;
                sings = false;
            }
            last_vowel = -1;
            geminate = false;
            after_n = true;
            break;
        }
        default: /* SOKUON */
            last_vowel = -1;
            after_n = false;
            if (head < 0)
                continue;
            geminate = can_hold(next);
            if (!geminate && !out->s[head].n_coda) { /* a glottal stop cuts the voice */
                out->s[head].coda[0] = ch_seg_new("ʔ");
                out->s[head].n_coda = 1;
            }
            s = ch_syls_add(out);
            s->nucleus = geminate ? before : ch_seg_new("ʔ");
            s->melisma = geminate;
            if (!geminate) {
                head = out->n - 1;
                sings = false;
            }
        }
        add_text(s, me->src, me->len);
    }
}

#define SPOKEN_MORA 0.135 /* s */

/* a word of kana as spoken: every mora takes about the same time, the first one low, the rest higher */
static void say_kana(const char *w, int len, ch_segs *out)
{
    mora m[MAX_MORAS];
    int n = word_moras(w, len, m), first = out->n, last_vowel = -1;
    bool geminate = false, after_n = true;
    for (int i = 0; i < n; i++) {
        const mora *me = &m[i], *next = i + 1 < n ? &m[i + 1] : NULL;
        bool longer = me->kind == LONG || (me->kind == MORA && me->plain && out->n > first &&
                                           (last_vowel == me->vowel || (me->vowel == 2 && last_vowel == 4)));
        if (longer) {
            if (out->n > first && !out->failed)
                out->s[out->n - 1].dur += 0.85 * SPOKEN_MORA;
        } else if (me->kind == MORA) {
            ch_seg o[2];
            double cons = 0.0;
            int k = onset(me, after_n, o);
            for (int j = 0; j < k; j++) {
                if (o[j].dur <= 0.0)
                    o[j].dur = 0.8 * duration(o[j].ipa);
                cons += o[j].dur;
                if (geminate && !j)
                    o[j].dur += 0.8 * SPOKEN_MORA;
                ch_segs_add(out, o[j]);
            }
            ch_seg v = ch_seg_new(VOWEL5[me->vowel]);
            v.dur = ch_max(0.07, SPOKEN_MORA - cons + (next ? 0.0 : 0.04));
            v.stress = i ? 2 : 0;
            ch_segs_add(out, v);
            last_vowel = me->vowel;
            geminate = after_n = false;
        } else if (me->kind == N) {
            ch_seg s = ch_seg_new(nasal_before(next));
            s.dur = 0.8 * SPOKEN_MORA;
            ch_segs_add(out, s);
            last_vowel = -1;
            after_n = true;
        } else if (me->kind == SOKUON) {
            if (can_hold(next)) {
                geminate = true;
            } else if (out->n > first) {
                ch_seg s = ch_seg_new("ʔ");
                s.dur = 0.5 * SPOKEN_MORA;
                ch_segs_add(out, s);
            }
            last_vowel = -1;
        } else {
            last_vowel = -1;
        }
    }
    if (out->n > first)
        out->s[out->n - 1].word_end = true;
}

/* ================================================================ kana with accents */

/* white space: ASCII, U+00A0, U+2000..203F (the wide and narrow ones), U+3000 */
static bool space(uint32_t c)
{
    return (c && c <= ' ') || c == 0xa0 || c >> 6 == 0x80 || c == 0x3000;
}

int ch_ja_read(const char *text, ch_ja_mora *out, int max)
{
    int n = 0, from = 0; /* from: the first mora since the last boundary */
    bool whisper = false;
    for (const char *p = text; *p;) {
        const char *at = p, *end;
        uint32_t c = utf8(&p);
        double pause = 0.0;
        bool asks = c == '?' || c == 0xff1f;
        if (c >= 0x80 && kana(c)) {
            for (end = p; *p && kana(c = utf8(&p)) && c >= 0x80; end = p)
                ;
            p = end;
            mora m[MAX_MORAS];
            int k = word_moras(at, (int)(end - at), m);
            if (k == MAX_MORAS || n + k > max)
                return 0;
            for (int i = 0; i < k; i++) {
                ch_ja_mora *q = &out[n], *before = n > from ? q - 1 : NULL;
                bool vowel = before && before->kind == CH_JA_CV;
                memset(q, 0, sizeof(*q));
                q->vowel = (uint8_t)m[i].vowel;
                if (m[i].kind == LONG) {
                    if (!vowel)
                        continue;
                    q->vowel = before->vowel;
                } else if (m[i].kind == MORA) {
                    if (vowel && before->vowel == 4 && m[i].len == 3 && !memcmp(m[i].src, "う", 3))
                        q->vowel = 4;
                    q->n_onset = (uint8_t)m[i].n_onset;
                    q->onset[0] = m[i].onset[0];
                    q->onset[1] = m[i].onset[1];
                } else if (m[i].kind == N) {
                    q->kind = CH_JA_N;
                } else if (m[i].kind == SOKUON) {
                    q->kind = CH_JA_TSU;
                } else {
                    continue;
                }
                q->whispered = whisper && q->kind == CH_JA_CV;
                whisper = false;
                n++;
            }
            continue;
        }
        if (c == '_') {
            whisper = true;
            continue;
        }
        if (c == '\'' || c == 0x2019) {
            if (n > from)
                out[n - 1].accent = true;
            continue;
        }
        if (c == ',' || c == 0x3001 || c == 0xff0c || c == '\n')
            pause = 0.3;
        else if (asks || c == '.' || c == '!' || c == 0x3002 || c == 0xff01)
            pause = 0.45;
        else if (c != '/' && !space(c))
            return 0;
        if (n) {
            out[n - 1].phrase = true;
            out[n - 1].question |= asks && n > from && out[n - 1].kind == CH_JA_CV;
            out[n - 1].pause = ch_max(out[n - 1].pause, pause);
        }
        from = n;
    }
    if (n)
        out[n - 1].phrase = true;
    return n;
}

/* ================================================================ text */

enum { T_END, T_ENGLISH, T_NUMBER, T_KANA, T_HOLD, T_STOP, T_COMMA, T_QUESTION };

/* the next token at *p, NUL-terminated in buf. Anything unknown (kanji, symbols) is skipped. */
static int token(const char **p, const char *text, char *buf, int size, int *len)
{
    uint32_t before = *p > text && ((*p)[-1] & 0x80) ? 0xfffd : *p > text ? (uint8_t)(*p)[-1] : 0;
    while (**p) {
        const char *at = *p;
        uint32_t c = utf8(p), low = c | 0x20;
        int n = 0;
        if (c == '.' || c == '!' || c == 0x3002 || c == 0xff61 || c == 0xff01)
            return T_STOP;
        if (c == '?' || c == 0xff1f)
            return T_QUESTION;
        if (c == ',' || c == ';' || c == ':' || c == '\n' || c == 0x3001 || c == 0xff64 || c == 0xff0c)
            return T_COMMA;
        if (c >= '0' && c <= '9') {
            for (*p = at; **p >= '0' && **p <= '9'; (*p)++)
                if (n < 6)
                    buf[n++] = **p;
            buf[*len = n] = 0;
            return T_NUMBER;
        }
        if ((low >= 'a' && low <= 'z') || c == '\'' || c == 0x2019) {
            for (*p = at;; ) {
                const char *q = *p;
                c = **p ? utf8(p) : 0;
                low = c | 0x20;
                if (!((low >= 'a' && low <= 'z') || c == '\'' || c == 0x2019 || (c == '-' && n))) {
                    *p = q;
                    break;
                }
                if (n < size - 1)
                    buf[n++] = c == 0x2019 ? '\'' : (char)c;
            }
            buf[*len = n] = 0;
            return T_ENGLISH;
        }
        if (c >= 0x80 && kana(c) && kana(c) != 0x30fc) {
            const char *q = *p;
            while (*q) {
                const char *r = q;
                c = utf8(&q);
                if (!kana(c) && !(c == '-' && kana(utf8(&(const char *){q})))) {
                    q = r;
                    break;
                }
            }
            n = (int)(q - at);
            for (n = n < size ? n : size - 1; n > 0 && ((uint8_t)at[n] & 0xc0) == 0x80; n--)
                ;
            memcpy(buf, at, (size_t)n);
            buf[*len = n] = 0;
            *p = at + n;
            return T_KANA;
        }
        if ((c == '-' || c == '~') && (at == text || space(before))) {
            const char *q = *p;
            if (!*q || strchr(".,;:!?", *q) || space(utf8(&q)))
                return T_HOLD;
        }
        before = c;
    }
    return T_END;
}

void ch_lyrics(const char *text, ch_syls *out)
{
    char w[160];
    int n = 0, t;
    for (const char *p = text; (t = token(&p, text, w, sizeof(w), &n)) != T_END;) {
        int from = out->n;
        if (t == T_ENGLISH) {
            bool whole = !memchr(w, '-', (size_t)n);
            for (int a = 0; a < n;) {
                int l = (int)strcspn(w + a, "-");
                if (l)
                    syllables(w + a, l, whole, out);
                a += l + 1;
            }
        } else if (t == T_KANA) {
            sing_kana(w, n, out);
        } else if (t == T_HOLD) {
            if (out->n) {
                ch_syl *s = ch_syls_add(out);
                if (out->n > 1) {
                    s->nucleus = out->s[out->n - 2].nucleus;
                    s->word_end = out->s[out->n - 2].word_end;
                }
                s->melisma = true;
                strcpy(s->text, "~");
            }
            continue;
        } else if (t != T_NUMBER && out->n) {
            out->s[out->n - 1].phrase_end = true;
        }
        if (out->n > from)
            out->s[out->n - 1].word_end = true;
    }
}

void ch_speak(const char *text, int body, double f0, double rate, ch_plan *out)
{
    ch_segs s = {0};
    char w[160];
    int n = 0, t, english = 0; /* where the run of English words began */
    double at = 0.0;
    const char *p = text;
    do {
        t = token(&p, text, w, sizeof(w), &n);
        if (t == T_ENGLISH) {
            for (int i = 0; i < n; i++)
                if (w[i] >= 'A' && w[i] <= 'Z')
                    w[i] |= 0x20;
            int from = s.n;
            ch_word(w, n, true, &s);
            if (s.n > from)
                s.s[s.n - 1].word_end = true;
            continue;
        }
        if (t == T_NUMBER) {
            number((unsigned)atoi(w), &s);
            continue;
        }
        if (t == T_HOLD)
            continue;
        allophones(s.s + english, s.n - english);
        if (t == T_KANA) {
            say_kana(w, n, &s);
            english = s.n;
            continue;
        }
        if (s.n) {
            ch_plan_opts o = ch_plan_defaults(body, at, t == T_QUESTION ? CH_QUESTION : CH_STATEMENT);
            o.rate = rate;
            o.f0 = f0;
            o.english = true;
            at = ch_plan_utterance(out, s.s, s.n, &o) + (t == T_COMMA ? 0.18 : t == T_END ? 0.3 : 0.35);
        }
        s.n = english = 0;
    } while (t != T_END);
    ch_segs_free(&s);
}

/* ================================================================ romaji */

static bool starts(const char *s, const char *with)
{
    return !strncmp(s, with, strlen(with));
}

void ch_romaji(const char *in, char *out, int size)
{
    /* the kana of a consonant's row, a i u e o; those of its y-row are the i kana and a small ya yu yo */
    static const struct {
        const char *rom, *kana[5];
        bool y; /* sha, cha, ja: the i kana and a small one */
    } T[] = {
        {"sh", {"しゃ", "し", "しゅ", "しぇ", "しょ"}, 0}, {"ch", {"ちゃ", "ち", "ちゅ", "ちぇ", "ちょ"}, 0},
        {"ts", {"つぁ", "つぃ", "つ", "つぇ", "つぉ"}, 0}, {"j", {"じゃ", "じ", "じゅ", "じぇ", "じょ"}, 0},
        {"f", {"ふぁ", "ふぃ", "ふ", "ふぇ", "ふぉ"}, 0},  {"k", {"か", "き", "く", "け", "こ"}, 1},
        {"g", {"が", "ぎ", "ぐ", "げ", "ご"}, 1},          {"s", {"さ", "し", "す", "せ", "そ"}, 1},
        {"z", {"ざ", "じ", "ず", "ぜ", "ぞ"}, 1},          {"t", {"た", "ち", "つ", "て", "と"}, 1},
        {"d", {"だ", "ぢ", "づ", "で", "ど"}, 1},          {"n", {"な", "に", "ぬ", "ね", "の"}, 1},
        {"h", {"は", "ひ", "ふ", "へ", "ほ"}, 1},          {"b", {"ば", "び", "ぶ", "べ", "ぼ"}, 1},
        {"p", {"ぱ", "ぴ", "ぷ", "ぺ", "ぽ"}, 1},          {"m", {"ま", "み", "む", "め", "も"}, 1},
        {"r", {"ら", "り", "る", "れ", "ろ"}, 1},          {"l", {"ら", "り", "る", "れ", "ろ"}, 1},
        {"y", {"や", "い", "ゆ", "いぇ", "よ"}, 0},        {"w", {"わ", "うぃ", "う", "うぇ", "を"}, 0},
        {"v", {"ゔぁ", "ゔぃ", "ゔ", "ゔぇ", "ゔぉ"}, 0},  {"", {"あ", "い", "う", "え", "お"}, 0},
    };
    static const char V[] = "aiueo";
    static const char *const SMALL[] = {"ゃ", "ぃ", "ゅ", "ぇ", "ょ"};
    int n = 0;
#define PUT(str)                                                                                                       \
    do {                                                                                                               \
        const char *put_ = (str);                                                                                      \
        int l_ = (int)strlen(put_);                                                                                    \
        if (n + l_ < size)                                                                                             \
            memcpy(out + n, put_, (size_t)l_), n += l_;                                                                \
    } while (0)
    for (const char *p = in; *p;) {
        char low[4] = {0};
        for (int i = 0; i < 3 && p[i]; i++)
            low[i] = (char)(p[i] >= 'A' && p[i] <= 'Z' ? p[i] | 0x20 : p[i]);
        if (low[0] == '-') {
            PUT("ー");
            p++;
            continue;
        }
        if (low[0] >= 'a' && low[0] <= 'z' && low[0] == low[1] && !strchr("aiueon", low[0])) {
            PUT("っ");
            p++;
            continue;
        }
        if (starts(low, "tch")) {
            PUT("っ");
            p++;
            continue;
        }
        bool found = false;
        for (int i = 0; i < CH_COUNT(T) && !found; i++) {
            int l = (int)strlen(T[i].rom);
            if (!starts(low, T[i].rom) || !low[l])
                continue;
            const char *v = strchr(V, low[l]);
            if (v) {
                PUT(T[i].kana[v - V]);
                p += l + 1;
                found = true;
            } else if (T[i].y && low[l] == 'y' && low[l + 1] && (v = strchr(V, low[l + 1]))) {
                PUT(T[i].kana[1]);
                PUT(SMALL[v - V]);
                p += l + 2;
                found = true;
            }
        }
        if (found)
            continue;
        if (low[0] == 'n' || (low[0] == 'm' && low[1] && strchr("bpm", low[1]))) {
            PUT("ん");
            p += low[1] == '\'' ? 2 : 1;
            if (low[0] == 'n' && low[1] == 'n' && (!low[2] || !strchr("aiueoy", low[2])))
                p++; /* nn is one, before a vowel n and the next kana */
            continue;
        }
        char one[2] = {*p++, 0};
        PUT(one);
    }
    out[n] = 0;
#undef PUT
}
