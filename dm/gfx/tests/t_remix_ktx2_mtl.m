// DM_TEX_OVERRIDE_DIR's textures on a device (nvn_remix_ktx2.h nxr_ktx2_texture, the function nvn_remix.inc calls): a parsed file becomes a texture of the right format, size
// and level count, each level holds the bytes of that level of the file (which stores the smallest level first), a map declared sRGB is made linear, and the view nxr_bind
// asks for (the format's sRGB twin, a channel swizzle) can be made. Run with MTL_DEBUG_LAYER=1, so a call Metal's validation refuses stops the test. Passes with a note where
// there is no Metal device. No game files.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include "../nvn/nvn_remix_ktx2.h"
#include "t_remix_ktx2_fixture.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static void one(id<MTLDevice> dev, const char *name, uint32_t vk, uint32_t bw, uint32_t bh, uint32_t bpb, int srgb, int linear, MTLPixelFormat want, uint32_t w, uint32_t h) {
    fx_file f; fx_make(&f, vk, w, h, bw, bh, bpb, srgb);
    nxr_ktx2 k; char err[240] = "";
    if (nxr_ktx2_parse(f.p, f.n, &k, err, sizeof err)) { CHECK(0, "%s: refused: %s", name, err); free(f.p); return; }
    id<MTLTexture> t = nxr_ktx2_texture(dev, &k, f.p, linear);
    CHECK(t != nil, "%s: no texture", name);
    if (t) {
        CHECK(t.pixelFormat == want, "%s: MTLPixelFormat %lu, expected %lu", name, (unsigned long)t.pixelFormat, (unsigned long)want);
        CHECK(t.width == w && t.height == h && t.textureType == MTLTextureType2D, "%s: %lux%lu type %lu", name, (unsigned long)t.width, (unsigned long)t.height, (unsigned long)t.textureType);
        CHECK(t.mipmapLevelCount == f.levels, "%s: %lu levels, expected %u", name, (unsigned long)t.mipmapLevelCount, f.levels);
        for (uint32_t l = 0; l < f.levels; l++) {   // each level reads back as the file's bytes of that level, compressed blocks included
            uint8_t *got = calloc(1, (size_t)f.len[l]);
            [t getBytes:got bytesPerRow:k.lv[l].row fromRegion:MTLRegionMake2D(0, 0, f.w[l], f.h[l]) mipmapLevel:l];
            CHECK(!memcmp(got, f.p + f.off[l], (size_t)f.len[l]), "%s: level %u (%ux%u) does not hold the file's bytes of that level", name, l, f.w[l], f.h[l]);
            free(got);
        }
        MTLPixelFormat twin = (MTLPixelFormat)nxr_pf_as((uint32_t)t.pixelFormat, !nxr_pf_is_srgb((uint32_t)t.pixelFormat));   // what nxr_bind makes for a game view of the other decoding, with its swizzle
        MTLTextureSwizzleChannels sw = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleBlue, MTLTextureSwizzleGreen, MTLTextureSwizzleRed, MTLTextureSwizzleAlpha);
        id<MTLTexture> v = [t newTextureViewWithPixelFormat:twin textureType:MTLTextureType2D levels:NSMakeRange(0, t.mipmapLevelCount) slices:NSMakeRange(0, 1) swizzle:sw];
        CHECK(v != nil && v.pixelFormat == twin && v.mipmapLevelCount == t.mipmapLevelCount, "%s: no view of format %lu with a swizzle", name, (unsigned long)twin);
    }
    free(f.p);
}

// The asset factory's own files, as nvn_remix.inc loads them: the albedo as declared, the maps linear. Returns how many became textures, -1 with no folder
static int folder(id<MTLDevice> dev, NSString *dir) {
    NSArray<NSString *> *names = [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil]; if (!names) return -1;
    int n = 0;
    for (NSString *nm in names) { if (![nm hasSuffix:@".ktx2"]) continue;
        NSData *data = [NSData dataWithContentsOfFile:[dir stringByAppendingPathComponent:nm]]; nxr_ktx2 k; char err[240] = "";
        if (!data || nxr_ktx2_parse(data.bytes, data.length, &k, err, sizeof err)) { CHECK(0, "%s: refused: %s", nm.UTF8String, err); continue; }
        int bc = k.pf >= NXR_PF_BC1 && k.pf <= NXR_PF_BC7_SRGB; if (bc && !dev.supportsBCTextureCompression) continue;
        int map = [nm hasSuffix:@"_normal.ktx2"] || [nm hasSuffix:@"_rough.ktx2"];
        id<MTLTexture> t = nxr_ktx2_texture(dev, &k, data.bytes, map);
        CHECK(t && t.width == k.width && t.height == k.height && t.mipmapLevelCount == k.levels, "%s: texture %lux%lu with %lu levels, the file has %ux%u with %u", nm.UTF8String,
              (unsigned long)t.width, (unsigned long)t.height, (unsigned long)t.mipmapLevelCount, k.width, k.height, k.levels);
        CHECK(t.pixelFormat == (MTLPixelFormat)(map ? nxr_pf_as(k.pf, 0) : k.pf) && !(map && nxr_pf_is_srgb((uint32_t)t.pixelFormat)), "%s: MTLPixelFormat %lu", nm.UTF8String, (unsigned long)t.pixelFormat);
        for (uint32_t l = 0; t && l < k.levels; l++) { NSMutableData *got = [NSMutableData dataWithLength:(NSUInteger)k.lv[l].len];
            [t getBytes:got.mutableBytes bytesPerRow:k.lv[l].row fromRegion:MTLRegionMake2D(0, 0, k.lv[l].w, k.lv[l].h) mipmapLevel:l];
            CHECK(!memcmp(got.bytes, (const uint8_t *)data.bytes + k.lv[l].off, (size_t)k.lv[l].len), "%s: level %u does not hold the file's bytes", nm.UTF8String, l); }
        n += t != nil;
    }
    return n;
}

// The three places the host takes a texture's hash must agree (nvn_remix.inc: nxr_uploaded and nxr_copied hash the game's rows, nxr_rb_flush hashes level 0 read back from the
// host texture): rows copied into a private texture from a buffer whose rows lie `stride` bytes apart, as a game's staging buffer may hold them, then read back with
// nxr_level0_to_buffer, give the hash of the source rows. Sizes that are not whole blocks included
static void readback(id<MTLDevice> dev, id<MTLCommandQueue> q, const char *name, MTLPixelFormat pf, uint32_t bw, uint32_t bh, uint32_t bpb, uint32_t w, uint32_t h, size_t pad) {
    size_t pitch = (size_t)((w + bw - 1) / bw) * bpb, rows = (h + bh - 1) / bh, stride = pitch + pad;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO];
    d.storageMode = MTLStorageModePrivate; d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    id<MTLBuffer> src = [dev newBufferWithLength:stride * rows options:MTLResourceStorageModeShared], dst = [dev newBufferWithLength:pitch * rows options:MTLResourceStorageModeShared];
    CHECK(t && src && dst, "%s %ux%u: texture or buffers not made", name, w, h); if (!t || !src || !dst) return;
    uint8_t *sp = src.contents; uint32_t x = 0x9E3779B9u ^ (w * 31 + h);
    for (size_t i = 0; i < stride * rows; i++) { x = x * 1664525u + 1013904223u; sp[i] = (uint8_t)(x >> 24); }
    memset(dst.contents, 0, pitch * rows);
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
    [b copyFromBuffer:src sourceOffset:0 sourceBytesPerRow:stride sourceBytesPerImage:stride * rows sourceSize:MTLSizeMake(w, h, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    nxr_level0_to_buffer(b, t, dst, 0, pitch, rows);
    [b endEncoding]; [cb commit]; [cb waitUntilCompleted];
    CHECK(cb.status == MTLCommandBufferStatusCompleted, "%s %ux%u: the copies failed: %s", name, w, h, cb.error.localizedDescription.UTF8String);
    uint64_t hs = 0, hr = nxr_xxh64(dst.contents, pitch * rows, 0);
    CHECK(nxr_hash_rows(sp, stride, pitch, rows, &hs) == 0 && hs == hr, "%s %ux%u, rows %zu bytes apart: the copy's source hashes to %016llx, the texture read back to %016llx", name, w, h, stride,
          (unsigned long long)hs, (unsigned long long)hr);
}

int main(int argc, char **argv) { @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (!dev) { printf("remix_ktx2_mtl: no Metal device: skipped\n"); return 0; }
    { NSString *dir = argc > 1 ? @(argv[1]) : @"/tmp/nxremix_ktx2_interop"; int n = folder(dev, dir);
      if (n < 0 && argc > 1) { printf("FAIL %s: cannot be read\n", dir.UTF8String); fails++; }
      else if (n < 0) printf("remix_ktx2_mtl: no %s: generated fixtures only\n", dir.UTF8String);
      else printf("remix_ktx2_mtl: %d files of %s made into textures\n", n, dir.UTF8String); }
    // the formats and sizes Fire Emblem: Three Houses binds in a monastery frame (BC1 sRGB and BC3 2048x2048, 2048x1024, 4096x512, 512x512), and others the hooks take
    { id<MTLCommandQueue> q = [dev newCommandQueue];
      static const struct { const char *name; MTLPixelFormat pf; uint32_t bw, bh, bpb; } RB[] = {{"BC1 sRGB", MTLPixelFormatBC1_RGBA_sRGB, 4, 4, 8}, {"BC1", MTLPixelFormatBC1_RGBA, 4, 4, 8},
          {"BC3", MTLPixelFormatBC3_RGBA, 4, 4, 16}, {"BC3 sRGB", MTLPixelFormatBC3_RGBA_sRGB, 4, 4, 16}, {"BC4", MTLPixelFormatBC4_RUnorm, 4, 4, 8}, {"BC5", MTLPixelFormatBC5_RGUnorm, 4, 4, 16},
          {"BC7", MTLPixelFormatBC7_RGBAUnorm, 4, 4, 16}, {"RGBA8", MTLPixelFormatRGBA8Unorm, 1, 1, 4}, {"RGBA8 sRGB", MTLPixelFormatRGBA8Unorm_sRGB, 1, 1, 4}, {"R8", MTLPixelFormatR8Unorm, 1, 1, 1},
          {"ASTC 4x4", MTLPixelFormatASTC_4x4_LDR, 4, 4, 16}};
      static const uint32_t SZ[][2] = {{2048, 2048}, {2048, 1024}, {4096, 512}, {512, 512}, {100, 36}, {5, 3}};
      if (!dev.supportsBCTextureCompression) printf("remix_ktx2_mtl: no BC formats on this device: their readbacks skipped\n");
      for (size_t i = 0; i < sizeof RB / sizeof *RB; i++) { if (RB[i].pf >= MTLPixelFormatBC1_RGBA && RB[i].pf <= MTLPixelFormatBC7_RGBAUnorm_sRGB && !dev.supportsBCTextureCompression) continue;
          for (size_t k = 0; k < sizeof SZ / sizeof *SZ; k++) { readback(dev, q, RB[i].name, RB[i].pf, RB[i].bw, RB[i].bh, RB[i].bpb, SZ[k][0], SZ[k][1], 0);
              readback(dev, q, RB[i].name, RB[i].pf, RB[i].bw, RB[i].bh, RB[i].bpb, SZ[k][0], SZ[k][1], (size_t)RB[i].bpb * 3); } } }
    one(dev, "astc albedo", 158, 4, 4, 16, 1, 0, MTLPixelFormatASTC_4x4_sRGB, 256, 128);
    one(dev, "astc normal", 157, 4, 4, 16, 0, 1, MTLPixelFormatASTC_4x4_LDR, 256, 128);
    one(dev, "astc rough", 157, 4, 4, 16, 0, 1, MTLPixelFormatASTC_4x4_LDR, 100, 36);
    one(dev, "astc 6x6 albedo", 166, 6, 6, 16, 1, 0, MTLPixelFormatASTC_6x6_sRGB, 100, 36);
    one(dev, "astc 8x8 albedo", 172, 8, 8, 16, 1, 0, MTLPixelFormatASTC_8x8_sRGB, 512, 512);
    one(dev, "rgba8 albedo", 43, 1, 1, 4, 1, 0, MTLPixelFormatRGBA8Unorm_sRGB, 64, 64);
    one(dev, "rgba8 albedo of a linear source", 37, 1, 1, 4, 0, 0, MTLPixelFormatRGBA8Unorm, 5, 3);
    one(dev, "rgba8 normal", 37, 1, 1, 4, 0, 1, MTLPixelFormatRGBA8Unorm, 64, 64);
    one(dev, "r8 rough", 9, 1, 1, 1, 0, 1, MTLPixelFormatR8Unorm, 64, 64);
    // a map whose file declares sRGB is still made linear
    one(dev, "astc normal declared sRGB", 158, 4, 4, 16, 1, 1, MTLPixelFormatASTC_4x4_LDR, 64, 64);
    one(dev, "rgba8 rough declared sRGB", 43, 1, 1, 4, 1, 1, MTLPixelFormatRGBA8Unorm, 64, 64);
    if (dev.supportsBCTextureCompression) {
        one(dev, "bc7 albedo", 146, 4, 4, 16, 1, 0, MTLPixelFormatBC7_RGBAUnorm_sRGB, 256, 128);
        one(dev, "bc7 normal", 145, 4, 4, 16, 0, 1, MTLPixelFormatBC7_RGBAUnorm, 100, 36);
        one(dev, "bc7 normal declared sRGB", 146, 4, 4, 16, 1, 1, MTLPixelFormatBC7_RGBAUnorm, 64, 64);
        one(dev, "bc4 rough", 139, 4, 4, 8, 0, 1, MTLPixelFormatBC4_RUnorm, 256, 128);
    } else printf("remix_ktx2_mtl: %s has no BC formats: BC7 and BC4 skipped\n", dev.name.UTF8String);
    printf("remix_ktx2_mtl: %d checks on %s, %s\n", checks, dev.name.UTF8String, fails ? "FAILED" : "passed");
    return fails != 0;
} }
