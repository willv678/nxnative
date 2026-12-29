// Added steps (DM_NVN_STEPS=<file>): full-screen passes of a recipe's own, run inside the game's frame. Included by nvn_mtl.m.
//
// A patched shader can only change what one pass of the game draws, with what that pass has bound. An effect that needs the finished sky, the distances and the sun together, a blur of
// its own, half size or the frame before has no pass to live in. The file names such passes, one line each ('#' starts a comment):
//
//   watch <name> tex <fs key> <reg>                   the texture a draw of this fragment shader has in NVN texture slot <reg> (the pass dump's `tex reg`)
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
enum { NST_WATCH = 48, NST_STEP = 24, NST_IN = 12, NST_CB = 1024, NST_KEYS = 8192, NST_IDLE = 4 };
typedef struct { float out_size[4], in_size[4]; uint32_t frame, prev_ok; float time; uint32_t pad; } nst_params;   // sizes: w, h, 1 / w, 1 / h (the first texture input's in in_size); time: seconds, from 1 to 3601 and round again, one value for a whole frame
// What moves in an added pass goes by the clock: a game's frames come at 30, 60 or 120 a second. Every step of a frame gets the same time
static float nst_clock(uint64_t f) { static uint64_t of = ~0ull; static float t; if (f != of) { of = f; t = (float)(1.0 + fmod(CACurrentMediaTime(), 3600.0)); } return t; }
@interface NstTex : NSObject { @public id<MTLTexture> t; } @end
@implementation NstTex @end
typedef struct { char name[24], (*key)[17]; int nkey, cb, ds, vs, reg; uint32_t off, len; uint64_t frame, seq; __strong id<MTLTexture> tex; tex_t t; uint8_t bytes[NST_CB]; } nst_watch;
typedef struct { int kind; char name[24]; } nst_in;   // 0 watch, 1 step, 2 the step's result of the frame before, 3 the target of the game's draw
typedef struct { char name[24]; float k; int n; uint16_t at[8]; } nst_side;   // k times the largest of these floats of a watch; without a watch the number k
typedef struct { char name[24], (*key)[17], onto[24], file[512], func[64]; int nkey, after, draw, mul, div, most, nin; MTLPixelFormat fmt; nst_in in[NST_IN]; int nidle; nst_side idle[NST_IDLE][2];
                 __strong id<MTLComputePipelineState> cps; __strong id<MTLFunction> ff; __strong NSMutableDictionary<NSNumber *, id<MTLRenderPipelineState>> *rps;
                 __strong id<MTL4ArgumentTable> at; __strong id<MTLTexture> out[2]; int cur; uint64_t frame, before, tried, due, rest; int bad, told, rested; } nst_step;   // out[cur]: the result of `frame`, the other one that of `before`
static int g_nst_on = -1; static char g_nst_path[1024]; static uint64_t g_nst_gen = 1, g_nst_seq; static long g_nst_mtime; static int g_nst_live;
static nst_watch *g_nst_w; static nst_step *g_nst_s; static int g_nst_nw, g_nst_ns, g_nst_view; static id<MTLFunction> g_nst_vf; static id<MTLTexture> g_nst_zero;

static int fmt_int_or_ds(MTLPixelFormat f);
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
        int vs = n == 7 && !strcmp(a[2], "cbv"), cb = vs || (n == 7 && !strcmp(a[2], "cb")), ds = n == 4 && !strcmp(a[2], "depth");
        if (!cb && !ds && !(n == 5 && !strcmp(a[2], "tex"))) return "expected watch <name> tex <key> <reg>, watch <name> depth <key>, or watch <name> cb|cbv <key> <reg> <offset> <bytes>";
        strlcpy(w->name, a[1], sizeof w->name); w->cb = cb; w->vs = vs; w->ds = ds;
        const char *bad = nst_keys(a[3], &w->key, &w->nkey); if (bad) return bad;
        if (ds) { g_nst_nw++; return NULL; }
        w->reg = atoi(a[4]); if (cb) { w->off = (uint32_t)strtoul(a[5], NULL, 0); w->len = (uint32_t)strtoul(a[6], NULL, 0); if (!w->len || w->len > NST_CB || (w->len | w->off) & 15) return "a cb piece is 16 to 1024 bytes, in steps of 16"; }
        if (w->reg < 0 || w->reg >= (cb ? 16 : NTEX)) return "no such slot";
        g_nst_nw++; return NULL;
    }
    if (!strcmp(a[0], "view")) { if (n != 2 || (g_nst_view = atoi(a[1])) < 1) return "expected view <width>"; return NULL; }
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
    for (int i = 0; i < g_nst_ns; i++) { nst_step *s = &g_nst_s[i]; if (s->cps) defer_obj_unref(s->cps); if (s->at) defer_obj_unref(rec_table_real(s->at)); for (NSNumber *k in s->rps) defer_obj_unref(s->rps[k]); }
    for (int i = 0; i < g_nst_ns; i++) for (int k = 0; k < 2; k++) if (g_nst_s[i].out[k]) defer_obj_release(g_nst_s[i].out[k]);
    for (int i = 0; i < NST_STEP; i++) { nst_step *s = &g_nst_s[i]; s->cps = nil; s->ff = nil; s->rps = nil; s->at = nil; s->out[0] = s->out[1] = nil; }
    for (int i = 0; i < NST_WATCH; i++) { g_nst_w[i].tex = nil; free(g_nst_w[i].key); }   // also of the line that was wrong
    for (int i = 0; i < NST_STEP; i++) free(g_nst_s[i].key);
    memset((void *)g_nst_w, 0, sizeof(nst_watch) * NST_WATCH); memset((void *)g_nst_s, 0, sizeof(nst_step) * NST_STEP); g_nst_nw = g_nst_ns = g_nst_view = 0;
}
static int nst_load(void) {
    nst_free(); g_nst_gen++;
    FILE *f = fopen(g_nst_path, "r"); if (!f) { MLOG("[RED] DM_NVN_STEPS=%s: cannot be read; no added steps", g_nst_path); return 0; }
    char dir[1024]; strlcpy(dir, g_nst_path, sizeof dir); char *sl = strrchr(dir, '/'); if (sl) *sl = 0; else strlcpy(dir, ".", sizeof dir);
    char *line = NULL; size_t room = 0; int no = 0; const char *err = NULL; while (!err && getline(&line, &room, f) > 0) { no++; err = nst_line(line, dir); }
    free(line); fclose(f);
    for (int i = 0; !err && i < g_nst_ns; i++) for (int k = 0; k < g_nst_s[i].nin; k++) if (g_nst_s[i].in[k].kind == 2 && nst_step_named(g_nst_s[i].in[k].name, g_nst_ns) < 0) err = "prev: names no step";
    if (err) { MLOG("[RED] DM_NVN_STEPS=%s line %d: %s; no added steps", g_nst_path, no, err); nst_free(); return 0; }
    NSMutableDictionary<NSString *, id<MTLLibrary>> *libs = [NSMutableDictionary dictionary];
    for (int i = 0; i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; NSError *e = nil; id<MTLLibrary> lib = libs[@(s->file)]; const char *why = NULL;
        if (!lib) { NSString *src = [NSString stringWithContentsOfFile:@(s->file) encoding:NSUTF8StringEncoding error:&e]; lib = src ? dev_lib(src, &e) : nil; if (lib) { libs[@(s->file)] = lib; e = nil; } else why = src ? "does not compile" : "cannot be read"; }
        id<MTLFunction> fn = lib ? [lib newFunctionWithName:@(s->func)] : nil;
        if (lib && (!fn || fn.functionType != (s->draw ? MTLFunctionTypeFragment : MTLFunctionTypeKernel))) why = s->draw ? "has no such fragment function" : "has no such kernel";
        if (!why && s->draw) { s->ff = fn; s->rps = [NSMutableDictionary dictionary]; }
        else if (!why && !(s->cps = dev_cps(fn, &e))) why = "gives no pipeline";
        if (!why) { MTL4ArgumentTableDescriptor *ad = [MTL4ArgumentTableDescriptor new]; ad.maxTextureBindCount = NST_IN + 1; ad.maxBufferBindCount = NST_IN + 1; s->at = rec_table([g_dev newArgumentTableWithDescriptor:ad error:&e]); if (!s->at) why = "gives no argument table"; }
        if (why) { MLOG("[RED] added step %s: %s %s (%s)%s%.900s", s->name, s->file, why, s->func, e ? "\n" : "", e ? e.localizedDescription.UTF8String : ""); s->bad = 1; }
    }
    MLOG("added steps (DM_NVN_STEPS): %d steps, %d watches from %s", g_nst_ns, g_nst_nw, g_nst_path);
    return g_nst_ns > 0;
}
static __attribute__((noinline, cold)) int nst_init(void) {
    const char *p = getenv("DM_NVN_STEPS"); if (!p || !*p || !strcmp(p, "0")) return g_nst_on = 0;
    const char *m = strchr(p, '/') ? NULL : getenv("DM_NVN_SHMAP"), *e = m ? strrchr(m, '/') : NULL;   // a bare name: beside the app's shader map, as DM_NVN_TEXPACK
    if (e) snprintf(g_nst_path, sizeof g_nst_path, "%.*s/%s", (int)(e - m), m, p); else strlcpy(g_nst_path, p, sizeof g_nst_path);
    const char *l = getenv("DM_NVN_STEPS_LIVE"); g_nst_live = l && atoi(l);
    g_nst_w = calloc(NST_WATCH, sizeof *g_nst_w); g_nst_s = calloc(NST_STEP, sizeof *g_nst_s);
    int ok = nst_load(); g_nst_mtime = nst_time(); return g_nst_on = ok || g_nst_live;
}
// Whether the shader reads this uniform slot. A watch may list a whole program, and a variant without the block has whatever an earlier draw left in the slot (Super Mario Odyssey's haze on the Moon)
static int nst_reads(__unsafe_unretained NvShader *fs, int reg) { for (int i = 0; i < fs->rf.nb; i++) if ((fs->rf.b[i].kind == NVN_RB_CBUF || fs->rf.b[i].kind == NVN_RB_UBOP) && fs->rf.b[i].reg == reg) return 1; return 0; }
// What this fragment shader is to the file: bit i a watch line (NST_WATCH), 1 << 63 a step's place, 1 << 62 one a step runs after. Looked up once per shader
static uint64_t nst_role(__unsafe_unretained NvShader *fs) {
    if (fs->nst_gen == g_nst_gen) return fs->nst_role;
    uint64_t r = 0; for (int i = 0; i < g_nst_nw; i++) if (nst_has(g_nst_w[i].key, g_nst_w[i].nkey, fs->key) && (!g_nst_w[i].cb || g_nst_w[i].vs || nst_reads(fs, g_nst_w[i].reg))) r |= 1ull << i;
    for (int i = 0; i < g_nst_ns; i++) if (nst_has(g_nst_s[i].key, g_nst_s[i].nkey, fs->key)) r |= 1ull << (g_nst_s[i].after ? 62 : 63);
    fs->nst_gen = g_nst_gen; return fs->nst_role = r;
}
static void nst_take(nst_watch *w, uint64_t f) {   // the draw about to be made has it bound
    if (w->cb) {
        const p_bind_buf *u = &S.ubo[w->vs ? 0 : 1][w->reg]; void *mb; uint64_t mo, g_;
        if (!u->addr || u->size < (uint64_t)w->off + w->len || !mtl_gpu_addr(u->addr, u->size, &mb, &mo, &g_)) return;
        if (pend_hits(u->addr + w->off, w->len)) { static int once; if (!once++) MLOG("added steps: watch %s is written by the GPU in the same submission; its value of the submission before is used", w->name); }
        memcpy(w->bytes, (const void *)(u->addr + w->off), w->len);
    } else if (w->ds) {
        const tex_t *t = R.rt.depth; id<MTLTexture> m = t ? tex_mtl_replay(t) : nil; if (!m || m.textureType != MTLTextureType2D || m.sampleCount > 1 || !(m.usage & MTLTextureUsageShaderRead)) return;
        w->t = *t; w->tex = m;
    } else {
        int tid = bound_tex_id(bound_tex(1, w->reg)); void *tv = NULL; uint8_t tt = 0; uint32_t pf = 0; if (tid < 0) return;
        os_unfair_lock_lock(&g_rmu); tex_fast_rid_meta(tid, &tv, &tt, &pf); id<MTLTexture> t = (__bridge id<MTLTexture>)tv; int ok = t && tid < g_ntreg && g_treg[tid].ok && !g_treg[tid].gone; if (ok) w->t = g_treg[tid].t; os_unfair_lock_unlock(&g_rmu);
        if (!ok || (t.textureType != MTLTextureType2D && t.textureType != MTLTextureType2DArray) || t.sampleCount > 1 || !fam_is_valid(t)) return;
        w->tex = t;
    }
    w->frame = f; w->seq = ++g_nst_seq;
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
    if (!s->rested++) MLOG("added step %s rests from frame %llu: nothing to add", s->name, (unsigned long long)f);
    PD("N %llu added step %s rests", g_stat_pass, s->name); s->rest = s->tried = f; return 1;
}
static id<MTLTexture> nst_new(MTLPixelFormat pf, NSUInteger w, NSUInteger h) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO]; d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [g_dev newTextureWithDescriptor:d]; if (t) res_add(t); return t;
}
// The first layer of an array texture as a plain one, for targets and arrays of one layer: the steps' shaders declare texture2d, and some games make every target an array of one (Super Mario Odyssey). Made from the texture
// under it (see tex_fit_view); kept while it is used, and a second longer
static id<MTLTexture> nst_flat(id<MTLTexture> t, uint64_t f) {
    static struct { __strong id<MTLTexture> v; uint64_t frame; } c[24]; int at = 0; if (t.textureType != MTLTextureType2DArray) return t;
    id<MTLTexture> base = t; NSUInteger l0 = 0, s0 = 0; while (base.parentTexture) { l0 += base.parentRelativeLevel; s0 += base.parentRelativeSlice; base = base.parentTexture; }
    MTLTextureSwizzleChannels w = t.swizzle;
    for (int i = 0; i < 24; i++) {
        id<MTLTexture> v = c[i].v; if (v && c[i].frame + 60 < f) { defer_obj_unref(v); v = c[i].v = nil; c[i].frame = 0; }
        if (c[i].frame < c[at].frame) at = i; if (!v || v.parentTexture != base || v.pixelFormat != t.pixelFormat || v.parentRelativeLevel != l0 || v.parentRelativeSlice != s0 || v.mipmapLevelCount != t.mipmapLevelCount) continue;
        MTLTextureSwizzleChannels q = v.swizzle; if (!memcmp(&q, &w, sizeof q)) { c[i].frame = f; return v; }
    }
    id<MTLTexture> v = [base newTextureViewWithPixelFormat:t.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(l0, t.mipmapLevelCount) slices:NSMakeRange(s0, 1) swizzle:w];
    if (!v) { RED_ONCE(211, "added steps: no plain view of an array texture (format %lu)", (unsigned long)t.pixelFormat); return t; }
    if (c[at].v) defer_obj_unref(c[at].v); c[at].v = v; c[at].frame = f; return v;
}
static id<MTLRenderPipelineState> nst_rps(nst_step *s, MTLPixelFormat pf) {
    id<MTLRenderPipelineState> ps = s->rps[@(pf)]; if (ps) return ps;
    NSError *e = nil; if (!g_nst_vf) { id<MTLLibrary> l = dev_lib(@"#include <metal_stdlib>\nvertex float4 nst_vs(uint i [[vertex_id]]) { return float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, 0.0, 1.0); }", &e); g_nst_vf = [l newFunctionWithName:@"nst_vs"]; }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new]; pd.vertexFunction = g_nst_vf; pd.fragmentFunction = s->ff; MTLRenderPipelineColorAttachmentDescriptor *c = pd.colorAttachments[0];
    c.pixelFormat = pf; c.blendingEnabled = YES; c.sourceRGBBlendFactor = s->mul ? MTLBlendFactorZero : MTLBlendFactorOne; c.destinationRGBBlendFactor = s->mul ? MTLBlendFactorSourceColor : MTLBlendFactorSourceAlpha; c.writeMask = MTLColorWriteMaskRed | MTLColorWriteMaskGreen | MTLColorWriteMaskBlue;
    ps = dev_rps(pd, &e); if (!ps) { MLOG("[RED] added step %s: no pipeline for target format %lu: %s", s->name, (unsigned long)pf, e.localizedDescription.UTF8String); s->bad = 1; return nil; }
    return s->rps[@(pf)] = ps;
}
static void nst_target(nst_watch *w) {   // the draw's first colour target, when it is a whole texture or the first layer of an array
    const tex_t *t = R.rt.n > 0 ? R.rt.color[0] : NULL; uint64_t ser; int lv, sl; if (!t) return;
    rt_sub(&R.rt, 0, &ser, &lv, &sl); id<MTLTexture> m = tex_mtl_replay(t);
    if (m && (m.textureType == MTLTextureType2D || m.textureType == MTLTextureType2DArray) && m.sampleCount == 1 && !lv && !sl && fam_is_valid(m)) { w->t = *t; w->tex = m; }
    else if (m) { static int told; if (!told++) MLOG("added steps: the draw's target is of type %lu, %lu samples, level %d, layer %d, valid %d: not used", (unsigned long)m.textureType, (unsigned long)m.sampleCount, lv, sl, fam_is_valid(m)); }
}
// Why a step has not run, once a step: a scene drawn another way is normal, a step that never runs is a mistake in the recipe
static void nst_out(nst_step *s, const char *what, const char *name) { if (!s->told++) MLOG("added step %s left out of frame %llu: %s %s", s->name, (unsigned long long)atomic_load(&g_cur_frame), what, name); }
// Draws that follow each other onto one texture share a render pass: a 4K picture is then read into the tiles and written back once, not once a draw. What a draw reads of the picture
// is still what the draw before it left ([[color(0)]] keeps the order). nst_close ends the pass: before a kernel, before a draw onto something else, and when a place's steps are done
static struct { __strong id<MTL4RenderCommandEncoder> en; __strong id<MTLTexture> d; tex_t rt, pair; int paired; } g_nst_open;
static void nst_close(void) {
    if (!g_nst_open.en) return;
    id<MTLTexture> d = g_nst_open.d; const tex_t *rt = &g_nst_open.rt; enc_r_end(g_nst_open.en); g_nst_open.en = nil; g_nst_open.d = nil;
    NVNcopyRegion rr = {0, 0, 0, (int)d.width, (int)d.height, 1}; gsb_store(rt, d, 0, 0, 1, &rr); if (g_nst_open.paired) bcp_after_to(rt, &g_nst_open.pair, 0, 0, &rr); ua_note_write(rt, d, 0, 0);
}
static void nst_run(nst_step *s, uint64_t f, const nst_watch *at) {   // at: the target of the draw it runs after, NULL for the draw about to be made
    nst_watch rt = {0}; if (at) { rt.t = at->t; rt.tex = at->tex; } else nst_target(&rt);
    __strong id<MTLTexture> tx[NST_IN]; const nst_watch *cb[NST_IN]; int nt = 0, nb = 0; uint32_t prev_ok = 1;
    for (int i = 0; i < s->nin; i++) {
        const nst_in *in = &s->in[i]; if (in->kind == 3) { if (!rt.tex) { nst_out(s, "no plain whole texture is the", "target"); return; } tx[nt++] = nst_flat(rt.tex, f); continue; }
        if (in->kind) {
            nst_step *o = &g_nst_s[nst_step_named(in->name, g_nst_ns)]; int prev = in->kind == 2;
            if (!prev) { if (o->frame != f) { nst_out(s, "without step", in->name); return; } tx[nt++] = o->out[o->cur]; continue; }
            int own = o->frame == f;   // its step has run in this frame: the result before is the other one
            id<MTLTexture> p = (own ? o->before : o->frame) + 1 == f ? o->out[own ? !o->cur : o->cur] : nil;
            if (!p) { prev_ok = 0; if (!g_nst_zero) g_nst_zero = nst_new(MTLPixelFormatRGBA16Float, 1, 1); p = g_nst_zero; } tx[nt++] = p; continue;
        }
        nst_watch *w = nst_seen(in->name, f); if (!w) { nst_out(s, "not seen yet: watch", in->name); return; }
        if (w->cb) cb[nb++] = w; else tx[nt++] = w->tex.arrayLength == 1 ? nst_flat(w->tex, f) : w->tex;   // an array of several layers stays one: a sun's shadow map has a layer for each stretch of distance
    }
    if (!nt) return;
    nst_watch *onto = !s->draw ? NULL : strcmp(s->onto, "target") ? nst_seen(s->onto, f) : rt.tex ? &rt : NULL; id<MTLTexture> d = nil; if (s->draw && !onto) { nst_out(s, "nothing to draw onto:", s->onto); return; }
    if (s->draw) {
        d = tex_mtl_replay(&onto->t); if (!d || (d.textureType != MTLTextureType2D && d.textureType != MTLTextureType2DArray) || fmt_int_or_ds(d.pixelFormat) || mtl_fmt_block(d.pixelFormat) || !(d.usage & MTLTextureUsageRenderTarget)) { RED_ONCE(208, "added step %s: its target (format %lu) cannot be drawn to", s->name, d ? (unsigned long)d.pixelFormat : 0ul); s->bad = 1; return; }
        for (int i = 0; i < nt; i++) { id<MTLTexture> r = tx[i]; while (r.parentTexture) r = r.parentTexture; id<MTLTexture> q = d; while (q.parentTexture) q = q.parentTexture; if (r == q) { RED_ONCE(209, "added step %s reads the texture it draws onto", s->name); s->bad = 1; return; } }
    } else {
        NSUInteger by = s->most ? MAX((NSUInteger)s->div, (tx[0].height + s->most - 1) / s->most) : s->div, w = (tx[0].width + by - 1) / by, h = (tx[0].height + by - 1) / by; int k = !s->cur;
        if (!s->out[k] || s->out[k].width != w || s->out[k].height != h) { if (s->out[k]) defer_obj_release(s->out[k]); s->out[k] = nst_new(s->fmt, w, h); if (!s->out[k]) { RED_ONCE(210, "added step %s: no %lux%lu output", s->name, (unsigned long)w, (unsigned long)h); return; } }
        d = s->out[k];
    }
    id<MTLRenderPipelineState> rps = nil; if (s->draw && !(rps = nst_rps(s, d.pixelFormat))) return;
    size_t len = 256; for (int i = 0; i < nb; i++) len += (cb[i]->len + 255) & ~255u;
    id<MTLBuffer> pb; size_t po = arena_alloc(len, &pb); if (!pb) return; uint8_t *p = (uint8_t *)pb.contents + po;
    nst_params q = {.out_size = {d.width, d.height, 1.f / d.width, 1.f / d.height}, .in_size = {tx[0].width, tx[0].height, 1.f / tx[0].width, 1.f / tx[0].height}, .frame = (uint32_t)f, .prev_ok = prev_ok, .time = nst_clock(f)}; memcpy(p, &q, sizeof q);
    size_t o = 256; at_addr(s->at, pb.gpuAddress + po, 0, "added step table slot", 0);
    for (int i = 0; i < nb; i++) { memcpy(p + o, cb[i]->bytes, cb[i]->len); at_addr(s->at, pb.gpuAddress + po + o, (NSUInteger)i + 1, "added step table slot", 0); o += (cb[i]->len + 255) & ~255u; }
    for (int i = 0; i < nt; i++) [s->at setTexture:tx[i].gpuResourceID atIndex:(NSUInteger)i + !s->draw];
    if (s->draw) {
        if (g_nst_open.d != d) {
            nst_close(); const tex_t *rt = &onto->t; sparse_gpu_wrote(rt); tu_wrote(d); fb_snap_invalidate(rt->serial); g_nst_open.paired = bcp_before(rt, d, &g_nst_open.pair); ua_before_read(rt, d); enc_close_blit();
            MTL4RenderPassDescriptor *rp = [MTL4RenderPassDescriptor new]; MTLRenderPassColorAttachmentDescriptor *a = rp.colorAttachments[0]; a.texture = d; a.loadAction = MTLLoadActionLoad; a.storeAction = MTLStoreActionStore;
            g_nst_open.en = enc_r_begin(rp); g_nst_open.d = d; g_nst_open.rt = *rt;
            [g_nst_open.en setViewport:(MTLViewport){0, 0, d.width, d.height, 0, 1}]; [g_nst_open.en setScissorRect:(MTLScissorRect){0, 0, d.width, d.height}];
        }
        [g_nst_open.en setArgumentTable:s->at atStages:MTLRenderStageFragment]; [g_nst_open.en setRenderPipelineState:rps]; [g_nst_open.en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    } else {
        NSUInteger tw = s->cps.threadExecutionWidth ?: 1, th = s->cps.maxTotalThreadsPerThreadgroup / tw ?: 1; if (th > 32) th = 32;
        nst_close(); id<MTL4ComputeCommandEncoder> ce = enc_c_begin(); [ce setArgumentTable:s->at]; [ce setComputePipelineState:s->cps];
        [s->at setTexture:d.gpuResourceID atIndex:0]; [ce dispatchThreadgroups:MTLSizeMake((d.width + tw - 1) / tw, (d.height + th - 1) / th, 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)]; enc_c_end(ce); s->cur = !s->cur;
    }
    s->before = s->frame; s->frame = f; PD("N %llu added step %s (%lux%lu)", g_stat_pass, s->name, (unsigned long)d.width, (unsigned long)d.height);
}
static __attribute__((noinline)) void nst_draw(__unsafe_unretained NvShader *fs) {
    uint64_t f = atomic_load(&g_cur_frame);
    if (g_nst_live) { static uint64_t at; if (f >= at) { at = f + 30; long t = nst_time(); if (t != g_nst_mtime) { nst_load(); g_nst_mtime = nst_time(); } } }
    static nst_watch late; static int pend; int any = 0;   // late: the target of the draw before, which `after` steps wait behind
    if (pend) {
        pend = 0;
        for (int i = 0; i < g_nst_ns; i++) {
            nst_step *s = &g_nst_s[i]; if (!s->after || s->bad || s->due != f || s->tried == f || nst_rests(s, f)) continue;
            if (!any++) { rp_flush(); rp_end(); enc_close_blit(); }
            nst_run(s, f, &late); s->tried = f;
        }
        nst_close();
        late.tex = nil;
    }
    uint64_t r = nst_role(fs);
    if (r && g_nst_view) { id<MTLTexture> m = R.rt.n > 0 && R.rt.color[0] ? tex_mtl_replay(R.rt.color[0]) : nil; if (!m || (int)m.width < g_nst_view) r = 0; }
    for (int i = 0; r && i < g_nst_nw; i++) if (r >> i & 1 && g_nst_w[i].frame != f) nst_take(&g_nst_w[i], f);   // its first draw of the frame
    for (int i = 0; r >> 63 && i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; if (s->after || s->bad || s->tried == f || !nst_has(s->key, s->nkey, fs->key) || nst_rests(s, f)) continue;
        if (!any++) { rp_flush(); rp_end(); enc_close_blit(); }   // clears the game has asked for land first
        nst_run(s, f, NULL); s->tried = f;
    }
    nst_close();
    for (int i = 0; r >> 62 & 1 && i < g_nst_ns; i++) {
        nst_step *s = &g_nst_s[i]; if (!s->after || s->bad || s->tried == f || s->due == f || !nst_has(s->key, s->nkey, fs->key)) continue;
        s->due = f; if (!pend++) { late.tex = nil; nst_target(&late); }
    }
    if (any) { args_dirty_all(); g_dss_dirty = 1; PSO_DIRTY(); }
}
static inline void nst_step_draw(__unsafe_unretained NvProg *pr) { if (__builtin_expect(g_nst_on, 0) && (g_nst_on > 0 || nst_init()) && pr && pr->sh[1]) nst_draw(pr->sh[1]); }
