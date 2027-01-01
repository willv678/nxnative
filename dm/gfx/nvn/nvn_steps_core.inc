// Added steps (DM_NVN_STEPS=<file>): full-screen passes of a recipe's own, run inside the game's frame. This file is what every graphics API shares: the file's format, what is remembered of a
// frame, which step runs when, and what it gets. nvn_steps.inc (NVN) and ../vk/vk_steps.inc (Vulkan) include it with what is theirs: how a draw's textures, blocks and targets are found, and how
// a step is encoded. Each has a copy of its own (all static); a game uses one of them.
//
// A patched shader can only change what one pass of the game draws, with what that pass has bound. An effect that needs the finished sky, the distances and the sun together, a blur of
// its own, half size or the frame before has no pass to live in. The file names such passes, one line each ('#' starts a comment):
//
//   watch <name> tex <fs key> <reg>                   the texture a draw of this fragment shader has in NVN texture slot <reg> (the pass dump's `tex reg`). Vulkan: <reg> is <set>.<binding>, see vk_steps.inc
//   watch <name> cb  <fs key> <reg> <offset> <bytes>  a piece of its uniform block in slot <reg>, copied when the draw is replayed
//   watch <name> cbv <fs key> <reg> <offset> <bytes>  the same from the blocks of the vertex shader it is drawn with: where a game that lights while it draws keeps its camera (Bayonetta)
//   watch <name> depth <fs key>                       the depth buffer it is drawn with, as it is when a step reads it: for a game without a texture of distances
//
// Every <fs key> can be a list, key,key,...: the variants of one pass, or of a game's whole shader program. A step runs before the first draw of any of them.
//
//   step  <name> before <fs key> <file.metal> <kernel>   size <n> [most <n>] [fmt rgba16f|r16f|rg16f|r8|rg11b10f] in <input> ...
//   draw  <name> before <fs key> <file.metal> <fragment> onto <texture watch>|target [mix mul] in <input> ...
//
// `size 2 most 900`: half the size, and smaller than that where the result would be more than 900 high. Soft light costs no more at 4K than at 1800p then.
//
// `after <fs key>` in place of `before`: right before the draw that follows the first one of these, whatever it is. For a pass every scene has, when what follows it differs from scene to
// scene (Super Mario Odyssey's light). `target` is then what that pass drew to.
//
// `idle <a><=<b>` before `in`, once or up to four times: in a frame where one of these holds the step has nothing to add and rests: not encoded at all, and neither is any step that reads its
// result. When every step of a place rests, the game's own render pass goes on as if there were none, so a 4K target is not loaded and stored again. a and b are a number, or
// [<number>*]<cb watch>:<n>[,<n>...]: float n of that watch, the largest when there are several: `idle sun:4,5,6<=0.665*sun:3`, `idle 1<=weather:4`.
//   The test is made here, on the same copied bytes the step's shader would get, so it is this frame's own and frames on their way to the GPU share nothing. An indirect draw with arguments
//   from a kernel would keep the kernels, a barrier and the pass with its load and store. The rule must only hold where the shader adds nothing; the shader still has to be right without it.
//   After a rest prev:<step> starts again (prev_ok 0).
//
//   view  <width>                                     only draws to a colour target at least this wide count, for every line: a game that lights a small second view with the same shaders
//
//   jitter <step>                                     the game's view is moved by a part of a pixel, another one each frame (8 in turn, nst_shake), for a step that puts several frames together
//   Only draws with a depth test onto a colour target of that step's size are moved, by the viewport alone, and only when the step ran in the frame before: a menu or a scene without it
//   stands still. nst_params.shake tells the steps which of the 8 this frame has, 1 to 8, and 0 for none. NVN only.
//
// `target` needs no watch: it is the first colour target the game's draw at the step's place is about to draw to, as an input of a step or in `onto`.
// A name can have several watch lines (the variants of one pass): the latest one seen in the frame counts. A step runs once a frame, right before the first draw of its `before` shader,
// in the file's order. `size 2` is half the first texture input's width and height, rounded up. An input is a watch, an earlier step's name, or prev:<step>, its result of the frame before.
// A step whose watches were not all seen in this frame is left out, with every step that reads it, so a scene that is drawn another way keeps the game's own picture.
//
// Kernel:   texture(0) its output (write), texture(1..) the texture inputs in order; buffer(0) nst_params, buffer(1..) the cb inputs in order; dispatched over the output's pixels.
// Fragment: texture(0..) the texture inputs, the same buffers; [[position]] is in the target's pixels. The target becomes  colour.rgb + target.rgb * colour.a : light is added, shade multiplies.
//           With `mix mul` it becomes  target.rgb * colour.rgb : one channel can be shaded alone.
//           It cannot sample the texture it draws onto, but [[color(0)]] is this pixel of it; a step before it can sample it.
// With DM_NVN_STEPS_LIVE=1 the file and its shaders are read again when they change (a tuning aid).
// What the including file has defined before this one:
//   nst_more                     type: what a watch keeps besides its texture      NST_TABLE, NST_DRAWN   types: a step's argument table; what a draw is known by (it has nst_gen and nst_role)
//   NST_LOG, NST_RED, NST_NOTE   a line in the log; a [RED] one, once per key; a line of the pass dump
//   NST_LIGHT                    only where the host adds a light of its own to the picture (../vk/vk_light.h): the bytes of its block. It comes with nst_light
//   nst_frame, nst_home, nst_slot, nst_key_of, nst_reads, nst_width                nst_lib, nst_cps, nst_pso, nst_table, nst_table_drop, nst_drop, nst_drop_tex, nst_made
// and after it, declared here: nst_take, nst_target, nst_forget, nst_input_tex, nst_onto, nst_encode, nst_close, nst_cut
#include <sys/stat.h>
#include <QuartzCore/QuartzCore.h>   // CACurrentMediaTime
enum { NST_WATCH = 48, NST_STEP = 48, NST_IN = 12, NST_CB = 1024, NST_KEYS = 8192, NST_IDLE = 4 };
typedef struct { float out_size[4], in_size[4]; uint32_t frame, prev_ok; float time; uint32_t shake; } nst_params;   // sizes: w, h, 1 / w, 1 / h (the first texture input's in in_size); time: seconds, from 1 to 3601 and round again, one value for a whole frame
// What moves in an added pass goes by the clock: a game's frames come at 30, 60 or 120 a second. Every step of a frame gets the same time
static float nst_clock(uint64_t f) { static uint64_t of = ~0ull; static float t; if (f != of) { of = f; t = (float)(1.0 + fmod(CACurrentMediaTime(), 3600.0)); } return t; }
typedef struct { char name[24], (*key)[17]; int nkey, cb, ds, vs, reg; uint32_t off, len; uint64_t frame, seq; __strong id<MTLTexture> tex; nst_more t; uint8_t bytes[NST_CB]; } nst_watch;
typedef struct { int kind; char name[24]; } nst_in;   // 0 watch, 1 step, 2 the step's result of the frame before, 3 the target of the game's draw
typedef struct { char name[24]; float k; int n; uint16_t at[8]; } nst_side;   // k times the largest of these floats of a watch; without a watch the number k
typedef struct { char name[24], (*key)[17], onto[24], file[512], func[64]; int nkey, after, draw, mul, div, most, nin; MTLPixelFormat fmt; nst_in in[NST_IN]; int nidle; nst_side idle[NST_IDLE][2];
                 __strong id<MTLComputePipelineState> cps; __strong id<MTLFunction> ff; __strong NSMutableDictionary<NSNumber *, id<MTLRenderPipelineState>> *rps;
                 __strong NST_TABLE at; __strong id<MTLTexture> out[2]; int cur; uint64_t frame, before, tried, due, rest; int bad, told, rested; } nst_step;   // out[cur]: the result of `frame`, the other one that of `before`
static int g_nst_on = -1; static char g_nst_path[1024]; static uint64_t g_nst_gen = 1, g_nst_seq; static long g_nst_mtime; static int g_nst_live;
static char g_nst_shaker[24];   // the step named by `jitter`
static nst_watch *g_nst_w; static nst_step *g_nst_s; static int g_nst_nw, g_nst_ns, g_nst_view; static id<MTLFunction> g_nst_vf; static id<MTLTexture> g_nst_zero;

typedef struct { __strong id<MTLTexture> tx[NST_IN]; const nst_watch *cb[NST_IN]; int nt, nb; nst_params q; } nst_job;   // what a step gets: its textures and number blocks in order, and the numbers about sizes and time
static int nst_take(nst_watch *w);                                   // the draw about to be made has it bound: remember it. 0 when it has not
static void nst_target(nst_watch *w);                                // the draw's first colour target, when a step can use it: w->tex stays nil otherwise
static void nst_forget(nst_watch *w);                                // let go of what nst_more holds
static id<MTLTexture> nst_input_tex(nst_watch *w, uint64_t f, int target);   // as a step reads it; nil: it cannot be read (said why)
static id<MTLTexture> nst_onto(nst_step *s, nst_watch *w, uint64_t f, MTLSize *size);   // as a step draws onto it, and how much of it; nil: it cannot be drawn to
static int nst_encode(nst_step *s, nst_job *j, id<MTLTexture> d, const nst_watch *onto, id<MTLRenderPipelineState> rps);   // d: the target of a draw (rps), or a kernel's output
#ifdef NST_LIGHT
static void nst_light(const nst_step *s, uint64_t f, const nst_watch *at);   // before a step runs: whether the host's own light has to come first
#endif
static void nst_close(void);                                         // ends what the steps have open
static void nst_cut(void);                                           // ends the game's render pass, before the first step of a place

static long nst_file_time(const char *p) { struct stat st; return stat(p, &st) ? 0 : (long)st.st_mtimespec.tv_sec * 1000 + st.st_mtimespec.tv_nsec / 1000000; }
static long nst_time(void) { long t = nst_file_time(g_nst_path); for (int i = 0; i < g_nst_ns; i++) t = MAX(t, nst_file_time(g_nst_s[i].file)); return t; }
static int nst_watch_named(const char *n) { for (int i = 0; i < g_nst_nw; i++) if (!strcmp(g_nst_w[i].name, n)) return i; return -1; }
static int nst_step_named(const char *n, int before) { for (int i = 0; i < before; i++) if (!strcmp(g_nst_s[i].name, n)) return i; return -1; }
static int nst_pf(const char *s, MTLPixelFormat *out) {
    static const struct { const char *n; MTLPixelFormat f; } f[] = {{"rgba16f", MTLPixelFormatRGBA16Float}, {"r16f", MTLPixelFormatR16Float}, {"rg16f", MTLPixelFormatRG16Float}, {"r8", MTLPixelFormatR8Unorm}, {"rg11b10f", MTLPixelFormatRG11B10Float}, {"r32f", MTLPixelFormatR32Float}};
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) if (!strcmp(f[i].n, s)) { *out = f[i].f; return 1; }
    return 0;
}
static int nst_key(char d[17], const char *s) { if (strlen(s) < 16 || strspn(s, "0123456789abcdef") < 16) return 0; memcpy(d, s, 16); d[16] = 0; return 1; }
// key,key,... into a list of its own
static const char *nst_keys(char *l, char (**list)[17], int *n) {
    int most = 1; for (const char *c = l; *c; c++) most += *c == ','; if (most > NST_KEYS) return "too many keys";
    *list = calloc((size_t)most, sizeof **list); *n = 0; if (!*list) return "no memory";
    for (char *k; (k = strsep(&l, ","));) if (!nst_key((*list)[(*n)++], k)) return "a shader key is 16 hex digits";
    return NULL;
}
static int nst_has(char (*list)[17], int n, const char *key) { for (int i = 0; i < n; i++) if (!strncmp(key, list[i], 16)) return 1; return 0; }
static const char *nst_input(nst_step *s, const char *w) {
    if (s->nin >= NST_IN) return "too many inputs";
    nst_in *in = &s->in[s->nin++]; const char *n = !strncmp(w, "prev:", 5) ? w + 5 : w; strlcpy(in->name, n, sizeof in->name);
    if (n != w) { in->kind = 2; return NULL; }   // checked once every step is known
    if (!strcmp(n, "target")) { in->kind = 3; return NULL; }
    in->kind = nst_step_named(n, g_nst_ns) >= 0; if (in->kind || nst_watch_named(n) >= 0) return NULL;
    return "an input is neither a watch nor an earlier step";
}
// One side of an `idle` rule
static const char *nst_side_of(nst_side *s, char *w) {
    static const char *const form = "idle is <a><=<b>, each a number or [<number>*]<cb watch>:<n>[,<n>...]"; char *e = w; s->k = *w && strchr("0123456789.-", *w) ? strtof(w, &e) : 1;
    if (e != w && !*e) return isfinite(s->k) ? NULL : form;
    if (e != w && *e++ != '*') return form;
    char *l = strchr(e, ':'); if (!l || l == e || !isfinite(s->k)) return form; *l++ = 0; strlcpy(s->name, e, sizeof s->name);
    for (char *n; (n = strsep(&l, ","));) {
        char *z; unsigned long at = strtoul(n, &z, 10); if (*n < '0' || *n > '9' || *z || s->n >= (int)(sizeof s->at / sizeof *s->at)) return form;
        int cb = 0; for (int i = 0; i < g_nst_nw; i++) if (!strcmp(g_nst_w[i].name, s->name)) { if (!g_nst_w[i].cb || at >= g_nst_w[i].len / 4) return "idle reads a number its watch does not have"; cb = 1; }
        if (!cb) return "idle names no cb watch"; s->at[s->n++] = (uint16_t)at;
    }
    return NULL;
}
// One line → NULL, or what is wrong with it
static const char *nst_line(char *line, const char *dir) {
    char *hash = strchr(line, '#'); if (hash) *hash = 0;
    char *a[40]; int n = 0; for (char *p, *c = line; (p = strsep(&c, " \t\r\n")) && n < 40;) if (*p) a[n++] = p;
    if (!n) return NULL;
    if (!strcmp(a[0], "watch")) {
        if (g_nst_nw >= NST_WATCH) return "too many watches"; nst_watch *w = &g_nst_w[g_nst_nw];
#ifdef NST_CROP
        if (n > 5 && !strcmp(a[n - 2], "crop")) { strlcpy(w->t.crop, a[n - 1], sizeof w->t.crop); n -= 2; }
#endif
#ifdef NST_LIGHT
        if (n == 4 && !strcmp(a[2], "light")) {
            int map = !strcmp(a[3], "map"); if ((!map && strcmp(a[3], "block")) || w->t.crop[0]) return "expected watch <name> light map|block";
            strlcpy(w->name, a[1], sizeof w->name); w->t.light = map ? 1 : 2; w->cb = !map; w->len = map ? 0 : NST_LIGHT; g_nst_nw++; return NULL;
        }
#endif
        int vs = n == 7 && !strcmp(a[2], "cbv"), cb = vs || (n == 7 && !strcmp(a[2], "cb")), ds = n == 4 && !strcmp(a[2], "depth");
        if (!cb && !ds && !(n == 5 && !strcmp(a[2], "tex"))) return "expected watch <name> tex <key> <reg>, watch <name> depth <key>, or watch <name> cb|cbv <key> <reg> <offset> <bytes>";
        strlcpy(w->name, a[1], sizeof w->name); w->cb = cb; w->vs = vs; w->ds = ds;
        const char *bad = nst_keys(a[3], &w->key, &w->nkey); if (bad) return bad;
        if (ds) { g_nst_nw++; return NULL; }
        w->reg = nst_slot(a[4], cb); if (cb) { w->off = (uint32_t)strtoul(a[5], NULL, 0); w->len = (uint32_t)strtoul(a[6], NULL, 0); if (!w->len || w->len > NST_CB || (w->len | w->off) & 15) return "a cb piece is 16 to 1024 bytes, in steps of 16"; }
        if (w->reg < 0) return "no such slot";
        g_nst_nw++; return NULL;
    }
    if (!strcmp(a[0], "view")) { if (n != 2 || (g_nst_view = atoi(a[1])) < 1) return "expected view <width>"; return NULL; }
#ifdef NST_JITTER
    if (!strcmp(a[0], "jitter")) { if (n != 2) return "expected jitter <step>"; strlcpy(g_nst_shaker, a[1], sizeof g_nst_shaker); return NULL; }
#endif
#ifdef NST_CROP
    if (!strcmp(a[0], "crop")) { if (n != 2) return "expected crop draw|<watch>"; strlcpy(NST_CROP, a[1], sizeof NST_CROP); return NULL; }
#endif
    int draw = !strcmp(a[0], "draw"); if (!draw && strcmp(a[0], "step")) return "a line is watch, step, draw or view";
    if (g_nst_ns >= NST_STEP) return "too many steps";
    if (n < 8 || (strcmp(a[2], "before") && strcmp(a[2], "after"))) return "expected step|draw <name> before|after <key> <file> <function> ...";
    nst_step *s = &g_nst_s[g_nst_ns]; s->draw = draw; s->after = !strcmp(a[2], "after"); s->div = 1; s->fmt = MTLPixelFormatRGBA16Float; strlcpy(s->name, a[1], sizeof s->name);
    const char *bad = nst_keys(a[3], &s->key, &s->nkey); if (bad) return bad;
    if (a[4][0] == '/') strlcpy(s->file, a[4], sizeof s->file); else snprintf(s->file, sizeof s->file, "%s/%s", dir, a[4]);
    strlcpy(s->func, a[5], sizeof s->func); int i = 6;
    for (; i + 1 < n && strcmp(a[i], "in"); i += 2) {
        if (!draw && !strcmp(a[i], "size")) { s->div = atoi(a[i + 1]); if (s->div < 1 || s->div > 16) return "size is 1 to 16"; }
        else if (!draw && !strcmp(a[i], "most")) { s->most = atoi(a[i + 1]); if (s->most < 1) return "most is a height in pixels"; }
        else if (!draw && !strcmp(a[i], "fmt")) { if (!nst_pf(a[i + 1], &s->fmt)) return "unknown fmt"; }
        else if (!strcmp(a[i], "idle")) {
            char *le = strstr(a[i + 1], "<="); if (!le || s->nidle >= NST_IDLE) return "idle is <a><=<b>, at most four times"; *le = 0;
            const char *e = nst_side_of(&s->idle[s->nidle][0], a[i + 1]); if (!e) e = nst_side_of(&s->idle[s->nidle][1], le + 2); if (e) return e; s->nidle++;
        }
        else if (draw && !strcmp(a[i], "onto")) { strlcpy(s->onto, a[i + 1], sizeof s->onto); int w = nst_watch_named(s->onto); if (strcmp(s->onto, "target") && (w < 0 || g_nst_w[w].cb || g_nst_w[w].ds)) return "onto names no texture watch"; }
        else if (draw && !strcmp(a[i], "mix") && !strcmp(a[i + 1], "mul")) s->mul = 1;
        else return "unknown word before in";
    }
    if (draw && !s->onto[0]) return "a draw needs onto";
    if (i >= n || strcmp(a[i], "in")) return "a step needs in";
    for (i++; i < n; i++) { const char *e = nst_input(s, a[i]); if (e) return e; }
    g_nst_ns++; return NULL;
}
static void nst_free(void) {
    // Frames on their way to the GPU still use these, and Metal 4 command buffers keep nothing alive
    for (int i = 0; i < g_nst_ns; i++) { nst_step *s = &g_nst_s[i]; if (s->cps) nst_drop(s->cps); if (s->at) nst_table_drop(s->at); for (NSNumber *k in s->rps) nst_drop(s->rps[k]); }
    for (int i = 0; i < g_nst_ns; i++) for (int k = 0; k < 2; k++) if (g_nst_s[i].out[k]) nst_drop_tex(g_nst_s[i].out[k]);
    for (int i = 0; i < NST_STEP; i++) { nst_step *s = &g_nst_s[i]; s->cps = nil; s->ff = nil; s->rps = nil; s->at = nil; s->out[0] = s->out[1] = nil; }
    for (int i = 0; i < NST_WATCH; i++) { g_nst_w[i].tex = nil; nst_forget(&g_nst_w[i]); free(g_nst_w[i].key); }   // also of the line that was wrong
    for (int i = 0; i < NST_STEP; i++) free(g_nst_s[i].key);
    memset((void *)g_nst_w, 0, sizeof(nst_watch) * NST_WATCH); memset((void *)g_nst_s, 0, sizeof(nst_step) * NST_STEP); g_nst_nw = g_nst_ns = g_nst_view = 0; g_nst_shaker[0] = 0;
#ifdef NST_CROP
    NST_CROP[0] = 0;
#endif
}
static int nst_load(void) {
    nst_free(); g_nst_gen++;
    FILE *f = fopen(g_nst_path, "r"); if (!f) { NST_LOG("[RED] DM_NVN_STEPS=%s: cannot be read; no added steps", g_nst_path); return 0; }
    char dir[1024]; strlcpy(dir, g_nst_path, sizeof dir); char *sl = strrchr(dir, '/'); if (sl) *sl = 0; else strlcpy(dir, ".", sizeof dir);
    char *line = NULL; size_t room = 0; int no = 0; const char *err = NULL; while (!err && getline(&line, &room, f) > 0) { no++; err = nst_line(line, dir); }
    free(line); fclose(f);
    for (int i = 0; !err && i < g_nst_ns; i++) for (int k = 0; k < g_nst_s[i].nin; k++) if (g_nst_s[i].in[k].kind == 2 && nst_step_named(g_nst_s[i].in[k].name, g_nst_ns) < 0) err = "prev: names no step";
    if (!err && g_nst_shaker[0] && nst_step_named(g_nst_shaker, g_nst_ns) < 0) err = "jitter names no step";
#ifdef NST_CROP
    for (int i = 0; !err && i <= g_nst_nw; i++) { const char *c = i < g_nst_nw ? g_nst_w[i].t.crop : NST_CROP; int at = nst_watch_named(c); if (*c && strcmp(c, "draw") && (at < 0 || g_nst_w[at].cb)) err = "crop names neither draw nor a watch of a texture or depth"; }
#endif
    if (err) { NST_LOG("[RED] DM_NVN_STEPS=%s line %d: %s; no added steps", g_nst_path, no, err); nst_free(); return 0; }
    NSMutableDictionary<NSString *, id<MTLLibrary>> *libs = [NSMutableDictionary dictionary];
    for (int i = 0; i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; NSError *e = nil; id<MTLLibrary> lib = libs[@(s->file)]; const char *why = NULL;
        if (!lib) { NSString *src = [NSString stringWithContentsOfFile:@(s->file) encoding:NSUTF8StringEncoding error:&e]; lib = src ? nst_lib(src, &e) : nil; if (lib) { libs[@(s->file)] = lib; e = nil; } else why = src ? "does not compile" : "cannot be read"; }
        id<MTLFunction> fn = lib ? [lib newFunctionWithName:@(s->func)] : nil;
        if (lib && (!fn || fn.functionType != (s->draw ? MTLFunctionTypeFragment : MTLFunctionTypeKernel))) why = s->draw ? "has no such fragment function" : "has no such kernel";
        if (!why && s->draw) { s->ff = fn; s->rps = [NSMutableDictionary dictionary]; }
        else if (!why && !(s->cps = nst_cps(fn, &e))) why = "gives no pipeline";
        if (!why) { if (!nst_table(&s->at, &e)) why = "gives no argument table"; }
        if (why) { NST_LOG("[RED] added step %s: %s %s (%s)%s%.900s", s->name, s->file, why, s->func, e ? "\n" : "", e ? e.localizedDescription.UTF8String : ""); s->bad = 1; }
    }
    NST_LOG("added steps (DM_NVN_STEPS): %d steps, %d watches from %s", g_nst_ns, g_nst_nw, g_nst_path);
    return g_nst_ns > 0;
}
static __attribute__((noinline, cold)) int nst_init(void) {
    const char *p = getenv("DM_NVN_STEPS"); if (!p || !*p || !strcmp(p, "0")) return g_nst_on = 0;
    char home[1024]; int bare = !strchr(p, '/') && nst_home(home, sizeof home);   // a bare name: beside the app's shaders, as DM_NVN_TEXPACK
    if (bare) snprintf(g_nst_path, sizeof g_nst_path, "%s/%s", home, p); else strlcpy(g_nst_path, p, sizeof g_nst_path);
    const char *l = getenv("DM_NVN_STEPS_LIVE"); g_nst_live = l && atoi(l);
    g_nst_w = calloc(NST_WATCH, sizeof *g_nst_w); g_nst_s = calloc(NST_STEP, sizeof *g_nst_s);
    int ok = nst_load(); g_nst_mtime = nst_time(); return g_nst_on = ok || g_nst_live;
}
// What this draw (its fragment shader) is to the file: bit i a watch line (NST_WATCH), 1 << 63 a step's place, 1 << 62 one a step runs after. Looked up once per shader
static uint64_t nst_role(NST_DRAWN fs) {
    if (fs->nst_gen == g_nst_gen) return fs->nst_role;
    uint64_t r = 0; for (int i = 0; i < g_nst_nw; i++) if (nst_has(g_nst_w[i].key, g_nst_w[i].nkey, nst_key_of(fs)) && nst_reads(fs, &g_nst_w[i])) r |= 1ull << i;
    for (int i = 0; i < g_nst_ns; i++) if (nst_has(g_nst_s[i].key, g_nst_s[i].nkey, nst_key_of(fs))) r |= 1ull << (g_nst_s[i].after ? 62 : 63);
    fs->nst_gen = g_nst_gen; return fs->nst_role = r;
}
static nst_watch *nst_seen(const char *name, uint64_t f) { nst_watch *b = NULL; for (int i = 0; i < g_nst_nw; i++) { nst_watch *w = &g_nst_w[i]; if (w->frame == f && !strcmp(w->name, name) && (!b || w->seq > b->seq)) b = w; } return b; }
static int nst_value(const nst_side *s, uint64_t f, float *v) {
    *v = s->k; if (!s->n) return 1; const nst_watch *w = nst_seen(s->name, f); if (!w) return 0;
    float m = -INFINITY; for (int i = 0; i < s->n; i++) { float x; memcpy(&x, w->bytes + 4 * s->at[i], 4); if (isnan(x)) return 0; m = MAX(m, x); }
    *v = s->k * m; return 1;
}
// Whether the step has nothing to do in this frame: one of its rules holds, or it reads a step that rests. Nothing known (a watch not seen, no number): it does not rest
static int nst_rests(nst_step *s, uint64_t f) {
    int r = 0; float a, b;
    for (int i = 0; !r && i < s->nidle; i++) r = nst_value(&s->idle[i][0], f, &a) && nst_value(&s->idle[i][1], f, &b) && a <= b;
    for (int i = 0; !r && i < s->nin; i++) r = s->in[i].kind == 1 && g_nst_s[nst_step_named(s->in[i].name, g_nst_ns)].rest == f;
    if (!r) return 0;
    if (!s->rested++) NST_LOG("added step %s rests from frame %llu: nothing to add", s->name, (unsigned long long)f);
    NST_NOTE("added step %s rests", s->name); s->rest = s->tried = f; return 1;
}
// Which of the 8 places inside a pixel this frame is drawn from (1 to 8), 0: where the game drew it. One answer for a whole frame. w, h: the size of the targets it is for; x, y: in their pixels,
// each under half a pixel, so a draw over the whole target still covers every pixel's centre
static const float nst_places[8][2] = {{0, -1.f / 6}, {-.25f, 1.f / 6}, {.25f, -7.f / 18}, {-.375f, -1.f / 18}, {.125f, 5.f / 18}, {-.125f, -5.f / 18}, {.375f, 1.f / 18}, {-.4375f, 7.f / 18}};   // Halton 2, 3
static uint32_t nst_shake(uint64_t f, NSUInteger *w, NSUInteger *h) {
    static uint64_t of = ~0ull, gen; static uint32_t is; static NSUInteger sw, sh; if (!g_nst_shaker[0]) return 0;
    if (of != f || gen != g_nst_gen) { of = f; gen = g_nst_gen; is = 0; int i = nst_step_named(g_nst_shaker, g_nst_ns); const nst_step *s = i < 0 ? NULL : &g_nst_s[i]; id<MTLTexture> t = s && s->frame + 1 == f ? s->out[s->cur] : nil; if (t) { is = 1 + (uint32_t)(f & 7); sw = t.width; sh = t.height; } }
    if (w) { *w = sw; *h = sh; } return is;
}
static id<MTLTexture> nst_new(MTLPixelFormat pf, NSUInteger w, NSUInteger h) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO]; d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [g_dev newTextureWithDescriptor:d]; if (t) nst_made(t); return t;
}
// The first layer of an array texture as a plain one, for targets and arrays of one layer: the steps' shaders declare texture2d, and some games make every target an array of one (Super Mario Odyssey). Made from the texture
// under it (see tex_fit_view); kept while it is used, and a second longer
static id<MTLTexture> nst_flat(id<MTLTexture> t, uint64_t f) {
    static struct { __strong id<MTLTexture> v; uint64_t frame; } c[24]; int at = 0; if (t.textureType != MTLTextureType2DArray) return t;
    id<MTLTexture> base = t; NSUInteger l0 = 0, s0 = 0; while (base.parentTexture) { l0 += base.parentRelativeLevel; s0 += base.parentRelativeSlice; base = base.parentTexture; }
    MTLTextureSwizzleChannels w = t.swizzle;
    for (int i = 0; i < 24; i++) {
        id<MTLTexture> v = c[i].v; if (v && c[i].frame + 60 < f) { nst_drop(v); v = c[i].v = nil; c[i].frame = 0; }
        if (c[i].frame < c[at].frame) at = i; if (!v || v.parentTexture != base || v.pixelFormat != t.pixelFormat || v.parentRelativeLevel != l0 || v.parentRelativeSlice != s0 || v.mipmapLevelCount != t.mipmapLevelCount) continue;
        MTLTextureSwizzleChannels q = v.swizzle; if (!memcmp(&q, &w, sizeof q)) { c[i].frame = f; return v; }
    }
    id<MTLTexture> v = [base newTextureViewWithPixelFormat:t.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(l0, t.mipmapLevelCount) slices:NSMakeRange(s0, 1) swizzle:w];
    if (!v) { NST_RED(211, "added steps: no plain view of an array texture (format %lu)", (unsigned long)t.pixelFormat); return t; }
    if (c[at].v) nst_drop(c[at].v); c[at].v = v; c[at].frame = f; return v;
}
static id<MTLRenderPipelineState> nst_rps(nst_step *s, MTLPixelFormat pf, NSUInteger samples) {
    NSNumber *key = @(samples > 1 ? pf | samples << 32 : pf); id<MTLRenderPipelineState> ps = s->rps[key]; if (ps) return ps;
    NSError *e = nil; if (!g_nst_vf) { id<MTLLibrary> l = nst_lib(@"#include <metal_stdlib>\nvertex float4 nst_vs(uint i [[vertex_id]]) { return float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, 0.0, 1.0); }", &e); g_nst_vf = [l newFunctionWithName:@"nst_vs"]; }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new]; pd.vertexFunction = g_nst_vf; pd.fragmentFunction = s->ff; if (samples > 1) pd.rasterSampleCount = samples; MTLRenderPipelineColorAttachmentDescriptor *c = pd.colorAttachments[0];
    c.pixelFormat = pf; c.blendingEnabled = YES; c.sourceRGBBlendFactor = s->mul ? MTLBlendFactorZero : MTLBlendFactorOne; c.destinationRGBBlendFactor = s->mul ? MTLBlendFactorSourceColor : MTLBlendFactorSourceAlpha; c.writeMask = MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
    ps = nst_pso(pd, &e); if (!ps) { NST_LOG("[RED] added step %s: no pipeline for target format %lu: %s", s->name, (unsigned long)pf, e.localizedDescription.UTF8String); s->bad = 1; return nil; }
    return s->rps[key] = ps;
}
// Why a step has not run, once a step: a scene drawn another way is normal, a step that never runs is a mistake in the recipe
static void nst_out(nst_step *s, const char *what, const char *name) { if (!s->told++) NST_LOG("added step %s left out of frame %llu: %s %s", s->name, (unsigned long long)nst_frame(), what, name); }
static void nst_run(nst_step *s, uint64_t f, const nst_watch *at) {   // at: the target of the draw it runs after, NULL for the draw about to be made
#ifdef NST_LIGHT
    nst_light(s, f, at);
#endif
    nst_watch rt = {0}; if (at) { rt.t = at->t; rt.tex = at->tex; } else nst_target(&rt);
    nst_job j = {0}; uint32_t prev_ok = 1;
    for (int i = 0; i < s->nin; i++) {
        const nst_in *in = &s->in[i]; if (in->kind == 3) { if (!rt.tex) { nst_out(s, "no plain whole texture is the", "target"); return; } if (!(j.tx[j.nt++] = nst_input_tex(&rt, f, 1))) return; continue; }
        if (in->kind) {
            nst_step *o = &g_nst_s[nst_step_named(in->name, g_nst_ns)]; int prev = in->kind == 2;
            if (!prev) { if (o->frame != f) { nst_out(s, "without step", in->name); return; } j.tx[j.nt++] = o->out[o->cur]; continue; }
            int own = o->frame == f;   // its step has run in this frame: the result before is the other one
            id<MTLTexture> p = (own ? o->before : o->frame) + 1 == f ? o->out[own ? !o->cur : o->cur] : nil;
            if (!p) { prev_ok = 0; if (!g_nst_zero) g_nst_zero = nst_new(MTLPixelFormatRGBA16Float, 1, 1); p = g_nst_zero; } j.tx[j.nt++] = p; continue;
        }
        nst_watch *w = nst_seen(in->name, f); if (!w) { nst_out(s, "not seen yet: watch", in->name); return; }
        if (w->cb) j.cb[j.nb++] = w; else if (!(j.tx[j.nt++] = nst_input_tex(w, f, 0))) return;   // an array of several layers stays one: a sun's shadow map has a layer for each stretch of distance
    }
    if (!j.nt) return;
    nst_watch *onto = !s->draw ? NULL : strcmp(s->onto, "target") ? nst_seen(s->onto, f) : rt.tex ? &rt : NULL; id<MTLTexture> d = nil; if (s->draw && !onto) { nst_out(s, "nothing to draw onto:", s->onto); return; }
    MTLSize size = {0}; if (s->draw) {
        if (!(d = nst_onto(s, onto, f, &size))) return;
        for (int i = 0; i < j.nt; i++) { id<MTLTexture> r = j.tx[i]; while (r.parentTexture) r = r.parentTexture; id<MTLTexture> q = d; while (q.parentTexture) q = q.parentTexture; if (r == q) { NST_RED(209, "added step %s reads the texture it draws onto", s->name); s->bad = 1; return; } }
    } else {
        NSUInteger by = s->most ? MAX((NSUInteger)s->div, (j.tx[0].height + s->most - 1) / s->most) : s->div, w = (j.tx[0].width + by - 1) / by, h = (j.tx[0].height + by - 1) / by; int k = !s->cur;
        if (!s->out[k] || s->out[k].width != w || s->out[k].height != h) { if (s->out[k]) nst_drop_tex(s->out[k]); s->out[k] = nst_new(s->fmt, w, h); if (!s->out[k]) { NST_RED(210, "added step %s: no %lux%lu output", s->name, (unsigned long)w, (unsigned long)h); return; } }
        d = s->out[k]; size = MTLSizeMake(w, h, 1);
    }
    id<MTLRenderPipelineState> rps = nil; if (s->draw && !(rps = nst_rps(s, d.pixelFormat, d.sampleCount))) return;
    j.q = (nst_params){.out_size = {size.width, size.height, 1.f / size.width, 1.f / size.height}, .in_size = {j.tx[0].width, j.tx[0].height, 1.f / j.tx[0].width, 1.f / j.tx[0].height}, .frame = (uint32_t)f, .prev_ok = prev_ok, .time = nst_clock(f), .shake = nst_shake(f, NULL, NULL)};
    if (!nst_encode(s, &j, d, onto, rps)) return;
    if (!s->draw) s->cur = !s->cur;
    s->before = s->frame; s->frame = f; NST_NOTE("added step %s (%lux%lu)", s->name, (unsigned long)size.width, (unsigned long)size.height);
}
// Steps that wait behind a draw (`after`), before the next one. → how many places were opened (nst_cut)
static nst_watch g_nst_late; static int g_nst_pend;   // the target of the draw they wait behind
static int nst_late(uint64_t f) {
    int any = 0; if (!g_nst_pend) return 0;
    g_nst_pend = 0;
    for (int i = 0; i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; if (!s->after || s->bad || s->due != f || s->tried == f || nst_rests(s, f)) continue;
        if (!any++) nst_cut();
        nst_run(s, f, &g_nst_late); s->tried = f;
    }
    nst_close();
    g_nst_late.tex = nil; return any;
}
// Before every draw: what waits behind the last one, what this one has bound, the steps before it. → 1 when steps ran, and the game's render pass was ended for them (nst_cut)
static int nst_draw(NST_DRAWN fs) {
    uint64_t f = nst_frame();
    if (g_nst_live) { static uint64_t at; if (f >= at) { at = f + 30; long t = nst_time(); if (t != g_nst_mtime) { nst_load(); g_nst_mtime = nst_time(); } } }
    int any = nst_late(f);
    uint64_t r = nst_role(fs);
    if (r && g_nst_view && nst_width() < g_nst_view) r = 0;
    for (int i = 0; r && i < g_nst_nw; i++) if (r >> i & 1 && g_nst_w[i].frame != f && nst_take(&g_nst_w[i])) { g_nst_w[i].frame = f; g_nst_w[i].seq = ++g_nst_seq; }   // its first draw of the frame
    for (int i = 0; r >> 63 && i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; if (s->after || s->bad || s->tried == f || !nst_has(s->key, s->nkey, nst_key_of(fs)) || nst_rests(s, f)) continue;
        if (!any++) nst_cut();   // clears the game has asked for land first
        nst_run(s, f, NULL); s->tried = f;
    }
    nst_close();
    for (int i = 0; r >> 62 & 1 && i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; if (!s->after || s->bad || s->tried == f || s->due == f || !nst_has(s->key, s->nkey, nst_key_of(fs))) continue;
        s->due = f; if (!g_nst_pend++) { g_nst_late.tex = nil; nst_target(&g_nst_late); }
    }
    return any > 0;
}
