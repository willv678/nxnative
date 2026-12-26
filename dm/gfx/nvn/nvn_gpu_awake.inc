// macOS's GPU power controller, kept in its performance mode (included by nvn_mtl.m; Mac only).
// The controller has two modes (IOReport, "GPU Power Controller States"): PERF and SE. About 27 s after the GPU was last busy without a gap it goes from PERF to SE and walks the clock
// from its top state to its lowest in 6 s, whatever the deadline, with no thermal or power limit in force. A frame of 11 ms then takes 26 ms, the frame step goes to 30 fps, and the GPU,
// waited for by the game each frame, is never busy without a gap again: the clock stays down for good (Breath of the Wild, standing still on an M2 Pro). A scene that moves fills
// the GPU now and then by itself. So: every AWAKE_EVERY_NS, AWAKE_NUDGE_NS of small compute commands at the lowest foreground priority, which take what the game leaves. 80 ms was
// enough most times but not every time, 40 ms never. A game found at the low clock (mtl_gpu_awake_stuck, from the frame step) gets AWAKE_WAKE_NS.
// DM_GPU_AWAKE: 0 off, 1 both (default), 2 only the long one
#define AWAKE_EVERY_NS 12000000000ull
#define AWAKE_NUDGE_NS 200000000ull
#define AWAKE_WAKE_NS  3000000000ull
#define AWAKE_BUSY 0.4      // GPU time over wall time: a game under this fits its frame at the lowest clock too (about 2.4 times as slow)
#define AWAKE_CHUNK_S 0.0005   // a command's length: what a pass of the game waits at most
#if TARGET_OS_OSX
@protocol DMQueuePriority - (BOOL)setGPUPriority:(NSUInteger)p; @end   // no public API: 0 high, 1 default, 2 low
static _Atomic int g_awake_busy; static _Atomic uint32_t g_awake_n = 2000; static _Atomic uint64_t g_awake_last;
static int awake_mode(void) { static _Atomic int v = -1; int x = atomic_load(&v); if (x < 0) { const char *e = getenv("DM_GPU_AWAKE"); x = e && *e ? atoi(e) : 1; atomic_store(&v, x); } return x; }
static int awake_allowed(void) { NSProcessInfo *p = NSProcessInfo.processInfo; return p.thermalState <= NSProcessInfoThermalStateFair && !p.lowPowerModeEnabled; }
static void awake_run(uint64_t len) {   // on its own dispatch queue
    static id<MTLCommandQueue> q; static id<MTLComputePipelineState> pso; static id<MTLBuffer> b; static int bad;
    if (!q && !bad) {
        NSError *err = nil; id<MTLCommandQueue> c = [g_dev newCommandQueue];
        id<MTLLibrary> l = [g_dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal; kernel void k(device float *o [[buffer(0)]], constant uint &n [[buffer(1)]], uint i [[thread_position_in_grid]]) { float x = i; for (uint j = 0; j < n; j++) x = fma(x, 1.0001f, 0.5f); o[i & 1023] = x; }" options:nil error:&err];
        if (l) pso = [g_dev newComputePipelineStateWithFunction:[l newFunctionWithName:@"k"] error:&err];
        b = [g_dev newBufferWithLength:4096 options:MTLResourceStorageModePrivate];
        // Without the low priority a nudge would hold the game's frame for its whole length, so then there is none
        if (pso && b && [c respondsToSelector:@selector(setGPUPriority:)] && [(id<DMQueuePriority>)c setGPUPriority:2]) { c.label = @"dm gpu awake"; q = c; }
        else { bad = 1; MLOG("GPU awake: off, no low-priority queue here (%s)", err ? err.localizedDescription.UTF8String : "setGPUPriority"); }
    }
    if (q) {
        dispatch_semaphore_t s = dispatch_semaphore_create(3); uint64_t end = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + len;
        while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) < end) @autoreleasepool {
            dispatch_semaphore_wait(s, DISPATCH_TIME_FOREVER);
            uint32_t n = atomic_load(&g_awake_n); id<MTLCommandBuffer> c = [q commandBuffer]; id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
            [e setComputePipelineState:pso]; [e setBuffer:b offset:0 atIndex:0]; [e setBytes:&n length:4 atIndex:1];
            [e dispatchThreads:MTLSizeMake(1 << 16, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; [e endEncoding];
            [c addCompletedHandler:^(id<MTLCommandBuffer> d) {   // an eighth of the way to the length wanted: the game's work in between counts in the measured time
                double t = d.GPUEndTime - d.GPUStartTime; if (t > 1e-6) { double w = n * (AWAKE_CHUNK_S / t); w = w < n * 0.5 ? n * 0.5 : w > n * 2.0 ? n * 2.0 : w; w = n + (w - n) / 8; atomic_store(&g_awake_n, (uint32_t)(w < 100 ? 100 : w > 200000 ? 200000 : w)); }
                dispatch_semaphore_signal(s); }];
            [c commit];
        }
        for (int i = 0; i < 3; i++) dispatch_semaphore_wait(s, DISPATCH_TIME_FOREVER);
        for (int i = 0; i < 3; i++) dispatch_semaphore_signal(s);
    }
    atomic_store(&g_awake_last, clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); atomic_store(&g_awake_busy, 0);
}
static void awake_start(uint64_t len) {
    static dispatch_queue_t dq; static dispatch_once_t once; dispatch_once(&once, ^{ dq = dispatch_queue_create("dm.gpu.awake", dispatch_queue_attr_make_with_qos_class(NULL, QOS_CLASS_USER_INITIATED, 0)); });
    if (!atomic_exchange(&g_awake_busy, 1)) dispatch_async(dq, ^{ awake_run(len); });
}
static void gpu_awake_frame(uint64_t f) {   // each frame, from mtl_set_frame
    static uint64_t t0; static double gpu; if (!awake_mode() || f < 16) return;
    double g = mtl_gpu_ms(f - 8); if (g > 0) gpu += g;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); if (!t0) { t0 = now; gpu = 0; atomic_store(&g_awake_last, now); return; }
    if (now - t0 < 1000000000ull) return;
    double busy = gpu * 1e6 / (double)(now - t0); t0 = now; gpu = 0;
    if (awake_mode() != 1 || busy < AWAKE_BUSY || now - atomic_load(&g_awake_last) < AWAKE_EVERY_NS || !awake_allowed()) return;
    static int n; if (!n++) MLOG("GPU awake: %.0f%% of the time busy; a short low-priority nudge every %llu s keeps macOS from lowering its clock (DM_GPU_AWAKE=0 turns this off)", busy * 100, AWAKE_EVERY_NS / 1000000000ull);
    awake_start(AWAKE_NUDGE_NS);
}
void mtl_gpu_awake_stuck(void) {   // from the frame step (hle_nvn.c fstep_stuck), which spaces the calls out
    if (!awake_mode() || !awake_allowed()) return;
    static int n; if (n++ < 20) MLOG("GPU awake: the clock is down and the frame step with it; %llu s of low-priority work to raise it", AWAKE_WAKE_NS / 1000000000ull);
    awake_start(AWAKE_WAKE_NS);
}
#else
static void gpu_awake_frame(uint64_t f) { (void)f; }
void mtl_gpu_awake_stuck(void) {}
#endif
