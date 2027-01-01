// Added steps (DM_NVN_STEPS) in an NVN game's frame. Included by nvn_mtl.m. What they are, the file's format and what runs when: nvn_steps_core.inc; here is what is NVN's and Metal 4's.
typedef tex_t nst_more;                                   // the game's texture behind a watch
typedef __unsafe_unretained NvShader *nst_drawn;          // the fragment shader
#define NST_TABLE id<MTL4ArgumentTable>
#define NST_DRAWN nst_drawn
#define NST_LOG MLOG
#define NST_RED RED_ONCE
#define NST_NOTE(fmt, ...) PD("N %llu " fmt, g_stat_pass, __VA_ARGS__)
static uint64_t nst_frame(void) { return atomic_load(&g_cur_frame); }
static int nst_home(char *d, size_t n) { const char *m = getenv("DM_NVN_SHMAP"), *e = m ? strrchr(m, '/') : NULL; if (e) snprintf(d, n, "%.*s", (int)(e - m), m); return e != NULL; }
static int nst_slot(const char *s, int cb) { int r = atoi(s); return r < 0 || r >= (cb ? 16 : NTEX) ? -1 : r; }
static id<MTLLibrary> nst_lib(NSString *src, NSError **e) { return dev_lib(src, e); }
static id<MTLComputePipelineState> nst_cps(id<MTLFunction> fn, NSError **e) { return dev_cps(fn, e); }
static id<MTLRenderPipelineState> nst_pso(MTLRenderPipelineDescriptor *d, NSError **e) { return dev_rps(d, e); }
enum { NST_BIND = 13 };   // texture and buffer places of a step: NST_IN inputs and one more
static int nst_table(__strong id<MTL4ArgumentTable> *t, NSError **e) {
    MTL4ArgumentTableDescriptor *ad = [MTL4ArgumentTableDescriptor new]; ad.maxTextureBindCount = NST_BIND; ad.maxBufferBindCount = NST_BIND; NSError *err = nil; *t = rec_table([g_dev newArgumentTableWithDescriptor:ad error:&err]); if (err) *e = err; return *t != nil;
}
static void nst_table_drop(id<MTL4ArgumentTable> t) { defer_obj_unref(rec_table_real(t)); }
static void nst_drop(id o) { defer_obj_unref(o); }
static void nst_drop_tex(id<MTLTexture> t) { defer_obj_release(t); }
static void nst_made(id<MTLTexture> t) { res_add(t); }
static const char *nst_key_of(nst_drawn fs) { return fs->key; }
static int nst_reads(nst_drawn fs, const void *watch);
static int nst_width(void) { id<MTLTexture> m = R.rt.n > 0 && R.rt.color[0] ? tex_mtl_replay(R.rt.color[0]) : nil; return m ? (int)m.width : 0; }
#define NST_JITTER
#include "nvn_steps_core.inc"
_Static_assert(NST_BIND == NST_IN + 1, "a step's argument table holds its inputs and one more");

static int fmt_int_or_ds(MTLPixelFormat f);
// Whether the draw has this watch: a uniform slot counts only when the fragment shader reads it. A watch may list a whole program, and a variant without the block has whatever an earlier draw left in the slot (Super Mario Odyssey's haze on the Moon)
static int nst_reads(nst_drawn fs, const void *watch) {
    const nst_watch *w = watch; if (!w->cb || w->vs) return 1;
    for (int i = 0; i < fs->rf.nb; i++) if ((fs->rf.b[i].kind == NVN_RB_CBUF || fs->rf.b[i].kind == NVN_RB_UBOP) && fs->rf.b[i].reg == w->reg) return 1;
    return 0;
}
static void nst_forget(nst_watch *w) { (void)w; }
static int nst_take(nst_watch *w) {
    if (w->cb) {
        const p_bind_buf *u = &S.ubo[w->vs ? 0 : 1][w->reg]; void *mb; uint64_t mo, g_;
        if (!u->addr || u->size < (uint64_t)w->off + w->len || !mtl_gpu_addr(u->addr, u->size, &mb, &mo, &g_)) return 0;
        if (pend_hits(u->addr + w->off, w->len)) { static int once; if (!once++) MLOG("added steps: watch %s is written by the GPU in the same submission; its value of the submission before is used", w->name); }
        memcpy(w->bytes, (const void *)(u->addr + w->off), w->len);
    } else if (w->ds) {
        const tex_t *t = R.rt.depth; id<MTLTexture> m = t ? tex_mtl_replay(t) : nil; if (!m || m.textureType != MTLTextureType2D || m.sampleCount > 1 || !(m.usage & MTLTextureUsageShaderRead)) return 0;
        w->t = *t; w->tex = m;
    } else {
        int tid = bound_tex_id(bound_tex(1, w->reg)); void *tv = NULL; uint8_t tt = 0; uint32_t pf = 0; if (tid < 0) return 0;
        os_unfair_lock_lock(&g_rmu); tex_fast_rid_meta(tid, &tv, &tt, &pf); id<MTLTexture> t = (__bridge id<MTLTexture>)tv; int ok = t && tid < g_ntreg && g_treg[tid].ok && !g_treg[tid].gone; if (ok) w->t = g_treg[tid].t; os_unfair_lock_unlock(&g_rmu);
        if (!ok || (t.textureType != MTLTextureType2D && t.textureType != MTLTextureType2DArray) || t.sampleCount > 1 || !fam_is_valid(t)) return 0;
        w->tex = t;
    }
    return 1;
}
static void nst_target(nst_watch *w) {   // the draw's first colour target, when it is a whole texture or the first layer of an array
    const tex_t *t = R.rt.n > 0 ? R.rt.color[0] : NULL; uint64_t ser; int lv, sl; if (!t) return;
    rt_sub(&R.rt, 0, &ser, &lv, &sl); id<MTLTexture> m = tex_mtl_replay(t);
    if (m && (m.textureType == MTLTextureType2D || m.textureType == MTLTextureType2DArray) && m.sampleCount == 1 && !lv && !sl && fam_is_valid(m)) { w->t = *t; w->tex = m; }
    else if (m) { static int told; if (!told++) MLOG("added steps: the draw's target is of type %lu, %lu samples, level %d, layer %d, valid %d: not used", (unsigned long)m.textureType, (unsigned long)m.sampleCount, lv, sl, fam_is_valid(m)); }
}
static id<MTLTexture> nst_input_tex(nst_watch *w, uint64_t f, int target) { return target || w->tex.arrayLength == 1 ? nst_flat(w->tex, f) : w->tex; }
static id<MTLTexture> nst_onto(nst_step *s, nst_watch *w, uint64_t f, MTLSize *size) {
    id<MTLTexture> d = tex_mtl_replay(&w->t); (void)f;
    if (!d || (d.textureType != MTLTextureType2D && d.textureType != MTLTextureType2DArray) || fmt_int_or_ds(d.pixelFormat) || mtl_fmt_block(d.pixelFormat) || !(d.usage & MTLTextureUsageRenderTarget)) { RED_ONCE(208, "added step %s: its target (format %lu) cannot be drawn to", s->name, d ? (unsigned long)d.pixelFormat : 0ul); s->bad = 1; return nil; }
    *size = MTLSizeMake(d.width, d.height, 1); return d;
}
static void nst_cut(void) { rp_flush(); rp_end(); enc_close_blit(); }
// Draws that follow each other onto one texture share a render pass: a 4K picture is then read into the tiles and written back once, not once a draw. What a draw reads of the picture
// is still what the draw before it left ([[color(0)]] keeps the order). nst_close ends the pass: before a kernel, before a draw onto something else, and when a place's steps are done
static struct { __strong id<MTL4RenderCommandEncoder> en; __strong id<MTLTexture> d; tex_t rt, pair; int paired; } g_nst_open;
static void nst_close(void) {
    if (!g_nst_open.en) return;
    id<MTLTexture> d = g_nst_open.d; const tex_t *rt = &g_nst_open.rt; enc_r_end(g_nst_open.en); g_nst_open.en = nil; g_nst_open.d = nil;
    NVNcopyRegion rr = {0, 0, 0, (int)d.width, (int)d.height, 1}; gsb_store(rt, d, 0, 0, 1, &rr); if (g_nst_open.paired) bcp_after_to(rt, &g_nst_open.pair, 0, 0, &rr); ua_note_write(rt, d, 0, 0);
}
static int nst_encode(nst_step *s, nst_job *j, id<MTLTexture> d, const nst_watch *onto, id<MTLRenderPipelineState> rps) {
    size_t len = 256; for (int i = 0; i < j->nb; i++) len += (j->cb[i]->len + 255) & ~255u;
    id<MTLBuffer> pb; size_t po = arena_alloc(len, &pb); if (!pb) return 0; uint8_t *p = (uint8_t *)pb.contents + po;
    memcpy(p, &j->q, sizeof j->q); size_t o = 256; at_addr(s->at, pb.gpuAddress + po, 0, "added step table slot", 0);
    for (int i = 0; i < j->nb; i++) { memcpy(p + o, j->cb[i]->bytes, j->cb[i]->len); at_addr(s->at, pb.gpuAddress + po + o, (NSUInteger)i + 1, "added step table slot", 0); o += (j->cb[i]->len + 255) & ~255u; }
    for (int i = 0; i < j->nt; i++) [s->at setTexture:j->tx[i].gpuResourceID atIndex:(NSUInteger)i + !s->draw];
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
        [s->at setTexture:d.gpuResourceID atIndex:0]; [ce dispatchThreadgroups:MTLSizeMake((d.width + tw - 1) / tw, (d.height + th - 1) / th, 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)]; enc_c_end(ce);
    }
    return 1;
}
static __attribute__((noinline)) void nst_before_draw(NvShader *fs) { if (nst_draw(fs)) { args_dirty_all(); g_dss_dirty = 1; PSO_DIRTY(); } }
static inline void nst_step_draw(__unsafe_unretained NvProg *pr) { if (__builtin_expect(g_nst_on, 0) && (g_nst_on > 0 || nst_init()) && pr && pr->sh[1]) nst_before_draw(pr->sh[1]); }
