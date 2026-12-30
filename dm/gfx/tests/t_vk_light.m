// DM_VK_LIGHT (../vk/vk_light.h): a small game laid out as Nintendo's Hagi draws a GameCube game (position matrices at 3.0, lights at 3.3, the projection in the push constants) has a floor and a plate
// over it, and the sun straight above. The pixels are read back: with the switch off, with the plate's shadow, and with added steps (DM_NVN_STEPS) before, behind and inside the world. The steps must
// find the shadow in the picture, the game's own depth and projection in their watches, and the light's own map and block. In one submit and in two, render passes and dynamic rendering.
#define T_SIZE 64
#define main t_vk_steps_main
#include "t_vk_steps.m"
#undef main

static const char *const lit_body[NSH] = {   // printf formats, the shader's key in each
    // the floor (0..5) and the plate (6..11) by their vertex number; Vulkan's y points down, and the game's shaders come translated with y turned round
    "vertex float4 vk_%s(uint i [[vertex_id]], constant float4* m [[buffer(8)]], constant float4* c [[buffer(9)]]) {\n"
    "  float2 q = float2((i %% 6) & 1, (i %% 6) / 2 == 1 || i %% 6 == 5 ? 1 : 0); if (i %% 6 == 3) q = float2(1, 0); if (i %% 6 == 4) q = float2(0, 1);\n"
    "  float4 p = i < 6 ? float4(mix(-3000.0, 3000.0, q.x), 0, mix(-20.0, -3000.0, q.y), 1) : float4(mix(-150.0, 150.0, q.x), 60, mix(-300.0, -800.0, q.y), 1);\n"
    "  float4 v = float4(dot(m[0], p), dot(m[1], p), dot(m[2], p), 1), o = float4(dot(c[3], v), dot(c[4], v), dot(c[5], v), dot(c[6], v)); o.y = -o.y; return o; }\n",
    "fragment float4 vk_%s(float4 p [[position]]) { return float4(0.5); }\n",
    "vertex float4 vk_%s(uint i [[vertex_id]]) { return float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
    "fragment float4 vk_%s(float4 p [[position]], texture2d<float> t [[texture(0)]]) { return t.read(uint2(p.xy)); }\n",
    "fragment float4 vk_%s(float4 p [[position]]) { if (p.x > -1.0) discard_fragment(); return float4(1.0); }\n",
    "fragment float4 vk_%s(float4 p [[position]]) { return float4(0.1); }\n"};
enum { TWO = 256, BLOB = 512 };   // more of frame()'s flags: the plate in a second submit, the game's painted shadow
static VkDescriptorSet s_hagi; static VkPipeline p_blob, p_blob_dyn; static VkRenderPass rp_first, rp_second;
static const float CAM[16] = {1.5f, 0, 0, 0, 0, -2, 0, 0, 0, 0, 10 / 4990.f, 50000 / 4990.f, 0, 0, -1, 0};   // near 10, far 5000: depth 1 near, 0 far
static void lit_pipes(void) {
    p_world = make_pipe(rp_world, VS_WORLD, FS_WORLD, 1, 1); p_none = make_pipe(rp_world, VS_FULL, FS_NONE, 1, 1); p_post = make_pipe(rp_post, VS_FULL, FS_POST, 1, 0);
    p_world_dyn = make_pipe(NULL, VS_WORLD, FS_WORLD, 1, 1); p_post_dyn = make_pipe(NULL, VS_FULL, FS_POST, 1, 0);
    p_none->cuts = 1;   // its SPIR-V would say that it drops pixels
    p_blob = make_pipe(rp_world, VS_WORLD, FS_COPY_MS, 1, 1); p_blob_dyn = make_pipe(NULL, VS_WORLD, FS_COPY_MS, 1, 1);
    for (int i = 0; i < 2; i++) { VkPipeline p = i ? p_blob_dyn : p_blob; p->blend_on = 1; p->blend_src = VK_BLEND_FACTOR_ZERO; p->blend_dst = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR; p->dwrite = 0; }   // as the light tells a painted shadow; drawn, it is plain dark grey here
}
static void state(VkCommandBuffer cb) {
    VkViewport vp = {0, 0, N, N, 1, 0}; VkRect2D sc = {{0, 0}, {N, N}}; float pc[28] = {0}; memcpy(pc + 12, CAM, sizeof CAM);
    h_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 3, 1, &s_hagi, 0, NULL); h_vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc); h_vkCmdSetViewport(cb, 0, 1, &vp); h_vkCmdSetScissor(cb, 0, 1, &sc);
}
static void world_pass(VkCommandBuffer cb, VkRenderPass rp, int f) {
    if (f & DYN) { begin(cb, 0, f); return; }
    VkClearValue cl[2] = {{.color = {{0, 0, 0, 1}}}, {.depthStencil = {1, 0}}}; VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb_world, .renderArea = {{0, 0}, {N, N}}, .clearValueCount = 2, .pClearValues = cl};
    h_vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
}
static void lit_frame(int f) {
    VkCommandBuffer cb = new_cb(); state(cb); world_pass(cb, f & TWO ? rp_first : rp_world, f);
    h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, f & DYN ? p_world_dyn : p_world); h_vkCmdDraw(cb, 6, 1, 0, 0);
    if (f & TWO) { h_vkCmdEndRenderPass(cb); submit(cb, 0); cb = new_cb(); state(cb); world_pass(cb, rp_second, f); h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_world); }
    h_vkCmdDraw(cb, 6, 1, 6, 0);
    if (f & BLOB) { h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, f & DYN ? p_blob_dyn : p_blob); h_vkCmdDraw(cb, 6, 1, 6, 0); }
    if (f & TWICE) { h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_none); h_vkCmdDraw(cb, 3, 1, 0, 0); }
    h_vkCmdEndRenderPass(cb);
    h_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &s_scene, 0, NULL); begin(cb, 1, f & DYN);
    h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, f & DYN ? p_post_dyn : p_post); h_vkCmdDraw(cb, 3, 1, 0, 0); h_vkCmdEndRenderPass(cb);
    submit(cb, 1); g_frames++; vpd_frame();
}
// Three places of the picture: the floor under the plate, the floor in the sun, the plate; and the sky
static int at(int x, int y) { return px[4 * (y * N + x)]; }
static void expect(const char *what, int shade, int sun, int plate, int sky) {
    int v[4]; for (int i = 0; i < 2; i++) {   // the picture itself, then the game's own copy of it
        read_img(i ? last : scene); v[0] = at(32, 47); v[1] = at(4, 47); v[2] = at(32, 38); v[3] = at(32, 4);
        CHECK(near_to(v[0], shade) && near_to(v[1], sun) && near_to(v[2], plate) && near_to(v[3], sky), "%s, %s: shade %d, sun %d, plate %d, sky %d; expected %d, %d, %d, %d", what, i ? "the game's copy" : "the picture", v[0], v[1], v[2], v[3], shade, sun, plate, sky);
    }
}
static void light(const char *v) { if (v) setenv("DM_VK_LIGHT", v, 1); else unsetenv("DM_VK_LIGHT"); g_li.on = -1; light_on(); }
#define LOAD(...) CHECK(load(__VA_ARGS__), "a file loads, line %d", __LINE__)

int main(void) { @autoreleasepool {
    dev = &g_device; dev_init(); if (!mkdtemp(dir)) return 1; snprintf(list, sizeof list, "%s/steps.txt", dir); snprintf(metal, sizeof metal, "%s/fx.metal", dir);
    write_file(metal, "#include <metal_stdlib>\nusing namespace metal;\nstruct P { float4 out_size, in_size; uint frame, prev_ok; float time; uint pad; };\n"
        "struct L { float4 map[8], sun, size, proj[4], view, depth; };\n"
        "kernel void same(texture2d<float, access::write> o [[texture(0)]], texture2d<float> a [[texture(1)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
        "{ if (any(q >= uint2(p.out_size.xy))) return; o.write(a.read(q), q); }\n"
        "fragment float4 more(float4 c [[position]], texture2d<float> a [[texture(0)]]) { return float4(float3(0.1), 1.0); }\n"
        "fragment float4 copy(float4 c [[position]], texture2d<float> a [[texture(0)]]) { return float4(a.read(uint2(c.xy)).rgb, 0.0); }\n"
        // the distance, from the depth and the projection the game has pushed: 1000 is white
        "fragment float4 far(float4 c [[position]], texture2d<float> d [[texture(0)]], constant P& p [[buffer(0)]], constant float4* m [[buffer(1)]]) { return float4(float3(m[2].w / (d.read(uint2(c.xy)).x + m[2].z) / 1000.0), 0.0); }\n"
        // the light's own numbers: 1 in the sun, 0.2 in the shade; green the sun's way, blue what is beyond both maps
        "fragment float4 sunny(float4 c [[position]], texture2d<float> d [[texture(0)]], depth2d_array<float> map [[texture(1)]], constant P& p [[buffer(0)]], constant L& l [[buffer(1)]]) {\n"
        "  float2 n = (c.xy - l.view.xy) / l.view.zw * 2.0 - 1.0; float w = l.proj[2].w / (d.read(uint2(c.xy)).x + l.proj[2].z); float4 v = float4(n.x * w / l.proj[0].x, n.y * w / l.proj[1].y, -w, 1.0);\n"
        "  float3 s = float3(dot(l.map[0], v), dot(l.map[1], v), dot(l.map[2], v)); float lit = map.sample(sampler(filter::nearest), s.xy, 0) + 0.002 < s.z ? 0.2 : 1.0;\n"
        "  return float4(lit, -l.sun.y, any(s.xy < 0.0) || any(s.xy > 1.0) ? 1.0 : 0.0, 0.0); }\n");
    setenv("DM_NVN_STEPS", list, 1); write_file(list, "# none yet\n"); setenv("DM_NVN_STEPS_LIVE", "1", 1); light(NULL);
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; h_vkCreateCommandPool(dev, &cpi, NULL, &pool);
    VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 1 << 20}; h_vkAllocateMemory(dev, &mi, NULL, &mem); g_read = new_buf(N * N * 4); ub = new_buf(1024);
    float *u = (float *)bytes(ub); u[0] = u[5] = u[10] = 1; u[7] = -100;   // the camera: 100 over the floor, looking along -z
    u[64 + 13] = 100000 - 100;                                            // the light, in the camera's space: straight above
    static shres hagi[] = {{'u', 3, 8, 1, 0, 0}, {'p', 0, 9, 1, 0, 0}}; make_shaders(lit_body, hagi, 2);
    make_layouts(); VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL}, {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL}}; VkDescriptorSetLayout set3;
    VkDescriptorSetLayoutCreateInfo lc = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b}; h_vkCreateDescriptorSetLayout(dev, &lc, NULL, &set3);
    VkDescriptorSetLayout sets[] = {set0, set1, set0, set3}; VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 112};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 4, .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc}; h_vkCreatePipelineLayout(dev, &li, NULL, &layout);
    s_hagi = new_set(set3); for (uint32_t i = 0; i < 2; i++) { VkDescriptorBufferInfo bi = {ub, i * 256, 256}; VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_hagi, .dstBinding = i * 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi}; h_vkUpdateDescriptorSets(dev, 1, &w, 0, NULL); }
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; h_vkCreateSampler(dev, &si, NULL, &smp);
    scene = new_img(RGBA, 1); last = new_img(RGBA, 1); depth = new_img(DEPTH, 1); v_scene = new_view(scene, RGBA, VK_IMAGE_VIEW_TYPE_2D); v_last = new_view(last, RGBA, VK_IMAGE_VIEW_TYPE_2D); v_depth = new_view(depth, DEPTH, VK_IMAGE_VIEW_TYPE_2D); s_scene = tex_set(v_scene);
    rp_world = make_pass(1, 1, 0); rp_first = make_pass(1, 1, 2); rp_second = make_pass(1, 1, 1); rp_post = make_pass(0, 1, 0); fb_world = make_fb(rp_world, 2, (VkImageView[]){v_scene, v_depth}); fb_post = make_fb(rp_post, 1, &v_last);

    // Off: the game's own picture, painted shadow and all, with nothing kept or drawn for a light
    static const char *add = "watch scene tex $P 1.0\ndraw more before $P fx.metal more onto scene in scene2\n", *add_ok = "watch scene tex $P 1.0\nwatch dist depth $W crop draw\ndraw more before $P fx.metal more onto scene in dist\n";
    static const char *numbers = "watch dist depth $W crop draw\nwatch cam cbv $W push 48 64\nwatch scene tex $P 1.0\ndraw far before $P fx.metal far onto scene in dist cam\n";
    static const char *own = "watch dist depth $W crop draw\nwatch map light map\nwatch sun light block\nwatch scene tex $P 1.0\ndraw sunny before $P fx.metal sunny onto scene in dist map sun\n";
    static uint8_t off[2][N * N * 4], dist[2][N * N * 4];
    lit_pipes(); CHECK(!p_world->pd, "off: a pipeline keeps no description");
    for (int d = 0; d < 2; d++) { load("# none\n"); lit_frame(d ? DYN : 0); expect("off", 128, 128, 128, 0); memcpy(off[d], px, sizeof px); lit_frame(BLOB | (d ? DYN : 0)); expect("off, the painted shadow", 128, 128, 26, 0); }
    lit_frame(TWO); expect("off, two submits", 128, 128, 128, 0); CHECK(!g_lf.open && !g_lf.map && !g_lf.color, "off: nothing was looked at or made");
    LOAD(add_ok); lit_frame(0); expect("off, a step", 153, 153, 153, 26); LOAD(numbers); lit_frame(0); read_img(scene); memcpy(dist[0], px, sizeof px); CHECK(near_to(at(32, 47), 105), "the floor's distance under the plate: %d, expected 105", at(32, 47));
    LOAD(own); lit_frame(0); expect("off, a step that reads the light is left out", 128, 128, 128, 0); CHECK(!load(add), "a step without its input is refused");
    CHECK(!load("watch m light sun\n") && !load("watch m light map crop draw\n") && !load("watch m light block\nwatch s tex $P 1.0\nstep x before $P fx.metal same idle m:64<=1 in s\n"), "wrong light lines are refused");

    // On: the floor under the plate at 0.45 x 0.92 of its colour (shadow=0.55), the rest as it was
    light("shadow=0.55 sun=0 ao=0"); light_params(); lit_pipes(); CHECK(p_world->pd != nil, "on: a pipeline keeps its description"); enum { SHADE = 53 };
    for (int f = 0; f <= DYN; f += DYN) {
        const char *how = f ? "dynamic rendering" : "render passes"; char t[100];
        load("# none\n"); lit_frame(f); snprintf(t, sizeof t, "the light, %s", how); expect(t, SHADE, 128, 128, 0); lit_frame(f | BLOB); snprintf(t, sizeof t, "the painted shadow is left out, %s", how); expect(t, SHADE, 128, 128, 0);
        LOAD(add_ok); lit_frame(f); snprintf(t, sizeof t, "a step before the game's copy: onto the shadow, %s", how); expect(t, SHADE + 26, 153, 153, 26);
        LOAD(numbers); lit_frame(f); read_img(scene); memcpy(dist[1], px, sizeof px); CHECK(!memcmp(dist[0], dist[1], sizeof px), "the depth and the projection a step reads are the game's own, %s", how);
        LOAD(own); lit_frame(f); read_img(scene); CHECK(near_to(at(32, 47), 51) && near_to(at(4, 47), 255) && near_to(at(32, 38), 255), "the light's map, %s: shade %d, sun %d, plate %d; expected 51, 255, 255", how, at(32, 47), at(4, 47), at(32, 38));
        CHECK(near_to(px[4 * (47 * N + 32) + 1], 255) && near_to(px[4 * (47 * N + 32) + 2], 0), "the sun's way (down), inside the map: %d %d", px[4 * (47 * N + 32) + 1], px[4 * (47 * N + 32) + 2]);
    }
    load("# none\n"); lit_frame(TWO); expect("the plate in a second submit casts on the first one's floor", SHADE, 128, 128, 0); LOAD(add_ok); lit_frame(TWO); expect("two submits, a step", SHADE + 26, 153, 153, 26);
    // Steps inside the world: one that touches the picture brings the light forward, one that reads only the depth does not
    LOAD("watch dist depth $W crop draw\nstep a after $W fx.metal same in dist\ndraw more before $V fx.metal more onto target in a\n"); lit_frame(TWICE); expect("a step inside the world: onto the shadow", SHADE + 26, 153, 153, 26);
    LOAD("watch dist depth $W crop draw\nstep a before $V fx.metal same in target\nwatch scene tex $P 1.0\ndraw copy before $P fx.metal copy onto scene in a\n"); lit_frame(TWICE); expect("a step inside the world reads the shadow", SHADE, 128, 128, 0);
    LOAD("watch dist depth $W crop draw\nstep a after $W fx.metal same in dist\n"); lit_frame(0); expect("a step after the floor that reads its depth: the plate still casts", SHADE, 128, 128, 0); lit_frame(TWO); expect("the same at the first submit's end", SHADE, 128, 128, 0);
    // The game does not keep its depth: where its pass ends, the light has it kept, and only the world's
    { rs_t s = {0}; s.rpd = [MTLRenderPassDescriptor renderPassDescriptor]; s.rpd.depthAttachment.texture = g_lf.depth; s.st_d = MTLStoreActionDontCare; light_pass_end(&s); CHECK(s.st_d == MTLStoreActionDontCare, "lit: the depth goes as the game says");
      g_lf.open = 1; g_lf.lit = 0; g_lf.frame = g_frames; light_pass_end(&s); CHECK(s.st_d == MTLStoreActionStore, "not lit yet: the depth is kept"); g_lf.open = 0; }
    // Paused, and off again: the first picture, byte for byte
    load("# none\n"); light("off=1"); lit_frame(BLOB); expect("paused", 128, 128, 26, 0); light("0"); lit_pipes();
    for (int d = 0; d < 2; d++) { lit_frame(d ? DYN : 0); read_img(last); CHECK(!memcmp(off[d], px, sizeof px), "off again is the picture there was before"); }
    unlink(list); unlink(metal); rmdir(dir);
    printf("t_vk_light: %s (%d/%d checks)\n", fails ? "FAILED" : "ok", checks - fails, checks); return fails != 0;
} }
