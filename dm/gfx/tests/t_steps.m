// DM_NVN_STEPS=<file>: a recipe's own passes inside the game's frame (nvn_steps.inc): what a draw reads is remembered, the steps run before the first draw of their shader,
// a step whose inputs were not seen in the frame leaves the game's picture alone, one with nothing to add (`idle`) costs no pass, and a step can read its result of the frame before.
#include "../nvn/nvn_mtl.m"
#include <unistd.h>

void *front_metal_layer(void) { return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
module_t *g_mod; int g_nmod;
void svc_thread_dump(void) {}
uint64_t now_ns(void) { return bp_now(); }

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

typedef struct { uint8_t p[8192]; size_t n; } chain;
static void emit(chain *c, unsigned op, const void *a, size_t n) {
    size_t size = (8 + n + 7) & ~7ull; if (c->n + size > sizeof c->p) abort();
    op_hdr h = {op, (uint32_t)size}; memcpy(c->p + c->n, &h, 8);
    if (n) memcpy(c->p + c->n + 8, a, n); c->n += size;
}
static tex_t make_tex(uint64_t serial) {
    tex_t t = {.magic = MAGIC('T','E','X',0), .serial = serial, .off = (int64_t)serial << 20};
    t.d = (nvn_texdesc){.target = NVN_TEXTURE_TARGET_2D, .format = NVN_FORMAT_RGBA8, .width = 4, .height = 4, .depth = 1, .levels = 1, .samples = 1};
    nvn_tex_layout(&t.d, &t.L);
    return t;
}
static NvShader *make_shader(id<MTLLibrary> lib, NSString *entry, const char *key, int stage) {
    NvShader *sh = [NvShader new]; sh->stage = stage; sh->fn = [lib newFunctionWithName:entry]; snprintf(sh->key, sizeof sh->key, "%s", key);
    if (stage == 1) {
        sh->ae = [sh->fn newArgumentEncoderWithBufferIndex:0]; sh->arg_len = sh->ae.encodedLength; sh->rf.nb = 1;
        sh->rf.b[0] = (nvn_rbind){.kind = NVN_RB_TEX, .reg = 2, .aid = 0, .dtt = MTLTextureType2D, .dpf = NVN_DPF_FLOAT};
        sh->rf.color_known = sh->rf.color_mask = sh->rf.fcols_known = sh->rf.fcols = 1;
    }
    return sh;
}
static id<MTLCommandQueue> q;
static void fill(id<MTLTexture> t, uint8_t v) {
    uint8_t d[64]; memset(d, v, sizeof d); id<MTLBuffer> b = [g_dev newBufferWithBytes:d length:sizeof d options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:16 sourceBytesPerImage:64 sourceSize:MTLSizeMake(4, 4, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
}
// The one value a texture holds in every texel's red, or -1
static int value(const tex_t *t) {
    id<MTLBuffer> b = [g_dev newBufferWithLength:64 options:MTLResourceStorageModeShared]; id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:tex_mtl(t) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(4, 4, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:16 destinationBytesPerImage:64];
    [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
    const uint8_t *p = b.contents; for (int i = 4; i < 64; i += 4) if (abs(p[i] - p[0]) > 1) return -1;
    return p[0];
}
static int near_to(int a, int b) { return abs(a - b) <= 2; }
static void write_file(const char *path, const char *text) { FILE *f = fopen(path, "w"); if (!f) abort(); fputs(text, f); fclose(f); }

static tex_t src, scene, last; static prog_t pg_draw = {.serial = 991101}, pg_post = {.serial = 991102};
static void frame(uint64_t f, int with_draw) {
    atomic_store(&g_cur_frame, f); chain c = {0}; p_draw tri = {.prim = NVN_DRAW_PRIMITIVE_TRIANGLES, .count = 3, .instances = 1};
    p_set_rt r1 = {.n = 1}, r2 = {.n = 1}; r1.color[0] = &scene; r2.color[0] = &last;
    p_bind_program b1 = {.prog = &pg_draw, .stages = 3}, b2 = {.prog = &pg_post, .stages = 3}; p_bind_tex1 t1 = {.stage = 1, .slot = 2, .h = 10}, t2 = {.stage = 1, .slot = 2, .h = 11};
    if (with_draw) { emit(&c, OP_SET_RT, &r1, sizeof r1); emit(&c, OP_BIND_PROGRAM, &b1, sizeof b1); emit(&c, OP_BIND_TEX1, &t1, sizeof t1); emit(&c, OP_DRAW, &tri, sizeof tri); }
    emit(&c, OP_SET_RT, &r2, sizeof r2); emit(&c, OP_BIND_PROGRAM, &b2, sizeof b2); emit(&c, OP_BIND_TEX1, &t2, sizeof t2); emit(&c, OP_DRAW, &tri, sizeof tri); emit(&c, OP_DRAW, &tri, sizeof tri);
    emit(&c, OP_END, NULL, 0);
    state_reset(); memset(&R, 0, sizeof R); mtl_sub_begin(); mtl_exec(c.p); mtl_sub_commit(); mtl_drain();
    CHECK(!mtl_last_commit_error(), "frame %llu completes with no GPU error", (unsigned long long)f);
}

// Two draws of the game onto one target, the second (which leaves no mark) with the steps' shader: one render pass, unless a step runs between them. → the encoders the frame took
static float *g_block; static tex_t many[6]; static prog_t pg_none = {.serial = 991103};
static uint32_t shared_frame(uint64_t f, tex_t *to, float wet, float roof, int wait) {
    atomic_store(&g_cur_frame, f); chain c = {0}; p_draw tri = {.prim = NVN_DRAW_PRIMITIVE_TRIANGLES, .count = 3, .instances = 1};
    p_set_rt rt = {.n = 1}; rt.color[0] = to; p_bind_program b1 = {.prog = &pg_draw, .stages = 3}, b2 = {.prog = &pg_none, .stages = 3}; p_bind_tex1 t1 = {.stage = 1, .slot = 2, .h = 10};
    p_bind_buf ub = {.stage = 0, .index = 5, .addr = (uint64_t)g_block, .size = 32}; g_block[0] = wet; g_block[4] = roof;
    emit(&c, OP_SET_RT, &rt, sizeof rt); emit(&c, OP_BIND_UBO, &ub, sizeof ub); emit(&c, OP_BIND_TEX1, &t1, sizeof t1); emit(&c, OP_BIND_PROGRAM, &b1, sizeof b1); emit(&c, OP_DRAW, &tri, sizeof tri);
    emit(&c, OP_BIND_PROGRAM, &b2, sizeof b2); emit(&c, OP_DRAW, &tri, sizeof tri); emit(&c, OP_END, NULL, 0);
    uint32_t n = (uint32_t)g_cm_enc; state_reset(); memset(&R, 0, sizeof R); mtl_sub_begin(); mtl_exec(c.p); n = (uint32_t)g_cm_enc - n; mtl_sub_commit();
    if (wait) { mtl_drain(); CHECK(!mtl_last_commit_error(), "frame %llu completes with no GPU error", (unsigned long long)f); }
    return n;
}

int main(void) { @autoreleasepool {
    char dir[] = "/tmp/dm_t_steps_XXXXXX"; if (!mkdtemp(dir)) return 1;
    char list[256], metal[256]; snprintf(list, sizeof list, "%s/steps.txt", dir); snprintf(metal, sizeof metal, "%s/fx.metal", dir);
    write_file(metal, "#include <metal_stdlib>\nusing namespace metal;\nstruct P { float4 out_size, in_size; uint frame, prev_ok, pad[2]; };\n"
        "kernel void half_of(texture2d<float, access::write> o [[texture(0)]], texture2d<float> a [[texture(1)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
        "{ if (any(q >= uint2(p.out_size.xy))) return; o.write(a.read(q * 2) * 0.5, q); }\n"
        "kernel void count(texture2d<float, access::write> o [[texture(0)]], texture2d<float> a [[texture(1)]], texture2d<float> before [[texture(2)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
        "{ if (any(q >= uint2(p.out_size.xy))) return; o.write(p.prev_ok ? before.read(q) + 0.1 : float4(0.1), q); }\n"
        "fragment float4 add(float4 c [[position]], texture2d<float> h [[texture(0)]], texture2d<float> n [[texture(1)]], constant P& p [[buffer(0)]])\n"
        "{ return float4(h.read(uint2(c.xy) / 2).rgb + n.read(uint2(c.xy) / 2).rgb, 0.5); }\n"
        "fragment float4 times(float4 c [[position]], texture2d<float> h [[texture(0)]]) { return h.read(uint2(c.xy) / 2); }\n");
    const char *good = "# a comment\nwatch src tex aaaaaaaaaaaaaaaa,1111111111111111 2\nwatch scene tex 2222222222222222 2\n"
        "step half before 2222222222222222 fx.metal half_of size 2 in src\nstep count before 2222222222222222 fx.metal count size 2 fmt rgba16f in src prev:count\n"
        "draw add before 2222222222222222 fx.metal add onto scene in half count\n";
    write_file(list, good); setenv("DM_NVN_STEPS", list, 1);
    mtl_init(); q = [g_dev newCommandQueue]; NSError *err = nil;
    id<MTLLibrary> lib = [g_dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\nstruct AB { texture2d<float> t [[id(0)]]; };\n"
        "vertex float4 vs(uint id [[vertex_id]]) { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n"
        "fragment float4 fs_a(float4 p [[position]], constant AB& ab [[buffer(0)]]) { return ab.t.read(uint2(p.xy), 0); }\n"
        "fragment float4 fs_b(float4 p [[position]], constant AB& ab [[buffer(0)]]) { return ab.t.read(uint2(p.xy), 0); }\n"
        "fragment float4 fs_none(float4 p [[position]], constant AB& ab [[buffer(0)]]) { discard_fragment(); return ab.t.read(uint2(p.xy), 0); }\n" options:nil error:&err];
    if (!lib) { fprintf(stderr, "shader error: %s\n", err.localizedDescription.UTF8String); return 1; }
    NvShader *vs = make_shader(lib, @"vs", "3333333333333333_b", 0);
    NvProg *a = [NvProg new], *b = [NvProg new]; a->sh[0] = b->sh[0] = vs; a->sh[1] = make_shader(lib, @"fs_a", "1111111111111111_b", 1); b->sh[1] = make_shader(lib, @"fs_b", "2222222222222222_b", 1);
    serial_put(pg_draw.serial, a); serial_put(pg_post.serial, b);
    src = make_tex(711); scene = make_tex(712); last = make_tex(713); fill(tex_mtl(&src), 100); fam_mark_valid(tex_mtl(&src)); mtl_reg_tex(10, &src, NULL); mtl_reg_tex(11, &scene, NULL);

    // scene * 0.5 + src * 0.5 + 0.1 per frame in a row
    frame(5, 1); CHECK(near_to(value(&scene), 126), "first frame: %d, expected 126", value(&scene)); CHECK(near_to(value(&last), 126), "the game's next pass reads the changed picture: %d", value(&last));
    frame(6, 1); CHECK(near_to(value(&scene), 151), "second frame reads the count of the first: %d, expected 151", value(&scene));
    frame(7, 0); CHECK(near_to(value(&scene), 151), "a frame without the watched draw is left alone: %d", value(&scene));
    frame(8, 1); CHECK(near_to(value(&scene), 126), "the count starts again after a frame left out: %d, expected 126", value(&scene));
    // What is wrong in a file turns all of it off, and says so
    static const char *bad[] = {"watch s tex 12 2\n", "step x before 2222222222222222 fx.metal half_of size 2 in nothing\n", "draw d before 2222222222222222 fx.metal add in s\n", "walk\n", "watch s cb 2222222222222222 1 4 16\n",
                                "watch s tex 2222222222222222 2\nstep x before 2222222222222222 fx.metal half_of in prev:y\n"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) { write_file(list, bad[i]); CHECK(!nst_load() && !g_nst_ns && !g_nst_nw, "bad file %zu is refused", i); }
    frame(9, 1); CHECK(near_to(value(&scene), 100), "no steps: the game's own picture, %d", value(&scene));
    write_file(list, good); CHECK(nst_load(), "a good file loads again"); frame(10, 1); CHECK(near_to(value(&scene), 126), "and runs: %d", value(&scene));
    // `target` is what the game's next draw goes to (here the last picture of the frame before), and `mix mul` multiplies
    fill(tex_mtl(&last), 128); write_file(list, "watch scene tex 2222222222222222 2\nstep half before 2222222222222222 fx.metal half_of size 2 in target\ndraw times before 2222222222222222 fx.metal times onto scene mix mul in half\n");
    CHECK(nst_load(), "a file with target and mix loads"); frame(11, 1); CHECK(near_to(value(&scene), 25), "100 x 128 / 255 / 2 is 25: %d", value(&scene));
    // Draws one after the other onto one texture share a pass and still see each other's result: (100 x 0.5 + 50 + 25) x 50 / 255 is 25, the other way round it would be 85
    char two[1200]; snprintf(two, sizeof two, "%sdraw times before 2222222222222222 fx.metal times onto scene mix mul in half\n", good); write_file(list, two);
    CHECK(nst_load(), "a file with two draws in a row loads"); frame(80, 1); CHECK(near_to(value(&scene), 25), "two draws in one pass, in order: %d, expected 25", value(&scene));
    CHECK(near_to(value(&last), 25), "the game reads what both have drawn: %d", value(&last));
    write_file(list, "watch src tex 1111111111111111 2\nstep half before 2222222222222222 fx.metal half_of size 2 most 1 in src\n"); CHECK(nst_load(), "a file with most loads"); frame(81, 1);
    { id<MTLTexture> o = g_nst_s[0].out[g_nst_s[0].cur]; CHECK(o && o.height == 1, "at most 1 high: %lu", (unsigned long)o.height); }
    // Reading the file again while frames are on their way (DM_NVN_STEPS_LIVE)
    write_file(list, good); for (uint64_t f = 12; f < 72; f++) { CHECK(nst_load(), "reload %llu", (unsigned long long)f); frame(f, 1); } CHECK(near_to(value(&scene), 126), "after 60 reloads: %d", value(&scene));

    // `jitter`: another place inside the pixel each frame, only once the step has run in the frame before, and only with a depth test
    { char j[1300]; snprintf(j, sizeof j, "%sjitter count\n", good); write_file(list, j); CHECK(nst_load(), "a file with jitter loads"); NSUInteger w = 0, h = 0;
      frame(90, 1); CHECK(!nst_shake(90, NULL, NULL), "the first frame stands still"); frame(91, 1); CHECK(nst_shake(91, &w, &h) == 1 + (91 & 7) && w == 2 && h == 2, "the next one is moved, for targets of the step's size: %lux%lu", (unsigned long)w, (unsigned long)h);
      CHECK(near_to(value(&scene), 151), "a draw without a depth test stays in place: %d", value(&scene)); CHECK(!nst_shake(93, NULL, NULL), "after a frame left out it stands still");
      float x = 0, y = 0; for (int i = 0; i < 8; i++) { x += nst_places[i][0]; y += nst_places[i][1]; CHECK(fabsf(nst_places[i][0]) < .5f && fabsf(nst_places[i][1]) < .5f, "place %d is inside the pixel", i); }
      CHECK(fabsf(x / 8) < .07f && fabsf(y / 8) < .07f, "the picture as a whole does not move: %f %f", x / 8, y / 8);
      write_file(list, "jitter nothing\n"); CHECK(!nst_load(), "jitter must name a step"); write_file(list, good); CHECK(nst_load(), "a file without it loads"); CHECK(!g_nst_shaker[0], "and turns it off"); }

    // `idle`: a step with nothing to add is not encoded, and the game's pass is not broken up. 100 x 50 / 255 is 20 where the step draws
    NvProg *none = [NvProg new]; none->sh[0] = vs; none->sh[1] = make_shader(lib, @"fs_none", "4444444444444444_b", 1); serial_put(pg_none.serial, none);
    size_t page = (size_t)getpagesize(); if (posix_memalign((void **)&g_block, page, page)) return 1; memset(g_block, 0, page); mtl_pool_add(g_block, page);
#define INPUTS "watch src tex 1111111111111111 2\nwatch rain cbv 1111111111111111 5 0 32\n"
#define HALF "step half before 4444444444444444 fx.metal half_of size 2 "
#define TIMES(n) "draw times" n " before 4444444444444444 fx.metal times onto target mix mul "
#define DRY "idle rain:0<=0 idle 1<=rain:4 "
#define LOAD(what, ...) do { write_file(list, INPUTS __VA_ARGS__); CHECK(nst_load(), what); } while (0)
    uint64_t f = 100; uint32_t n; tex_t *to = &scene;
#define SEE(wet, roof, want, enc, what) do { n = shared_frame(f++, to, wet, roof, 1); int v = value(to); CHECK(near_to(v, want) && n == (enc), "%s: %d, expected %d; %u encoders, expected %d", what, v, want, n, enc); } while (0)
    LOAD("rules on both steps", HALF DRY "in src\n" TIMES("") DRY "in half\n");
    SEE(1, 0, 20, 4, "wet: drawn"); SEE(0, 0, 100, 1, "dry: the game's one pass is all there is"); SEE(1, 0, 20, 4, "wet again in the next frame"); SEE(1, 1, 100, 1, "the second rule alone"); SEE(1, .5f, 20, 4, "and neither");
    SEE(NAN, 0, 20, 4, "what is no number holds no rule");
    LOAD("a rule on the kernel alone", HALF DRY "in src\n" TIMES("") "in half\n");
    SEE(0, 0, 100, 1, "what reads a resting step rests too"); SEE(1, 0, 20, 4, "and draws again");
    LOAD("a rule on the draw alone", HALF "in src\n" TIMES("") DRY "in half\n"); SEE(0, 0, 100, 3, "the kernel runs, the draw's pass does not"); SEE(1, 0, 20, 4, "both");
    // Two draws that share a pass: 100 x 50 / 255 x 50 / 255 is 4
    LOAD("the first of two rests", HALF "in src\n" TIMES("") DRY "in half\n" TIMES("2") "in half\n"); SEE(0, 0, 20, 4, "the second draw alone"); SEE(1, 0, 4, 4, "both in one pass");
    LOAD("the second of two rests", HALF "in src\n" TIMES("") "in half\n" TIMES("2") DRY "in half\n"); SEE(0, 0, 20, 4, "the first draw alone"); SEE(1, 0, 4, 4, "both in one pass");
    LOAD("the largest of several, and a factor", HALF "idle rain:0,1,2<=0.5*rain:3 in src\n" TIMES("") "in half\n");
    g_block[2] = 3; g_block[3] = 8; SEE(5, 0, 20, 4, "5 is more than half of 8"); SEE(4, 0, 100, 1, "4 is not"); g_block[2] = 6; SEE(4, 0, 20, 4, "the third is"); g_block[2] = g_block[3] = 0;
    write_file(list, INPUTS HALF "idle rain:0<=0 in src\ndraw times after 1111111111111111 fx.metal times onto target mix mul idle rain:0<=0 in src\n"); CHECK(nst_load(), "a rule on a step that runs after"); f = 140;
    SEE(0, 0, 100, 1, "after: rests");
    // A result of the frame before is gone after a rest
    LOAD("a count that can rest", "step count before 4444444444444444 fx.metal count size 2 idle rain:0<=0 in src prev:count\n" "draw add before 4444444444444444 fx.metal add onto target in count count\n");
    SEE(1, 0, 101, 4, "50 + 2 x 0.1"); SEE(1, 0, 152, 4, "50 + 2 x 0.2"); SEE(0, 0, 100, 1, "a rest"); SEE(1, 0, 101, 4, "from the start again");
    // Frames on their way to the GPU at once, by turns: each keeps its own answer though the block is written again right away
    LOAD("by turns", HALF DRY "in src\n" TIMES("") DRY "in half\n"); for (int i = 0; i < 6; i++) many[i] = make_tex(720 + (uint64_t)i);
    for (int round = 0; round < 5; round++) {
        for (int i = 0; i < 6; i++) shared_frame(f++, &many[i], (float)((i + round) & 1), 0, 0);
        mtl_drain(); CHECK(!mtl_last_commit_error(), "round %d completes with no GPU error", round);
        for (int i = 0; i < 6; i++) { int v = value(&many[i]), want = (i + round) & 1 ? 20 : 100; CHECK(near_to(v, want), "round %d, frame %d: %d, expected %d", round, i, v, want); }
    }
    static const char *odd[] = {"rain:0", "rain:0<=", "rain:8<=0", "src:0<=0", "snow:0<=0", "x*rain:0<=0", "2*3<=0", "rain:<=0", "rain:0,<=0", "rain:0<=rain:-1", "rain:0<=1e999"};
    for (size_t i = 0; i < sizeof odd / sizeof *odd; i++) { char s[600]; snprintf(s, sizeof s, INPUTS HALF "idle %s in src\n", odd[i]); write_file(list, s); CHECK(!nst_load(), "the rule %s is refused", odd[i]); }
    unlink(list); unlink(metal); rmdir(dir);
    printf("t_steps: %s (%d/%d checks, enc_thread=%d)\n", failed ? "FAILED" : "ok", checks - failed, checks, rec_on());
    return failed != 0;
} }
