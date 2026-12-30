/* Layout after changes by scripts (lib/web/blood/again.blood): the same page as laid out whole.  Included by session_test.c.
 * Random changes to a page of many kinds of boxes; after each, operation 178 compares the boxes with those of a new layout. */
enum { AGAIN_NODES = 60, AGAIN_ROUNDS = 260 };
static unsigned a_seed;
static unsigned a_rnd(unsigned n) { a_seed = a_seed * 1103515245u + 12345u; return (a_seed >> 16) % n; }

static const char *const a_sheet =
    "<!doctype html><style>*{box-sizing:border-box}body{margin:4px;font:14px/18px sans-serif}.a{color:#c00}.b{font-size:19px}.c{display:none}.d{padding:5px;border:2px solid}"
    ".e{float:left;width:90px}.f{position:absolute;top:30px;right:4px;width:70px}.g{display:flex;gap:4px}.h:before{content:'* ';color:green}.i{width:60%}.j{transform:translate(9px,4px)}"
    ".k{visibility:hidden}.l{opacity:.5}.m{position:sticky;top:0}.n{display:inline-block;width:80px}.o{display:grid;grid-template-columns:1fr 2fr}.p{overflow-x:auto;white-space:nowrap;width:120px}"
    ".q{position:fixed;bottom:0;left:0}.r:after{content:counter(z);counter-increment:z}.s{height:40px;overflow:hidden}.t{text-align:right}.u{display:inline}.v>*{margin:7px}.w+*{color:blue;padding-left:9px}"
    "table{border-collapse:collapse}td{border:1px solid;padding:2px}</style>";
static const char *const a_bits[] = {
    "<p id=e%d class=%c>A paragraph of some words that need more than one line, with <b>bold ones</b> and <a href=/x>a link</a>.</p>",
    "<div id=e%d class=%c>A box <span>with a span</span></div>", "<ul id=e%d class=%c><li>one</li><li>two <i>2</i></li></ul>",
    "<table id=e%d class=%c><tr><td>cell</td><td>another cell</td></tr><tr><td colspan=2>both</td></tr></table>",
    "<div id=e%d class=%c><p>inside</p><input value=field size=6><button>Press</button></div>",
    "<details id=e%d class=%c><summary>Sum</summary><p>hidden text</p></details>", "<pre id=e%d class=%c>code that\n  goes on\n</pre>",
    "<select id=e%d class=%c><option>First<option selected>Second</select>", "<section id=e%d class=%c><h3>Title</h3><img src=no.png alt=lost width=30 height=20><img src=square.png> text</section>",
};
static const char *const a_styles[] = { "", "color:red", "width:50%", "margin:9px 3px", "display:none", "height:30px", "font-weight:bold", "display:block;float:right", "background:#fe8", "line-height:30px", "position:relative;left:5px", "min-width:400px" };
static const char *const a_texts[] = { "x", "Other words", "A much longer text than there was before, so that lines are added below it", "", "\xe6\xbc\xa2\xe5\xad\x97 and kana" };
static const char *const a_attrs[][2] = { { "hidden", "" }, { "data-x", "1" }, { "title", "t" }, { "open", "" }, { "aria-label", "x" }, { "value", "typed" }, { "width", "44" }, { "dir", "rtl" }, { "align", "right" } };

static dom_t a_dom[AGAIN_ROUNDS * 8];
static step_t a_step[AGAIN_ROUNDS * 14 + 8];
static char a_text[AGAIN_ROUNDS * 8][256];
static unsigned char a_px[W * H * 4];
static char a_urls[sizeof g_urls];
static int a_nlinks, a_nd, a_ns, a_ways[3], a_bad;

static int a_op(unsigned op, unsigned x, unsigned y, unsigned z, const char *s, const char *t, int to)
{
    snprintf(a_text[a_nd], sizeof a_text[0], "%s", s);
    a_dom[a_nd] = (dom_t){ { op, x, y, z }, a_text[a_nd], t, ANY, NULL, to };
    a_step[a_ns++] = (step_t){ 6, (unsigned)a_nd, NULL, NULL, NULL };
    return a_nd++;
}

static void again_answer(const uint8_t *text, size_t n)
{
    char got[2048];
    snprintf(got, sizeof got, "%.*s", (int)n, (const char *)text);
    char *bar = strchr(got, '|');
    if (!bar || bar[1]) {
        if (a_bad++ < 6) printf("     after step %d: %.600s\n", g_at, got);
    }
    sscanf(got, "%d %d %d", &a_ways[0], &a_ways[1], &a_ways[2]);
    if (getenv("WHY") && bar) printf("why %.*s\n", (int)(bar - got), got);
}

static void again_drawn(const char *how, const unsigned char *px)
{
    int most = 0;                                            /* a scaled picture painted for the second time may be off by 2 */
    for (size_t i = 0; i < sizeof a_px; i++)
        most = abs(a_px[i] - px[i]) > most ? abs(a_px[i] - px[i]) : most;
    if (!strcmp(how, "@same") && (most > 2 || strcmp(a_urls, g_urls) || a_nlinks != g_links) && a_bad++ < 6)
    {
        if (getenv("DIFF")) { char f[256]; snprintf(f, sizeof f, "%s-%d.raw", getenv("DIFF"), a_bad); FILE *o = fopen(f, "wb"); if (o) { fwrite(a_px, 1, sizeof a_px, o); fwrite(px, 1, sizeof a_px, o); fclose(o); } }
        printf("     after step %d: off by %d, %d links for %d\n", g_at, most, a_nlinks, g_links);
    }
    memcpy(a_px, px, sizeof a_px);
    strcpy(a_urls, g_urls);
    a_nlinks = g_links;
}

static void a_pick(int reg)
{
    char s[24];
    snprintf(s, sizeof s, a_rnd(4) ? "#e%u" : "#e%u>:last-child", a_rnd(AGAIN_NODES));
    a_op(11, 0, 1, 0, s, "", reg);
}

/* kinds: 0 all, 1 classes and styles only, 2 text only, 3 new and moved nodes only */
static void a_change(int kinds)
{
    static int more = 1000;
    char s[256];
    a_pick(0);
    switch (kinds == 1 ? a_rnd(3) : kinds == 2 ? 3 : kinds == 3 ? 5 + a_rnd(4) : (int)a_rnd(10)) {
    case 0: case 1:
        snprintf(s, sizeof s, a_rnd(2) ? "%c" : "%c %c", 'a' + a_rnd(23), 'a' + a_rnd(23));
        a_op(3, R(0), 0, 0, "class", strdup(s), -1);
        break;
    case 2: a_op(3, R(0), 0, 0, "style", a_styles[a_rnd(12)], -1); break;
    case 3: a_op(11, R(0), 1, 0, "b,i,span,li,td,p,h3", "", 1); a_op(7, R(1), 0, 0, a_texts[a_rnd(5)], "", -1); break;
    case 4: case 9: { unsigned k = a_rnd(9); a_op(a_rnd(3) ? 3 : 4, R(0), 0, 0, a_attrs[k][0], a_attrs[k][1], -1); break; }
    case 5: a_op(10, R(0), 0, 0, "", "", -1); break;
    case 6: a_pick(1); a_op(9, R(1), R(0), ~0u, "", "", -1); break;
    default:
        snprintf(s, sizeof s, a_bits[a_rnd(9)], more++, 'a' + a_rnd(23));
        a_op(1, R(0), 0, 0, "", "", 2);                      /* its parent */
        a_op(15, R(2), 0, 0, s, "", 3);
        a_op(9, R(2), R(3), R(0), "", "", -1);
    }
}

static void again_run(int k, unsigned from, unsigned to)
{
    static const char *const kinds[] = { "all kinds of changes", "classes and styles", "texts", "nodes" };
    size_t n = 0;
    g_live = 1;
        for (unsigned seed = from; seed <= to; seed++) {
            a_seed = seed * 77 + (unsigned)k;
            n = (size_t)snprintf(g_html, sizeof g_html, "%s<div id=root>", a_sheet);
            for (int i = 0; i < AGAIN_NODES; i++) {
                n += (size_t)snprintf(g_html + n, sizeof g_html - n, a_bits[a_rnd(9)], i, 'a' + (a_rnd(3) ? 0 : a_rnd(23)));
                if (i % 7 == 3) n += (size_t)snprintf(g_html + n, sizeof g_html - n, "<div class=%c>", 'a' + a_rnd(23));
                if (i % 7 == 6) n += (size_t)snprintf(g_html + n, sizeof g_html - n, "</div>");
            }
            a_nd = a_ns = 0;
            a_step[a_ns++] = (step_t){ 1, 0, "@html", NULL, NULL };
            for (int i = 0; i < AGAIN_ROUNDS && a_nd < (int)(sizeof a_dom / sizeof *a_dom) - 24; i++) {
                for (unsigned c = 1 + a_rnd(3); c; c--) a_change(k);
                switch (a_rnd(14)) {                         /* what the app does in between */
                case 0: a_step[a_ns++] = (step_t){ 5, 0, "", NULL, NULL }; break;
                case 1: a_step[a_ns++] = (step_t){ 2, a_rnd(900), NULL, NULL, NULL }; break;
                case 2: a_step[a_ns++] = (step_t){ 9, a_rnd(900), NULL, NULL, NULL }; break;
                case 3: a_step[a_ns++] = (step_t){ 10, a_rnd(900), NULL, NULL, NULL }; break;
                }
                a_op(178, 0, 0, 0, "", "", -1);
                if (!a_rnd(6)) {                             /* and painted and reported so: before and after a whole layout */
                    unsigned top = a_rnd(1500);
                    for (unsigned whole = 0; whole < 2; whole++) {
                        if (whole) a_op(178, 0, 1, 0, "", "", -1);
                        a_step[a_ns++] = (step_t){ 5, 0, "", NULL, NULL };
                        a_step[a_ns++] = (step_t){ 2, top, NULL, NULL, whole ? "@same" : "@keep" };
                    }
                }
            }
            a_step[a_ns++] = (step_t){ 0 };
            g_dom = a_dom;
            a_ways[0] = a_ways[1] = a_ways[2] = 0;
            int bad = a_bad;
            char what[128];
            int rc = run(a_step);
            snprintf(what, sizeof what, "%s (%u): laid out as anew, %d by styles, %d in part, %d whole", kinds[k], seed, a_ways[0], a_ways[1], a_ways[2]);
            check(rc == 1 && a_bad == bad, what);
        }
}

static void again_tests(void)
{
    for (int k = 0; k < 4; k++)
        again_run(k, 1, AGAIN_SEEDS);
}
