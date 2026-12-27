/* chibi-yomi (https://github.com/simulacra-inc/chibi-yomi, Apache-2.0) on lib/nn, written anew after its source and
 * its description of layer 1 (layout ja-l1-1).  See cz/yomi.h and docs/modules/nn.md.
 *
 * The network: a Transformer over the characters (6 layers); each character widened to 6 slots, a second Transformer
 * over those (2 layers), a kana or a blank for each slot; then a decoder over the morae (2 layers, looking at the
 * characters) that says where the pitch falls, where phrases end and which vowels are long.
 *
 * A layer is two rounds of items for cz_nn_run, each item a chunk of up to 16 vectors: (1) norm and the q, k, v of
 * the chunk; (2) what the chunk's vectors find in all keys, the projection, and the feed-forward part.  An item only
 * writes its own vectors, so the cores never meet, and the result does not depend on how the work was cut. */
#include <cz/yomi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { D = 256, HEADS = 4, HD = D / HEADS, FF = 1024, EMB = 96, SLOTS = 6, LAYERS = 6, SLOT_LAYERS = 2, ACC_LAYERS = 2,
       MAX_CHARS = CZ_YOMI_MAX_CHARS, MAX_MORAE = CZ_YOMI_MAX_MORAE, CHUNK = 16, MAX_TOKENS = 256, NAME = 80 };

typedef struct {
    const float *gain, *bias;
} norm;

typedef struct {
    norm n1, n2, n3;
    cz_nn_linear qkv, proj, cross, cross_proj, up, down;
} layer;

typedef struct {
    char s[16];
    uint8_t len;
    uint8_t phones[2], n_phones; /* of a mora */
    bool bar;                    /* ー */
} kana;

struct cz_yomi {
    cz_nn_pool pool;
    cz_nn_tensor embed, pos, slot, mora, mora_pos; /* tables in the file's form: a row is unpacked when it is used */
    cz_nn_linear widen, expand, out, fall, boundary, lng;
    norm norm, acc_norm;
    layer enc[LAYERS], slots[SLOT_LAYERS], acc[ACC_LAYERS];
    kana tokens[MAX_TOKENS], morae[MAX_TOKENS];
    int n_chars, n_tokens, n_morae;
    uint32_t *hash; /* character -> id, open addressing: code point << 14 | id */
    const char *words;
};

static const char *const SYMBOL[CZ_YOMI_SYMBOLS] = {
    "<pad>", "<bos>", "<eos>", "<sp>", "<unk>", "_", "?", "!", "a", "i", "u", "e", "o", "A", "I", "U", "E", "O",
    "k", "g", "s", "z", "t", "d", "n", "h", "b", "p", "m", "y", "r", "w", "f", "j", "v", "N", "cl", "sh", "ch", "ts",
    "ky", "gy", "hy", "by", "py", "my", "ny", "ry", "fy", "ty", "dy", "kw", "gw"};

const char *cz_yomi_symbol_name(int symbol) { return symbol >= 0 && symbol < CZ_YOMI_SYMBOLS ? SYMBOL[symbol] : ""; }

/* ================================================================ kana -> phonemes */

/* a kana, its phonemes; then the pairs that are one mora */
static const char PHONES[] =
    "ア a|イ i|ウ u|エ e|オ o|カ k a|キ k i|ク k u|ケ k e|コ k o|ガ g a|ギ g i|グ g u|ゲ g e|ゴ g o|"
    "サ s a|シ sh i|ス s u|セ s e|ソ s o|ザ z a|ジ j i|ズ z u|ゼ z e|ゾ z o|タ t a|チ ch i|ツ ts u|テ t e|ト t o|"
    "ダ d a|ヂ j i|ヅ z u|デ d e|ド d o|ナ n a|ニ n i|ヌ n u|ネ n e|ノ n o|ハ h a|ヒ h i|フ f u|ヘ h e|ホ h o|"
    "バ b a|ビ b i|ブ b u|ベ b e|ボ b o|パ p a|ピ p i|プ p u|ペ p e|ポ p o|マ m a|ミ m i|ム m u|メ m e|モ m o|"
    "ヤ y a|ユ y u|ヨ y o|ラ r a|リ r i|ル r u|レ r e|ロ r o|ワ w a|ヰ i|ヱ e|ヲ o|ン N|ッ cl|ヴ v u|"
    "ヷ v a|ヸ v i|ヹ v e|ヺ v o|ァ a|ィ i|ゥ u|ェ e|ォ o|ャ y a|ュ y u|ョ y o|ヮ w a|"
    "ファ f a|フィ f i|フェ f e|フォ f o|フュ fy u|フャ fy a|フョ fy o|ティ t i|ディ d i|トゥ t u|ドゥ d u|テュ ty u|デュ dy u|"
    "テャ ty a|テョ ty o|デャ dy a|デョ dy o|ウィ w i|ウェ w e|ウォ w o|ヴァ v a|ヴィ v i|ヴェ v e|ヴォ v o|"
    "ツァ ts a|ツィ ts i|ツェ ts e|ツォ ts o|スィ s i|ズィ z i|イェ y e|クァ kw a|クィ kw i|クェ kw e|クォ kw o|クヮ kw a|"
    "グァ gw a|グィ gw i|グェ gw e|グォ gw o|グヮ gw a|";
/* a kana and the consonant it gives with a small ャ ュ ョ ェ */
static const char GLIDES[] = "キ ky|ギ gy|シ sh|ジ j|チ ch|ニ ny|ヒ hy|ビ by|ピ py|ミ my|リ ry|ヂ j|";

static int symbol_of(const char *s, size_t n)
{
    for (int i = 0; i < CZ_YOMI_SYMBOLS; i++)
        if (strlen(SYMBOL[i]) == n && !memcmp(SYMBOL[i], s, n))
            return i;
    return CZ_YOMI_UNK;
}

/* the entry "key ..." of a list -> what follows the key, and its length */
static const char *entry(const char *list, const char *key, size_t n, size_t *len)
{
    for (const char *p = list; *p; p = strchr(p, '|') + 1)
        if (!strncmp(p, key, n) && p[n] == ' ') {
            *len = (size_t)(strchr(p, '|') - (p + n + 1));
            return p + n + 1;
        }
    return NULL;
}

static void phones_of(kana *m)
{
    size_t len;
    const char *p = entry(PHONES, m->s, m->len, &len);
    m->n_phones = 0;
    m->bar = m->len == 3 && !memcmp(m->s, "ー", 3);
    if (p) {
        const char *space = memchr(p, ' ', len);
        if (space) {
            m->phones[m->n_phones++] = (uint8_t)symbol_of(p, (size_t)(space - p));
            len -= (size_t)(space + 1 - p);
            p = space + 1;
        }
        m->phones[m->n_phones++] = (uint8_t)symbol_of(p, len);
    } else if (m->len == 6 && (p = entry(GLIDES, m->s, 3, &len)) != NULL) {
        static const char SMALL[] = "ャaュuョoェe";
        for (int i = 0; i < 4; i++)
            if (!memcmp(m->s + 3, SMALL + i * 4, 3)) {
                m->phones[0] = (uint8_t)symbol_of(p, len);
                m->phones[1] = (uint8_t)symbol_of(SMALL + i * 4 + 3, 1);
                m->n_phones = 2;
            }
    }
}

static bool vowel(int symbol) { return symbol >= CZ_YOMI_A && symbol <= CZ_YOMI_O; }

/* ================================================================ the file */

static uint32_t code(const uint8_t *s, int *len)
{
    int n = s[0] < 0x80 ? 1 : s[0] < 0xe0 ? 2 : s[0] < 0xf0 ? 3 : 4;
    uint32_t c = n == 1 ? s[0] : s[0] & (0x7fu >> n);
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xc0) != 0x80) {
            *len = 1;
            return 0xfffd;
        }
        c = c << 6 | (s[i] & 0x3f);
    }
    *len = n;
    return c;
}

#define HASH (1u << 15)
static int char_id(const cz_yomi *y, uint32_t c)
{
    for (uint32_t h = c * 2654435761u >> 17;; h = (h + 1) % HASH) {
        if (!y->hash[h])
            return 1; /* <unk> */
        if (y->hash[h] >> 14 == c)
            return (int)(y->hash[h] & 0x3fff);
    }
}

typedef struct {
    const cz_nn_gguf *g;
    cz_yomi *y;
    char name[NAME];
    size_t at; /* where the part after the layer's name goes */
    bool ok;
} loader;

static const cz_nn_tensor *tensor(loader *l, const char *what, const char *kind)
{
    size_t a = strlen(what), b = strlen(kind);
    if (l->at + a + b >= NAME) {
        l->ok = false;
        return NULL;
    }
    memcpy(l->name + l->at, what, a);
    memcpy(l->name + l->at + a, kind, b + 1);
    const cz_nn_tensor *t = cz_nn_gguf_tensor(l->g, l->name);
    l->ok = l->ok && t;
    return t;
}

static void linear(loader *l, cz_nn_linear *to, const char *what, int in, int out, bool bias)
{
    const cz_nn_tensor *w = tensor(l, what, "weight"), *b = bias ? tensor(l, what, "bias") : NULL;
    l->ok = l->ok && w->cols == (uint32_t)in && w->rows == (uint32_t)out && cz_nn_linear_load(to, &l->y->pool, w, b);
}

static const float *floats(loader *l, const char *what, const char *kind, int n)
{
    const cz_nn_tensor *t = tensor(l, what, kind);
    float *to = NULL;
    l->ok = l->ok && t->type == CZ_NN_F32 && t->cols == (uint32_t)n && t->rows == 1 && (to = cz_nn_pool_alloc(&l->y->pool, (size_t)n * 4));
    if (l->ok)
        memcpy(to, t->data, (size_t)n * 4);
    return to;
}

static void norm_of(loader *l, norm *to, const char *what)
{
    to->gain = floats(l, what, "weight", D);
    to->bias = floats(l, what, "bias", D);
}

/* a table whose rows are looked up: copied as it is */
static void table(loader *l, cz_nn_tensor *to, const char *what, int cols, int rows)
{
    const cz_nn_tensor *t = tensor(l, what, "weight");
    uint8_t *copy = NULL;
    if (!l->ok)
        return;
    size_t n = (size_t)t->cols * t->rows;
    n = t->type == CZ_NN_Q4_1 ? n / 32 * 20 : t->type == CZ_NN_Q8_0 ? n / 32 * 34 : t->type == CZ_NN_F16 ? n * 2 : n * 4;
    l->ok = t->cols == (uint32_t)cols && t->rows >= (uint32_t)rows && (copy = cz_nn_pool_alloc(&l->y->pool, n));
    if (l->ok) {
        memcpy(copy, t->data, n);
        *to = *t;
        to->data = copy;
    }
}

static void layer_of(loader *l, layer *to, const char *of, int i, bool cross)
{
    size_t a = strlen(of);
    memcpy(l->name, of, a);
    memcpy(l->name + a, ".layers.0.", 11);
    l->name[a + 8] = (char)('0' + i);
    l->at = a + 10;
    norm_of(l, &to->n1, "norm1.");
    norm_of(l, &to->n2, "norm2.");
    linear(l, &to->qkv, "self_attn.in_proj_", D, 3 * D, true);
    linear(l, &to->proj, "self_attn.out_proj.", D, D, true);
    linear(l, &to->up, "linear1.", D, FF, true);
    linear(l, &to->down, "linear2.", FF, D, true);
    if (cross) {
        norm_of(l, &to->n3, "norm3.");
        linear(l, &to->cross, "multihead_attn.in_proj_", D, 3 * D, true);
        linear(l, &to->cross_proj, "multihead_attn.out_proj.", D, D, true);
    }
    l->at = 0;
}

static int strings(const cz_nn_gguf *g, const char *key, kana *list)
{
    cz_nn_value v;
    const uint8_t *s;
    size_t len;
    int n = 0;
    if (!cz_nn_gguf_find(g, key, &v) || v.type != 9 || v.n > MAX_TOKENS)
        return 0;
    while (cz_nn_value_string(&v, &s, &len)) {
        if (len > 15)
            return 0;
        memcpy(list[n].s, s, len);
        list[n++].len = (uint8_t)len;
    }
    return v.n ? 0 : n;
}

cz_yomi *cz_yomi_open(const void *gguf, size_t size, const char *words)
{
    cz_nn_gguf g;
    cz_yomi *y;
    if (!cz_nn_gguf_open(&g, gguf, size))
        return NULL;
    if (!(y = calloc(1, sizeof(*y)))) {
        cz_nn_gguf_close(&g);
        return NULL;
    }
    loader l = {.g = &g, .y = y, .ok = true};
    cz_nn_value v;
    const uint8_t *s;
    size_t len;
    y->hash = cz_nn_pool_alloc(&y->pool, HASH * sizeof(*y->hash));
    l.ok = y->hash && cz_nn_gguf_find(&g, "chibi-yomi.chars", &v) && v.type == 9 && v.n > 2 && v.n < 16384;
    for (; l.ok && cz_nn_value_string(&v, &s, &len); y->n_chars++) {
        int used = 0;
        uint8_t z[5] = {0};
        if (len && len < 5)
            memcpy(z, s, len);
        uint32_t u = len && len < 5 ? code(z, &used) : 0;
        if (!u || (size_t)used != len || u > 0x3ffff)
            continue; /* <pad>, <unk> */
        uint32_t h = u * 2654435761u >> 17;
        while (y->hash[h])
            h = (h + 1) % HASH;
        y->hash[h] = u << 14 | (uint32_t)y->n_chars;
    }
    y->n_tokens = strings(&g, "chibi-yomi.tokens", y->tokens);
    y->n_morae = strings(&g, "chibi-yomi.moras", y->morae);
    l.ok = l.ok && !v.n && y->n_tokens > 1 && y->n_morae > 2;
    for (int i = 0; i < y->n_morae; i++)
        phones_of(&y->morae[i]);
    if (l.ok) {
        table(&l, &y->embed, "embed.0.", EMB, y->n_chars);
        table(&l, &y->pos, "pos.", D, MAX_CHARS);
        table(&l, &y->slot, "slot.", D, SLOTS);
        table(&l, &y->mora, "accent.embed.", D, y->n_morae);
        table(&l, &y->mora_pos, "accent.pos.", D, MAX_MORAE);
        linear(&l, &y->widen, "embed.1.", EMB, D, false);
        linear(&l, &y->expand, "expand.", D, SLOTS * D, true);
        norm_of(&l, &y->norm, "norm.");
        linear(&l, &y->out, "out.", D, y->n_tokens, true);
        norm_of(&l, &y->acc_norm, "accent.norm.");
        linear(&l, &y->fall, "accent.fall.", D, 2, true);
        linear(&l, &y->boundary, "accent.boundary.", D, 3, true);
        linear(&l, &y->lng, "accent.long.", D, 2, true);
    }
    for (int i = 0; l.ok && i < LAYERS; i++)
        layer_of(&l, &y->enc[i], "encoder", i, false);
    for (int i = 0; l.ok && i < SLOT_LAYERS; i++)
        layer_of(&l, &y->slots[i], "slot_encoder", i, false);
    for (int i = 0; l.ok && i < ACC_LAYERS; i++)
        layer_of(&l, &y->acc[i], "accent.decoder", i, true);
    if (l.ok && words) {
        size_t n = strlen(words) + 1;
        char *copy = cz_nn_pool_alloc(&y->pool, n);
        if (copy)
            memcpy(copy, words, n);
        y->words = copy;
    }
    cz_nn_gguf_close(&g);
    if (!l.ok || y->pool.failed) {
        cz_yomi_close(y);
        return NULL;
    }
    return y;
}

void cz_yomi_close(cz_yomi *y)
{
    if (y)
        cz_nn_pool_free(&y->pool);
    free(y);
}

size_t cz_yomi_bytes(const cz_yomi *y) { return y->pool.bytes + sizeof(*y); }

/* ================================================================ the network */

typedef struct {
    float *t, *o, *h; /* [CHUNK][D], [CHUNK][D], [CHUNK][FF] */
    float *small;     /* [CHUNK][MAX_TOKENS] */
    void *lin, *att;
} scratch;

typedef struct {
    const cz_yomi *y;
    const layer *l;
    float *x, *q;       /* the vectors, and their queries */
    const float *mem;   /* the characters, for a decoder */
    cz_nn_keys *keys, *mem_keys;
    int n, chunk;
    scratch *core;
    uint16_t *best;     /* the token of each slot */
    bool fine;
    uint32_t check;
} pass;

static int chunk_of(int n, int cores)
{
    int c = (n + 2 * cores - 1) / (2 * cores);
    c = (c + 3) & ~3;
    return c < 4 ? 4 : c > CHUNK ? CHUNK : c;
}

static size_t scratch_bytes(int keys)
{
    return (size_t)CHUNK * (2 * D + FF + MAX_TOKENS) * 4 + 4 * 64 + cz_nn_linear_scratch(FF, CHUNK) + cz_nn_attend_scratch(keys, HEADS, HD) + 128;
}

#ifdef CZ_YOMI_PROFILE /* where the time goes, for one core: norm, qkv, attention, projection, up, down */
uint64_t cz_yomi_profile[8];
extern uint64_t cz_yomi_profile_now(void);
#define T(i, call)                                   \
    do {                                             \
        uint64_t t_ = cz_yomi_profile_now();         \
        call;                                        \
        cz_yomi_profile[i] += cz_yomi_profile_now() - t_; \
    } while (0)
#else
#define T(i, call) call
#endif

/* (1) of a layer: the queries, keys and values of a chunk */
static void item_qkv(void *arg, int i, int core)
{
    pass *p = arg;
    scratch *s = &p->core[core];
    int v0 = i * p->chunk, n = p->n - v0 < p->chunk ? p->n - v0 : p->chunk;
    T(0, for (int v = 0; v < n; v++)
        cz_nn_norm(p->l->n1.gain, p->l->n1.bias, p->x + (size_t)(v0 + v) * D, s->t + v * D, D));
    cz_nn_seg seg[3] = {{0, D, p->q + (size_t)v0 * D, D}, {D, 2 * D, p->keys->k + (size_t)v0 * D, D}, {2 * D, 3 * D, p->keys->v + (size_t)v0 * D, D}};
    T(1, cz_nn_linear_apply(&p->l->qkv, seg, 3, s->t, D, n, s->lin, p->fine));
}

/* the keys and values that a decoder finds in the characters */
static void item_mem(void *arg, int i, int core)
{
    pass *p = arg;
    int v0 = i * CHUNK, n = p->mem_keys->n - v0 < CHUNK ? p->mem_keys->n - v0 : CHUNK;
    cz_nn_seg seg[2] = {{D, 2 * D, p->mem_keys->k + (size_t)v0 * D, D}, {2 * D, 3 * D, p->mem_keys->v + (size_t)v0 * D, D}};
    cz_nn_linear_apply(&p->l->cross, seg, 2, p->mem + (size_t)v0 * D, D, n, p->core[core].lin, p->fine);
}

/* (2) of a layer: attention and the feed-forward part of a chunk */
static void item_rest(void *arg, int i, int core)
{
    pass *p = arg;
    scratch *s = &p->core[core];
    const layer *l = p->l;
    int v0 = i * p->chunk, n = p->n - v0 < p->chunk ? p->n - v0 : p->chunk;
    float *x = p->x + (size_t)v0 * D;
    cz_nn_seg to_t = {0, D, s->t, D}, to_o = {0, D, s->o, D}, to_h = {0, FF, s->h, FF};
    T(2, cz_nn_attend(p->keys, p->q + (size_t)v0 * D, D, n, s->o, D, s->att));
    T(3, cz_nn_linear_apply(&l->proj, &to_t, 1, s->o, D, n, s->lin, p->fine));
    cz_nn_add(x, s->t, n * D);
    const norm *last = &l->n2;
    if (p->mem_keys) {
        for (int v = 0; v < n; v++)
            cz_nn_norm(l->n2.gain, l->n2.bias, x + v * D, s->t + v * D, D);
        cz_nn_linear_apply(&l->cross, &to_o, 1, s->t, D, n, s->lin, p->fine);
        T(2, cz_nn_attend(p->mem_keys, s->o, D, n, s->h, D, s->att));
        cz_nn_linear_apply(&l->cross_proj, &to_t, 1, s->h, D, n, s->lin, p->fine);
        cz_nn_add(x, s->t, n * D);
        last = &l->n3;
    }
    T(0, for (int v = 0; v < n; v++)
        cz_nn_norm(last->gain, last->bias, x + v * D, s->t + v * D, D));
    T(4, cz_nn_linear_apply(&l->up, &to_h, 1, s->t, D, n, s->lin, p->fine));
    T(7, cz_nn_relu(s->h, n * FF));
    T(5, cz_nn_linear_apply(&l->down, &to_t, 1, s->h, FF, n, s->lin, p->fine));
    cz_nn_add(x, s->t, n * D);
}

/* each character's six slots */
static void item_expand(void *arg, int i, int core)
{
    pass *p = arg;
    int v0 = i * CHUNK, n = p->n - v0 < CHUNK ? p->n - v0 : CHUNK;
    cz_nn_seg seg = {0, SLOTS * D, p->x + (size_t)v0 * SLOTS * D, SLOTS * D};
    cz_nn_linear_apply(&p->y->expand, &seg, 1, p->mem + (size_t)v0 * D, D, n, p->core[core].lin, p->fine);
}

static int best(const float *v, int n)
{
    int b = 0;
    for (int i = 1; i < n; i++)
        b = v[i] > v[b] ? i : b;
    return b;
}

static uint32_t sum_of(uint32_t h, const float *x, int n)
{
    for (int i = 0; i < n; i++) {
        uint32_t u;
        memcpy(&u, x + i, 4);
        h = (h ^ u) * 16777619u;
    }
    return h;
}

/* the token of each slot of a chunk */
static void item_tokens(void *arg, int i, int core)
{
    pass *p = arg;
    scratch *s = &p->core[core];
    int v0 = i * p->chunk, n = p->n - v0 < p->chunk ? p->n - v0 : p->chunk;
    cz_nn_seg seg = {0, p->y->n_tokens, s->small, MAX_TOKENS};
    for (int v = 0; v < n; v++)
        cz_nn_norm(p->y->norm.gain, p->y->norm.bias, p->x + (size_t)(v0 + v) * D, s->t + v * D, D);
    cz_nn_linear_apply(&p->y->out, &seg, 1, s->t, D, n, s->lin, p->fine);
    for (int v = 0; v < n; v++)
        p->best[v0 + v] = (uint16_t)best(s->small + v * MAX_TOKENS, p->y->n_tokens);
}

/* false: cancelled */
static bool layers(const cz_nn_env *env, pass *p, const layer *l, int count)
{
    for (; count--; l++) {
        p->l = l;
        if (p->mem_keys) {
            if (!cz_nn_run(env, (p->mem_keys->n + CHUNK - 1) / CHUNK, item_mem, p))
                return false;
            cz_nn_keys_pack(p->mem_keys);
        }
        if (!cz_nn_run(env, (p->n + p->chunk - 1) / p->chunk, item_qkv, p))
            return false;
        T(6, cz_nn_keys_pack(p->keys));
        if (!cz_nn_run(env, (p->n + p->chunk - 1) / p->chunk, item_rest, p))
            return false;
    }
    return true;
}

/* ================================================================ a sentence */

typedef struct {
    char *p, *end;
    bool full;
} writer;

static void put(writer *w, const void *s, size_t n)
{
    if ((size_t)(w->end - w->p) <= n) {
        w->full = true;
        return;
    }
    memcpy(w->p, s, n);
    w->p += n;
    *w->p = 0;
}

static bool is(const kana *k, const char *s) { return k->len == strlen(s) && !memcmp(k->s, s, k->len); }

static bool has(const char *set, const kana *k)
{
    for (; k->len >= 3 && *set; set += 3)
        if (!memcmp(set, k->s + k->len - 3, 3))
            return true;
    return false;
}

typedef struct {
    uint8_t id;
    bool fall, lng;
    uint8_t end; /* 0: the phrase goes on, 1: it ends, 2: and a pause */
} mora;

/* Layer 1 of ja-l1-1: the phonemes of the morae with the pitch of the Tokyo pattern, phrase by phrase. */
static void layer1(const cz_yomi *y, const mora *m, int nm, char final, cz_yomi_sentence *out)
{
    int n = 0, before = -1; /* the vowel of the mora said last; -1: none */
    out->symbols[n] = CZ_YOMI_BOS;
    out->pitch[n++] = 0;
    for (int s = 0, e; s < nm; s = e + 1) {
        int count, nucleus = 0, own = -1; /* own: the last vowel within the phrase, for ー */
        bool after_n = false;
        for (e = s; e + 1 < nm && !m[e].end; e++)
            ;
        count = e - s + 1;
        for (int j = e; j >= s; j--)
            if (m[j].fall)
                nucleus = j - s + 1;
        if (nucleus >= count)
            nucleus = 0;
        for (int j = s; j <= e; j++) {
            const kana *k = &y->morae[m[j].id];
            int k1 = j - s, phones[2], np = 0;
#define HIGH(i) (nucleus == 1 ? (i) == 0 : (i) > 0 && (!nucleus || (i) < nucleus))
            int value = !HIGH(k1) ? 1 : j < e && !HIGH(k1 + 1) ? 3 : 2;
#undef HIGH
            if (j == e && m[j].fall)
                value = 3;
            if (k->bar) {
                if (after_n)
                    phones[np++] = CZ_YOMI_N;
                else if (own >= 0 || before >= 0)
                    phones[np++] = own >= 0 ? own : before;
            } else {
                for (int i = 0; i < k->n_phones; i++)
                    phones[np++] = k->phones[i];
            }
            if (!np)
                continue;
            after_n = np == 1 && phones[0] == CZ_YOMI_N;
            if (vowel(phones[np - 1]))
                own = phones[np - 1];
            if (np == 1 && m[j].lng && ((before == CZ_YOMI_O && phones[0] == CZ_YOMI_U) || (before == CZ_YOMI_E && phones[0] == CZ_YOMI_I)))
                phones[0] = before;
            before = vowel(phones[np - 1]) ? phones[np - 1] : -1;
            for (int i = 0; i < np; i++) {
                out->symbols[n] = (uint8_t)phones[i];
                out->pitch[n++] = (uint8_t)value;
            }
        }
        if (e + 1 < nm) {
            out->symbols[n] = m[e].end == 1 ? CZ_YOMI_SP : CZ_YOMI_PAUSE;
            out->pitch[n++] = 0;
        }
    }
    if (final) {
        out->symbols[n] = final == '?' ? CZ_YOMI_ASK : final == '!' ? CZ_YOMI_EXCLAIM : CZ_YOMI_PAUSE;
        out->pitch[n++] = 0;
    }
    out->symbols[n] = CZ_YOMI_EOS;
    out->pitch[n++] = 0;
    out->n_symbols = n;
}

static size_t work_bytes(int chars, int cores)
{
    size_t slots = (size_t)chars * SLOTS;
    return ((size_t)chars + 2 * slots) * D * 4 + cz_nn_keys_size((int)slots, HEADS, HD) + cz_nn_keys_size(chars, HEADS, HD) +
           (size_t)cores * (scratch_bytes((int)slots) + sizeof(scratch) + 64) + slots * 2 + 64 * 16;
}

size_t cz_yomi_work_size(int chars, int cores)
{
    chars = chars < 1 ? 1 : chars > MAX_CHARS ? MAX_CHARS : chars;
    return work_bytes(chars, cores < 1 ? 1 : cores > CZ_NN_CORES ? CZ_NN_CORES : cores) + 64;
}

static uint32_t since(const cz_nn_env *env, uint64_t *t)
{
    uint64_t now = env->now_us ? env->now_us() : 0, was = *t;
    *t = now;
    return (uint32_t)(now - was);
}

/* the characters' ids -> out; final: the mark the text ends with ('?', '!', '_', 0), for layer 1 */
static int sentence(const cz_yomi *y, const cz_yomi_job *job, const uint16_t *id, int n, bool ends, char final, cz_yomi_sentence *out)
{
    const cz_nn_env *env = &job->env;
    int cores = env->parallel && env->cores > 1 ? (env->cores > CZ_NN_CORES ? CZ_NN_CORES : env->cores) : 1;
    int slots = n * SLOTS, nk = 0, before = 0, nm = 0, r = CZ_YOMI_ENOMEM;
    size_t need = work_bytes(n, cores) + 64;
    void *own = job->work && job->work_size >= need ? NULL : malloc(need);
    uint64_t t0 = env->now_us ? env->now_us() : 0, t = t0;
    cz_nn_arena a;
    cz_nn_keys keys, mem_keys;
    scratch core[CZ_NN_CORES];
    mora *m = NULL;
    cz_nn_arena_init(&a, own ? own : job->work && job->work_size >= need ? job->work : NULL, own ? need : job->work_size);
    float *mem = cz_nn_alloc(&a, (size_t)n * D * 4), *x = cz_nn_alloc(&a, (size_t)slots * D * 4), *q = cz_nn_alloc(&a, (size_t)slots * D * 4);
    void *k1 = cz_nn_alloc(&a, cz_nn_keys_size(slots, HEADS, HD)), *k2 = cz_nn_alloc(&a, cz_nn_keys_size(n, HEADS, HD));
    uint16_t *token = cz_nn_alloc(&a, (size_t)slots * 2);
    for (int i = 0; i < cores; i++) {
        core[i].t = cz_nn_alloc(&a, CHUNK * D * 4);
        core[i].o = cz_nn_alloc(&a, CHUNK * D * 4);
        core[i].h = cz_nn_alloc(&a, CHUNK * FF * 4);
        core[i].small = cz_nn_alloc(&a, CHUNK * MAX_TOKENS * 4);
        core[i].lin = cz_nn_alloc(&a, cz_nn_linear_scratch(FF, CHUNK));
        core[i].att = cz_nn_alloc(&a, cz_nn_attend_scratch(slots, HEADS, HD));
    }
    out->chars = n;
    out->morae = out->n_symbols = 0;
    out->kana[0] = 0;
    out->check = 2166136261u;
    memset(out->us, 0, sizeof(out->us));
    if (a.failed || !(m = malloc(sizeof(*m) * MAX_MORAE)))
        goto done;
    r = CZ_YOMI_ECANCELED;
    scratch *s = &core[0];
    pass p = {.y = y, .x = mem, .q = q, .keys = &keys, .n = n, .chunk = chunk_of(n, cores), .core = core, .best = token, .fine = job->fine};

    /* the characters */
    for (int v0 = 0; v0 < n; v0 += CHUNK) {
        int c = n - v0 < CHUNK ? n - v0 : CHUNK;
        cz_nn_seg seg = {0, D, mem + (size_t)v0 * D, D};
        for (int v = 0; v < c; v++)
            cz_nn_row(&y->embed, id[v0 + v], s->t + v * EMB);
        cz_nn_linear_apply(&y->widen, &seg, 1, s->t, EMB, c, s->lin, job->fine);
        for (int v = 0; v < c; v++) {
            cz_nn_row(&y->pos, (uint32_t)(v0 + v), s->t);
            cz_nn_add(mem + (size_t)(v0 + v) * D, s->t, D);
        }
    }
    cz_nn_keys_init(&keys, k1, n, HEADS, HD);
    if (!layers(env, &p, y->enc, LAYERS))
        goto done;
    out->us[0] = since(env, &t);

    /* six slots each, and the kana they hold */
    p.x = x;
    p.mem = mem;
    if (!cz_nn_run(env, (n + CHUNK - 1) / CHUNK, item_expand, &p))
        goto done;
    for (int k = 0; k < SLOTS; k++) {
        cz_nn_row(&y->slot, (uint32_t)k, s->t);
        for (int i = k; i < slots; i += SLOTS)
            cz_nn_add(x + (size_t)i * D, s->t, D);
    }
    p.n = slots;
    p.chunk = chunk_of(slots, cores);
    cz_nn_keys_init(&keys, k1, slots, HEADS, HD);
    if (!layers(env, &p, y->slots, SLOT_LAYERS) || !cz_nn_run(env, (slots + p.chunk - 1) / p.chunk, item_tokens, &p))
        goto done;
    out->check = sum_of(out->check, x, slots * D);
    uint16_t *kana_id = (uint16_t *)q; /* the queries are free now */
    for (int i = 0; i < slots; i++) {
        int k = token[i];
        if (k && k != before)
            kana_id[nk++] = (uint16_t)k;
        before = k;
    }
    for (int i = 0; i < nk && nm < MAX_MORAE; i++) { /* two kana that are one mora, else one */
        char two[40];
        const kana *ka = &y->tokens[kana_id[i]];
        size_t la = ka->len, lb = 0;
        memcpy(two, ka->s, la);
        if (i + 1 < nk) {
            lb = y->tokens[kana_id[i + 1]].len;
            memcpy(two + la, y->tokens[kana_id[i + 1]].s, lb);
        }
        int found = 1;
        for (int both = lb ? 1 : 0; both >= 0 && found == 1; both--)
            for (int k = 2; k < y->n_morae && found == 1; k++)
                if (y->morae[k].len == la + (both ? lb : 0) && !memcmp(y->morae[k].s, two, y->morae[k].len)) {
                    found = k;
                    i += both;
                }
        if (found > 1)
            m[nm++].id = (uint8_t)found;
    }
    out->us[1] = since(env, &t);

    /* the accents */
    if (nm) {
        for (int i = 0; i < nm; i++) {
            cz_nn_row(&y->mora, m[i].id, x + (size_t)i * D);
            cz_nn_row(&y->mora_pos, (uint32_t)i, s->t);
            cz_nn_add(x + (size_t)i * D, s->t, D);
        }
        p.n = nm;
        p.chunk = chunk_of(nm, cores);
        p.mem_keys = &mem_keys;
        cz_nn_keys_init(&keys, k1, nm, HEADS, HD);
        cz_nn_keys_init(&mem_keys, k2, n, HEADS, HD);
        if (!layers(env, &p, y->acc, ACC_LAYERS))
            goto done;
        for (int i = 0; i < nm; i++) {
            float f[4], b[4], l[4];
            cz_nn_seg to_f = {0, 2, f, 4}, to_b = {0, 3, b, 4}, to_l = {0, 2, l, 4};
            cz_nn_norm(y->acc_norm.gain, y->acc_norm.bias, x + (size_t)i * D, s->t, D);
            out->check = sum_of(out->check, s->t, D);
            cz_nn_linear_apply(&y->fall, &to_f, 1, s->t, D, 1, s->lin, job->fine);
            cz_nn_linear_apply(&y->boundary, &to_b, 1, s->t, D, 1, s->lin, job->fine);
            cz_nn_linear_apply(&y->lng, &to_l, 1, s->t, D, 1, s->lin, job->fine);
            m[i].fall = f[1] > f[0];
            m[i].end = (uint8_t)(i + 1 == nm ? 0 : best(b, 3));
            m[i].lng = l[1] > l[0];
        }
    }
    writer w = {out->kana, out->kana + sizeof(out->kana), false};
    bool fell = false;
    for (int i = 0; i < nm; i++) {
        const kana *k = &y->morae[m[i].id], *was = i ? &y->morae[m[i - 1].id] : NULL;
        int end = i + 1 == nm ? 2 : m[i].end;
        /* the u of a last desu, masu is whispered */
        bool su = is(k, "ス") && end == 2 && (i + 1 < nm || ends) && was && (is(was, "デ") || is(was, "マ"));
        bool long_one = was && ((is(k, "ウ") && has("オコソトノホモヨロヲゴゾドボポォョ", was)) || (is(k, "イ") && has("エケセテネヘメレゲゼデベペェ", was)));
        if (su)
            put(&w, "_", 1);
        if (long_one && m[i].lng)
            put(&w, "ー", 3);
        else
            put(&w, k->s, k->len);
        if (m[i].fall && !fell) {
            put(&w, "'", 1);
            fell = true;
        }
        if (end && i + 1 < nm)
            put(&w, end == 1 ? "/" : "、", end == 1 ? 1 : 3);
        if (end)
            fell = false;
    }
    out->morae = nm;
    if (nm)
        layer1(y, m, nm, final, out);
    out->us[2] = since(env, &t);
    out->us[3] = (uint32_t)(t - t0);
    r = w.full ? CZ_YOMI_ENOMEM : 0;
done:
    free(m);
    free(own);
    return r;
}

static bool letter(uint32_t c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }

/* The kana of the English words at s: the longest entry of words.tsv, whose lines are "words in small letters, tab, kana" in order
 * of the alphabet. Entries of one word have four letters or more. */
static const char *english(const char *words, const char *s, int *used, int *len)
{
    const char *found = NULL;
    int most = 0;
    if (!words)
        return NULL;
    for (const char *l = strchr(words, '\n'); l && *++l; l = strchr(l, '\n')) {
        int i = 0;
        if (*l != (*s | 32))
            continue;
        while (l[i] && l[i] != '\t' && l[i] == (s[i] == ' ' ? ' ' : s[i] | 32))
            i++;
        if (l[i] == '\t' && !letter((unsigned char)s[i]) && i > most) {
            const char *k = l + i + 1;
            most = i;
            found = k;
            *len = (int)strcspn(k, "\r\n");
        }
    }
    *used = most;
    return found;
}

/* a mark, not a letter, digit or kana: 1; a question mark: 2; an exclamation mark: 4 */
static int mark(uint32_t c)
{
    if (c == '?')
        return 2;
    if (c == '!')
        return 4;
    if (c < 0x80)
        return c > ' ' && c != '_' && !letter(c) && !(c >= '0' && c <= '9');
    return (c >= 0xa1 && c <= 0xbf) || (c >= 0x2000 && c <= 0x206f) || (c >= 0x3001 && c <= 0x3004) || (c >= 0x3008 && c <= 0x3020) ||
           c == 0x30fb || (c >= 0xff5f && c <= 0xff65) || (c >= 0xffe0 && c <= 0xffee);
}

int cz_yomi_read(const cz_yomi *y, const cz_yomi_job *job, const char **text, cz_yomi_sentence *out)
{
    static const cz_yomi_job plain;
    uint16_t id[MAX_CHARS];
    int max = job && job->max_chars > 0 && job->max_chars < MAX_CHARS ? job->max_chars : MAX_CHARS, unknown = 0, l = 1;
    job = job ? job : &plain;
    for (const char *s = *text;;) {
        int n = 0, depth = 0, trail = 0;
        bool inside = false, any = false, stop; /* inside a run of letters; something to read */
        uint32_t c;
        for (;; s += l) {
            c = *s ? code((const uint8_t *)s, &l) : 0;
            if (c >= 0xff01 && c <= 0xff5e)
                c -= 0xfee0; /* wide forms of ASCII */
            else if (c == 0x3000)
                c = ' ';
            else if (c == 0xb5)
                c = 0x3bc; /* the micro sign is the Greek letter to the model (NFKC, as the reference does) */
            int used = 0, len = 0;
            const char *kana = letter(c) && !inside ? english(y->words, s, &used, &len) : NULL;
            inside = letter(c);
            if (kana && n + len / 3 < max) {
                for (int i = 0, k; i < len; i += k)
                    id[n++] = (uint16_t)char_id(y, code((const uint8_t *)kana + i, &k));
                s += used;
                l = 0;
                any = true;
                inside = false;
                trail = 0;
                continue;
            }
            if (c == 0x300c || c == 0x300e || c == '(' || c == '[')
                depth++;
            else if ((c == 0x300d || c == 0x300f || c == ')' || c == ']') && depth)
                depth--;
            stop = !c || c == '\n' || ((c == 0x3002 || c == '?' || c == '!') && !depth);
            if (!stop || (c && c != '\n')) { /* the mark that ends a sentence is read too */
                int i = char_id(y, c);
                if (stop && n == max)
                    n--;
                unknown += i == 1 && !stop;
                id[n++] = (uint16_t)i;
                any = any || (!stop && c != ' ' && c != 0x3001 && c != ',');
                trail = c == ' ' ? trail : mark(c) ? trail | mark(c) : 0;
            }
            if (stop || n == max)
                break;
        }
        if (c)
            s += l;
        *text = s;
        out->unknown = unknown;
        if (any) {
            int r = sentence(y, job, id, n, stop, (char)(trail & 2 ? '?' : trail & 4 ? '!' : trail ? '_' : 0), out);
            if (r < 0)
                return r;
            out->end = (char)(c == '?' ? '?' : c == '!' ? '!' : stop ? '.' : ',');
            if (out->morae)
                return 1;
        }
        if (!c) {
            out->chars = out->morae = out->n_symbols = 0;
            out->kana[0] = 0;
            return 0;
        }
    }
}

int cz_yomi_kana(const cz_yomi *y, const cz_yomi_job *job, const char *text, char *out, size_t size, cz_yomi_sentence *one)
{
    cz_yomi_sentence *s = one ? one : malloc(sizeof(*s));
    writer w = {out, out + size, false};
    int unknown = 0, r = CZ_YOMI_ENOMEM;
    if (size)
        *out = 0;
    while (s && size && (r = cz_yomi_read(y, job, &text, s)) > 0) {
        unknown += s->unknown;
        put(&w, s->kana, strlen(s->kana));
        put(&w, s->end == '?' ? "？" : s->end == ',' ? "、" : "。", 3);
    }
    if (!r)
        r = w.full ? CZ_YOMI_ENOMEM : unknown + s->unknown;
    if (!one)
        free(s);
    return r;
}
