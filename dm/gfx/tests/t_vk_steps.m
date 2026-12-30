// DM_NVN_STEPS in a Vulkan game's frame (../vk/vk_steps.inc): a small game (a world drawn with a projection matrix in its push constants, a pass that reads the picture) gets passes of a recipe's own,
// and the pixels are read back. Watches on textures, depth, uniform blocks and push constants; kernels and draws before and after a shader; the frame before; render passes and dynamic rendering,
// several samples, a world in a corner of its buffer with its depth turned round; a depth buffer the game does not keep; the pass dump, which finds the shaders and the camera.
#include "../vk/hle_vk.m"
#include <unistd.h>
int dm_guest_as_contains(uintptr_t address) { (void)address; return 0; }
void *front_metal_layer(void) { return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
module_t *g_mod; int g_nmod;
void svc_thread_dump(void) {}
uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
void dm_vi_layer_crop(int c[4]) { c[0] = c[1] = c[2] = c[3] = 0; }
int dm_opmode(void) { return 1; }
static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

#ifndef T_SIZE
#define T_SIZE 8
#endif
enum { N = T_SIZE };   // every image is N x N. t_vk_light.m includes this file for what is above main, with larger ones
static VkDevice dev; static VkCommandPool pool; static VkDeviceMemory mem; static VkDeviceSize mem_top;
static VkBuffer new_buf(VkDeviceSize size) {
    VkBufferCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
    VkBuffer b; h_vkCreateBuffer(dev, &ci, NULL, &b); h_vkBindBufferMemory(dev, b, mem, mem_top); mem_top += (size + 255) & ~(VkDeviceSize)255; return b;
}
static uint8_t *bytes(VkBuffer b) { return (uint8_t *)mem_buf(b->mem).contents + b->off; }
static VkImage new_img(VkFormat fmt, int samples) {
    int ds = fmt_has_depth(fmt_of(fmt));
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt, .extent = {N, N, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = (VkSampleCountFlagBits)samples,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | (ds ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)};
    VkImage im = NULL; h_vkCreateImage(dev, &ci, NULL, &im); if (!im || !im->tex) abort(); return im;
}
static VkImageView new_view(VkImage im, VkFormat fmt, VkImageViewType type) {
    VkImageViewCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im, .viewType = type, .format = fmt, .subresourceRange = {fmt_has_depth(fmt_of(fmt)) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v; h_vkCreateImageView(dev, &ci, NULL, &v); return v;
}
static VkCommandBuffer new_cb(void) {
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb; h_vkAllocateCommandBuffers(dev, &ai, &cb); VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; h_vkBeginCommandBuffer(cb, &bi); return cb;
}
static void submit(VkCommandBuffer cb, int wait) {
    h_vkEndCommandBuffer(cb); VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    h_vkQueueSubmit(&g_queue, 1, &si, VK_NULL_HANDLE); if (wait) h_vkQueueWaitIdle(&g_queue);
}
static VkBuffer g_read; static uint8_t px[N * N * 4];
static void read_img(VkImage im) {
    VkCommandBuffer cb = new_cb(); VkBufferImageCopy r = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {N, N, 1}};
    h_vkCmdCopyImageToBuffer(cb, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_read, 1, &r); submit(cb, 1); memcpy(px, bytes(g_read), sizeof px);
}
// The one value of channel c in the rectangle, or -1
static int value_in(VkImage im, int c, int x0, int y0, int x1, int y1) {
    read_img(im); int v = px[4 * (y0 * N + x0) + c]; for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) if (abs(px[4 * (y * N + x) + c] - v) > 1) return -1; return v;
}
static int value(VkImage im) { return value_in(im, 0, 0, 0, N, N); }
static int near_to(int a, int b) { return a >= 0 && abs(a - b) <= 2; }
static void write_file(const char *path, const char *text) { FILE *f = fopen(path, "w"); if (!f) abort(); fputs(text, f); fclose(f); }

// ---------- The game: its shaders come from the table by the hash of their SPIR-V, as a game's do ----------
enum { VS_WORLD, FS_WORLD, VS_FULL, FS_POST, FS_NONE, FS_COPY_MS, NSH };
static char key[NSH][17]; static VkShaderModule mod[NSH];
static const char *const body[NSH] = {
    // push constants as Hagi's: something first, the projection's rows from byte 48; 112..: how far the triangle is
    "vertex float4 vk_%s(uint i [[vertex_id]], constant float4* c [[buffer(9)]]) { float z = -c[0].x; float2 p = float2(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0);\n"
    "  float4 v = float4(p * -z, z, 1.0); return float4(v.xy, dot(c[5], v), dot(c[6], v)); }\n",
    "fragment float4 vk_%s(float4 p [[position]], constant float4* u [[buffer(1)]], texture2d<float> t [[texture(0)]]) { return t.read(uint2(p.xy)) * u[1].x; }\n",
    "vertex float4 vk_%s(uint i [[vertex_id]]) { return float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
    "fragment float4 vk_%s(float4 p [[position]], texture2d<float> t [[texture(0)]]) { return t.read(uint2(p.xy)); }\n",
    "fragment float4 vk_%s(float4 p [[position]]) { if (p.x > -1.0) discard_fragment(); return float4(1.0); }\n",
    "fragment float4 vk_%s(float4 p [[position]]) { return float4(0.25); }\n"};
static void make_shaders(const char *const *body, shres *world_vs, int nvs) {
    static shres world_fs[] = {{'u', 0, 1, 1, 1, 0}, {'c', 1, 0, 1, 0, 0}}, post_fs[] = {{'c', 1, 0, 1, 0, 0}};
    static shinfo table[NSH]; uint32_t code[NSH][6]; char src[8192]; size_t n = (size_t)snprintf(src, sizeof src, "#include <metal_stdlib>\nusing namespace metal;\n");
    for (int i = 0; i < NSH; i++) {
        memcpy(code[i], (uint32_t[]){0x07230203, 0x10000, 0, 1, 0, (uint32_t)i}, sizeof code[i]); uint8_t h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(code[i], sizeof code[i], h);
        for (int k = 0; k < 8; k++) snprintf(key[i] + 2 * k, 3, "%02x", h[k]);
        n += (size_t)snprintf(src + n, sizeof src - n, body[i], key[i]);
        shinfo *s = &table[i]; strcpy(s->key, key[i]); s->frag = i != VS_WORLD && i != VS_FULL;
        s->res = i == VS_WORLD ? world_vs : i == FS_WORLD ? world_fs : post_fs; s->nres = i == VS_WORLD ? nvs : i == FS_WORLD ? 2 : i == FS_POST ? 1 : 0;
    }
    NSError *e = nil; g_lib = [g_dev newLibraryWithSource:@(src) options:nil error:&e]; if (!g_lib) { fprintf(stderr, "%s\n", e.localizedDescription.UTF8String); abort(); }
    qsort(table, NSH, sizeof *table, sh_cmp); g_sh = table; g_nsh = NSH;
    for (int i = 0; i < NSH; i++) {
        VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof code[i], .pCode = code[i]}; h_vkCreateShaderModule(dev, &ci, NULL, &mod[i]);
        CHECK(mod[i] && !strcmp(mod[i]->key, key[i]) && mod[i]->fn, "module %d is found by the hash of its SPIR-V", i);
    }
}
static shres push_vs[] = {{'p', 0, 9, 1, 0, 0}};
static VkDescriptorSetLayout set0, set1; static VkPipelineLayout layout; static VkDescriptorPool dpool;
static void make_layouts(void) {
    VkDescriptorSetLayoutBinding b0 = {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}, b1 = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo c0 = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b0}, c1 = c0; c1.pBindings = &b1;
    h_vkCreateDescriptorSetLayout(dev, &c0, NULL, &set0); h_vkCreateDescriptorSetLayout(dev, &c1, NULL, &set1);
    VkDescriptorSetLayout sets[] = {set0, set1}; VkPushConstantRange pc = {VK_SHADER_STAGE_VERTEX_BIT, 0, 112};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc}; h_vkCreatePipelineLayout(dev, &li, NULL, &layout);
    VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 16}; h_vkCreateDescriptorPool(dev, &pi, NULL, &dpool);
}
static VkDescriptorSet new_set(VkDescriptorSetLayout l) {
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &l}; VkDescriptorSet s; h_vkAllocateDescriptorSets(dev, &ai, &s); return s;
}
static VkSampler smp;
static VkDescriptorSet tex_set(VkImageView v) {
    VkDescriptorSet s = new_set(set1); VkDescriptorImageInfo ii = {smp, v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii}; h_vkUpdateDescriptorSets(dev, 1, &w, 0, NULL); return s;
}
#define RGBA VK_FORMAT_R8G8B8A8_UNORM
#define DEPTH VK_FORMAT_D32_SFLOAT
// A pass: colour (cleared to black, or loaded: 1), depth when `ds` (the same; kept by the game only with 2), resolved when `samples` > 1
static VkRenderPass make_pass(int ds, int samples, int load) {
    VkAttachmentDescription a[3] = {{.format = RGBA, .samples = (VkSampleCountFlagBits)samples, .loadOp = load & 1 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = samples > 1 ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE},
        {.format = DEPTH, .samples = (VkSampleCountFlagBits)samples, .loadOp = load & 1 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = load & 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE}, {.format = RGBA, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE}};
    VkAttachmentReference c = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, d = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL}, r = {2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &c, .pDepthStencilAttachment = ds ? &d : NULL, .pResolveAttachments = samples > 1 ? &r : NULL};
    VkRenderPassCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = samples > 1 ? 3 : ds ? 2 : 1, .pAttachments = a, .subpassCount = 1, .pSubpasses = &sp}; VkRenderPass p; h_vkCreateRenderPass(dev, &ci, NULL, &p); return p;
}
static VkFramebuffer make_fb(VkRenderPass rp, uint32_t n, const VkImageView *v) {
    VkFramebufferCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = n, .pAttachments = v, .width = N, .height = N, .layers = 1}; VkFramebuffer f; h_vkCreateFramebuffer(dev, &ci, NULL, &f); return f;
}
static VkPipeline make_pipe(VkRenderPass rp, int vs, int fs, int samples, int ds) {   // rp NULL: for dynamic rendering
    VkPipelineShaderStageCreateInfo st[2] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = mod[vs], .pName = "main"}, {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = mod[fs], .pName = "main"}};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)samples};
    VkPipelineDepthStencilStateCreateInfo dd = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = ds, .depthWriteEnable = ds, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = 0xF}; VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkFormat cf = RGBA; VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &cf, .depthAttachmentFormat = ds ? DEPTH : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = rp ? NULL : &ri, .stageCount = 2, .pStages = st, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pDepthStencilState = &dd, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = layout, .renderPass = rp};
    VkPipeline p; h_vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p); if (!p || !p->pso) abort();
    CHECK(!strcmp(p->fkey, key[fs]) && !strcmp(p->vkey, key[vs]), "a pipeline knows its shaders' keys"); return p;
}

// ---------- A frame ----------
static VkImage src, scene, depth, last, scene_ms, depth_ms; static VkImageView v_src, v_scene, v_depth, v_last, v_scene_ms, v_depth_ms, v_scene_array;
static VkDescriptorSet s_ub, s_src, s_scene; static VkBuffer ub;
enum { DYN = 1, MS = 2, NO_WORLD = 4, CORNER = 8, NO_POST = 16, TWICE = 32, NONE_BETWEEN = 64, ARRAY = 128 };
static VkRenderPass rp_world, rp_ms, rp_post; static VkFramebuffer fb_world, fb_ms, fb_post; static VkPipeline p_world, p_none, p_ms, p_none_ms, p_post, p_world_dyn, p_post_dyn; static VkDescriptorSet s_scene_array;
static float g_dist = 2;   // how far the world is; its projection has near 1, far 10, x 1.5, y -2
static const float PROJ[16] = {1.5f, 0, 0, 0, 0, -2, 0, 0, 0, 0, 1 / 9.f, 10 / 9.f, 0, 0, -1, 0};   // depth 1 near, 0 far, as Hagi's
static float world_z(void) { return (-PROJ[10] * g_dist + PROJ[11]) / g_dist; }
static VkQueryPool g_query;
static void begin(VkCommandBuffer cb, int post, int f) {
    VkRect2D all = {{0, 0}, {N, N}}; VkClearValue cl[3] = {{.color = {{0, 0, 0, 1}}}, {.depthStencil = {1, 0}}, {.color = {{0, 0, 0, 0}}}};
    if (f & DYN) {
        VkRenderingAttachmentInfo c = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = post ? v_last : v_scene, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = cl[0]},
            d = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v_depth, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .clearValue = cl[1]};
        VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = all, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &c, .pDepthAttachment = post ? NULL : &d}; h_vkCmdBeginRendering(cb, &ri);
    } else {
        VkRenderPassBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = post ? rp_post : f & MS ? rp_ms : rp_world, .framebuffer = post ? fb_post : f & MS ? fb_ms : fb_world, .renderArea = all, .clearValueCount = 3, .pClearValues = cl};
        h_vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    }
}
static void frame(int f, int wait) {
    VkCommandBuffer cb = new_cb(); VkViewport full = {0, 0, N, N, 0, 1}, corner = {0, 0, N, N / 2, 1, 0}; VkRect2D sc = {{0, 0}, {N, N}}; uint32_t dyn = 256; float pc[28] = {g_dist}; memcpy(pc + 12, PROJ, sizeof PROJ);
    if (g_query) { h_vkCmdResetQueryPool(cb, g_query, 0, 1); h_vkCmdBeginQuery(cb, g_query, 0, VK_QUERY_CONTROL_PRECISE_BIT); }
    h_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &s_ub, 1, &dyn); h_vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc); h_vkCmdSetScissor(cb, 0, 1, &sc);
    if (!(f & NO_WORLD)) {
        h_vkCmdSetViewport(cb, 0, 1, f & CORNER ? &corner : &full); if (f & CORNER) { sc.extent.height = N / 2; h_vkCmdSetScissor(cb, 0, 1, &sc); sc.extent.height = N; }
        h_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &s_src, 0, NULL); begin(cb, 0, f);
        h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, f & DYN ? p_world_dyn : f & MS ? p_ms : p_world); h_vkCmdDraw(cb, 3, 1, 0, 0);
        if (f & TWICE) { h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, f & MS ? p_none_ms : p_none); h_vkCmdDraw(cb, 3, 1, 0, 0); }
        h_vkCmdEndRenderPass(cb); if (f & CORNER) { h_vkCmdSetScissor(cb, 0, 1, &sc); }
    }
    h_vkCmdSetViewport(cb, 0, 1, &full);
    if (!(f & NO_POST)) {
        h_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, f & ARRAY ? &s_scene_array : &s_scene, 0, NULL); begin(cb, 1, f & DYN);
        h_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, f & DYN ? p_post_dyn : p_post); h_vkCmdDraw(cb, 3, 1, 0, 0); h_vkCmdDraw(cb, 3, 1, 0, 0); h_vkCmdEndRenderPass(cb);
    } else { VkImageCopy r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {N, N, 1}}; h_vkCmdCopyImage(cb, scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, last, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r); }
    if (g_query) h_vkCmdEndQuery(cb, g_query, 0);
    submit(cb, wait); g_frames++; vpd_frame();
}
static char dir[] = "/tmp/dm_t_vk_steps_XXXXXX", list[256], metal[256];
static int load(const char *text) {   // W, P, V: the fragment shaders of the world and the last pass, the world's second one
    char out[4096]; size_t n = 0; for (const char *c = text; *c && n + 20 < sizeof out; c++) { const char *k = *c == '$' ? c[1] == 'W' ? key[FS_WORLD] : c[1] == 'P' ? key[FS_POST] : key[FS_NONE] : NULL; if (k) { memcpy(out + n, k, 16); n += 16; c++; } else out[n++] = *c; }
    out[n] = 0; write_file(list, out); if (g_nst_on < 0) return 1; pthread_mutex_lock(&g_qmu); int ok = nst_load(); pthread_mutex_unlock(&g_qmu); return ok;
}
#define SEE(im, want, ...) do { int v_ = value(im); CHECK(near_to(v_, want), __VA_ARGS__); if (!near_to(v_, want)) fprintf(stderr, "  %d, expected %d\n", v_, want); } while (0)

int main(void) { @autoreleasepool {
    dev = &g_device; dev_init(); if (!mkdtemp(dir)) return 1; snprintf(list, sizeof list, "%s/steps.txt", dir); snprintf(metal, sizeof metal, "%s/fx.metal", dir);
    write_file(metal, "#include <metal_stdlib>\nusing namespace metal;\nstruct P { float4 out_size, in_size; uint frame, prev_ok; float time; uint pad; };\n"
        "kernel void half_of(texture2d<float, access::write> o [[texture(0)]], texture2d<float> a [[texture(1)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
        "{ if (any(q >= uint2(p.out_size.xy))) return; o.write(a.read(q * 2) * 0.5, q); }\n"
        "kernel void count(texture2d<float, access::write> o [[texture(0)]], texture2d<float> a [[texture(1)]], texture2d<float> before [[texture(2)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
        "{ if (any(q >= uint2(p.out_size.xy))) return; o.write(p.prev_ok ? before.read(q) + 0.1 : float4(0.1), q); }\n"
        "kernel void same(texture2d<float, access::write> o [[texture(0)]], texture2d<float> a [[texture(1)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
        "{ if (any(q >= uint2(p.out_size.xy))) return; o.write(a.read(q), q); }\n"
        "fragment float4 add(float4 c [[position]], texture2d<float> h [[texture(0)]], texture2d<float> n [[texture(1)]]) { return float4(h.read(uint2(c.xy) / 2).rgb + n.read(uint2(c.xy) / 2).rgb, 0.5); }\n"
        "fragment float4 times(float4 c [[position]], texture2d<float> h [[texture(0)]]) { return h.read(uint2(c.xy) / 2); }\n"
        "fragment float4 show(float4 c [[position]], texture2d<float> h [[texture(0)]]) { return float4(h.sample(sampler(coord::normalized), c.xy / 8.0).xxx, 0.0); }\n"
        "fragment float4 sized(float4 c [[position]], texture2d<float> h [[texture(0)]], constant P& p [[buffer(0)]]) { return float4(p.out_size.y / 16.0, p.in_size.y / 16.0, c.y / 16.0, 0.0); }\n"
        "fragment float4 plus(float4 c [[position]], texture2d<float> h [[texture(0)]]) { return float4(h.read(uint2(0)).rgb, 1.0); }\n"
        // the distance from the depth and the projection the game has pushed: 2 of 10 is 51
        "fragment float4 far(float4 c [[position]], texture2d<float> d [[texture(0)]], constant P& p [[buffer(0)]], constant float4* m [[buffer(1)]], constant float4* u [[buffer(2)]])\n"
        "{ float z = d.sample(sampler(coord::normalized), c.xy * p.out_size.zw).x; return float4(m[2].w / (z + m[2].z) / 10.0, u[0].x, -m[1].y / 4.0, 0.0); }\n");
    setenv("DM_NVN_STEPS", list, 1);
    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; h_vkCreateCommandPool(dev, &cpi, NULL, &pool);
    VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 1 << 20}; h_vkAllocateMemory(dev, &mi, NULL, &mem); g_read = new_buf(N * N * 4); ub = new_buf(1024);
    float *u = (float *)(bytes(ub) + 256); u[0] = 0.75f; u[4] = 1;   // the block is read from its dynamic offset
    make_shaders(body, push_vs, 1); make_layouts(); VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; h_vkCreateSampler(dev, &si, NULL, &smp);
    src = new_img(RGBA, 1); scene = new_img(RGBA, 1); last = new_img(RGBA, 1); depth = new_img(DEPTH, 1); scene_ms = new_img(RGBA, 4); depth_ms = new_img(DEPTH, 4);
    v_src = new_view(src, RGBA, VK_IMAGE_VIEW_TYPE_2D); v_scene = new_view(scene, RGBA, VK_IMAGE_VIEW_TYPE_2D); v_last = new_view(last, RGBA, VK_IMAGE_VIEW_TYPE_2D); v_depth = new_view(depth, DEPTH, VK_IMAGE_VIEW_TYPE_2D);
    v_scene_ms = new_view(scene_ms, RGBA, VK_IMAGE_VIEW_TYPE_2D); v_depth_ms = new_view(depth_ms, DEPTH, VK_IMAGE_VIEW_TYPE_2D);
    { VkCommandBuffer cb = new_cb(); VkClearColorValue c = {{100 / 255.f, 100 / 255.f, 100 / 255.f, 1}}; VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; h_vkCmdClearColorImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &r); submit(cb, 1); }
    s_ub = new_set(set0); { VkDescriptorBufferInfo bi = {ub, 0, 64}; VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_ub, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &bi}; h_vkUpdateDescriptorSets(dev, 1, &w, 0, NULL); }
    s_src = tex_set(v_src); s_scene = tex_set(v_scene);
    rp_world = make_pass(1, 1, 0); rp_ms = make_pass(1, 4, 0); rp_post = make_pass(0, 1, 0); fb_world = make_fb(rp_world, 2, (VkImageView[]){v_scene, v_depth}); fb_ms = make_fb(rp_ms, 3, (VkImageView[]){v_scene_ms, v_depth_ms, v_scene}); fb_post = make_fb(rp_post, 1, &v_last);
    p_world = make_pipe(rp_world, VS_WORLD, FS_WORLD, 1, 1); p_none = make_pipe(rp_world, VS_FULL, FS_NONE, 1, 1); p_ms = make_pipe(rp_ms, VS_WORLD, FS_WORLD, 4, 1); p_none_ms = make_pipe(rp_ms, VS_FULL, FS_NONE, 4, 1); p_post = make_pipe(rp_post, VS_FULL, FS_POST, 1, 0);
    p_world_dyn = make_pipe(NULL, VS_WORLD, FS_WORLD, 1, 1); p_post_dyn = make_pipe(NULL, VS_FULL, FS_POST, 1, 0);

    // Kernels, a draw onto the scene, the frame before: scene * 0.5 + src * 0.5 + 0.1 per frame in a row
    static const char *good = "# a comment\nwatch src tex aaaaaaaaaaaaaaaa,$W 1.0\nwatch scene tex $P 1.0\nstep half before $P fx.metal half_of size 2 in src\nstep count before $P fx.metal count size 2 fmt rgba16f in src prev:count\n"
        "draw add before $P fx.metal add onto scene in half count\n";
    load(good); g_frames = 4;
    for (int d = 0; d < 2; d++) {   // render passes, then dynamic rendering
        int k = d ? DYN : 0; const char *how = d ? "dynamic rendering" : "render passes"; if (d) { load(good); g_frames += 10; }
        frame(k, 1); SEE(scene, 126, "first frame, %s", how); SEE(last, 126, "the game's next pass reads the changed picture, %s", how);
        frame(k, 1); SEE(scene, 151, "second frame reads the count of the first, %s", how);
        frame(k | NO_WORLD, 1); SEE(scene, 151, "a frame without the watched draw is left alone, %s", how);
        frame(k, 1); SEE(scene, 126, "the count starts again after a frame left out, %s", how);
    }
    // Frames on their way at once, and the file read again under them
    for (int i = 0; i < 36; i++) { if (i % 8 == 0) { CHECK(load(good), "reload %d", i); } frame(0, 0); } h_vkQueueWaitIdle(&g_queue); SEE(scene, 202, "36 frames in a row, the last four since the file was read again");
    // What is wrong in a file turns all of it off
    static const char *bad[] = {"watch s tex $W 2\n", "watch s tex $W 8.0\n", "watch s tex $W 1.0x\n", "watch s tex $W 1.0.0.0\n", "watch s tex $W push\n", "watch s cb $W 0.1 4 16\n", "watch s tex $W 1.0 crop\n", "watch s tex $W 1.0 crop there\n",
        "crop there\nwatch s tex $W 1.0\n", "watch b cb $W 0.1 0 16\nwatch s tex $W 1.0 crop b\n", "watch s tex $W 1.0\nstep x before $P fx.metal half_of in prev:y\n"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!load(bad[i]) && !g_nst_ns && !g_nst_nw, "bad file %zu is refused", i);
    frame(0, 1); SEE(scene, 100, "no steps: the game's own picture");

    // The distance from the depth buffer, which the game does not keep, with the projection from the push constants and a number from a block behind a dynamic offset
#define EYES "watch dist depth $W\nwatch cam cbv $W push 48 64\nwatch num cb $W 0.1 0 16\nwatch scene tex $P 1.0\n"
    for (int k = 0; k <= DYN; k += DYN) for (int far = 2; far < 8; far += 3) {
        g_dist = (float)far; CHECK(load(EYES "draw far before $P fx.metal far onto scene in dist cam num\n"), "a file with depth and blocks loads"); frame(k, 1);
        SEE(scene, (int)lround(far * 25.5), "the distance %d from the depth%s", far, k ? ", dynamic rendering" : ""); CHECK(near_to(px[1], 191) && near_to(px[2], 128), "the block's number and the projection: %d %d", px[1], px[2]);
    }
    // The world in the upper half of its buffer, its depth turned round (minDepth 1, maxDepth 0)
    g_dist = 5; CHECK(load("watch dist depth $W crop draw\nwatch cam cbv $W push 48 64\nwatch num cb $W 0.1 0 16\nwatch scene tex $P 1.0 crop dist\ndraw far before $P fx.metal far onto scene in dist cam num\n"), "a file with crop loads"); frame(CORNER, 1);
    { int in = value_in(scene, 0, 0, 0, N, N / 2), out = value_in(scene, 0, 0, N / 2, N, N); CHECK(near_to(in, 128), "the distance in the corner drawn to: %d, expected 128", in); CHECK(near_to(out, 0), "nothing outside it: %d", out); }
    g_dist = 2; frame(CORNER, 1); { int in = value_in(scene, 0, 0, 0, N, N / 2); CHECK(near_to(in, 51), "the next frame's own depth, not the copy of the last: %d, expected 51", in); } g_dist = 5;
    CHECK(load("watch dist depth $W crop draw\nwatch src tex $W 1.0\nwatch scene tex $P 1.0 crop dist\nstep a before $P fx.metal same in scene\nstep half before $P fx.metal half_of size 2 in src\ndraw times before $P fx.metal times onto scene mix mul in half\n"
        "step b before $P fx.metal same in scene\ndraw plus before $P fx.metal plus onto scene in b\n"), "a part read again after a draw onto it"); frame(CORNER, 1);
    { int in = value_in(scene, 0, 0, 0, N, N / 2); CHECK(near_to(in, 40), "it has what the draw left: %d, expected 40", in); }   // 100 x 50 / 255 is 20, and 20 more
    CHECK(load("watch dist depth $W crop draw\nwatch scene tex $P 1.0 crop dist\nstep small before $P fx.metal same in scene\ndraw sized before $P fx.metal sized onto scene in small\n"), "sizes"); frame(CORNER, 1);
    { int in = value_in(scene, 0, 0, 0, N, N / 2); CHECK(near_to(in, 64), "the size a draw is told is the part's: %d, expected 64", in); in = value_in(scene, 1, 0, 0, N, N / 2); CHECK(near_to(in, 64), "and its input's: %d", in); }
    CHECK(load("watch dist depth $W crop draw\ncrop draw\nstep small after $W fx.metal same in target\ndraw sized after $W fx.metal sized onto target in small\n"), "crop for target"); frame(CORNER, 1);
    { int in = value_in(scene, 0, 0, 0, N, N / 2), out = value_in(scene, 0, 0, N / 2, N, N); CHECK(near_to(in, 64) && near_to(out, 0), "the part of `target`: %d and %d outside", in, out); }
    g_dist = 2;

    // `after`: before the next draw of the same pass, and where the pass ends when a copy comes next
    CHECK(load("watch src tex $W 1.0\nstep half after $W fx.metal half_of size 2 in src\ndraw times after $W fx.metal times onto target mix mul in half\n"), "a file with after loads");
    frame(TWICE, 1); SEE(scene, 20, "after, in the middle of a pass"); frame(NO_POST, 1); SEE(last, 20, "after, at the pass's end: the copy that follows has it"); frame(DYN | NO_POST, 1); SEE(last, 20, "after, dynamic rendering");
    // `before` in the middle of the pass that draws the picture: what was drawn is kept, and the pass goes on
    CHECK(load("watch src tex $W 1.0\nstep half before $V fx.metal half_of size 2 in target\ndraw times before $V fx.metal times onto target mix mul in half\n"), "a file with target loads"); frame(TWICE, 1); SEE(scene, 20, "before, onto what the pass has drawn"); SEE(last, 20, "and the next pass reads it");

    // Four samples: a step reads them resolved and draws to all of them, and the pass's own resolve has the result
    frame(MS | TWICE, 1); SEE(scene, 20, "four samples: before"); CHECK(load("watch src tex $W 1.0\nstep half after $W fx.metal half_of size 2 in target\ndraw times after $W fx.metal times onto target mix mul in half\n"), "after with target");
    frame(MS | TWICE, 1); SEE(scene, 20, "four samples: after, in the pass"); frame(MS, 1); SEE(scene, 20, "four samples: after, at its end");
    g_dist = 5; CHECK(load(EYES "draw far before $P fx.metal far onto scene in dist cam num\n"), "depth again"); frame(MS, 1); SEE(scene, 128, "the distance from a depth buffer of four samples, which the game does not keep"); g_dist = 2;

    // Rules: a step at rest splits no pass
    CHECK(load("watch num cb $W 0.1 0 16\nwatch src tex $W 1.0\nstep half before $V fx.metal half_of size 2 idle num:0<=0 in src\ndraw times before $V fx.metal times onto target mix mul in half\n"), "a file with idle loads");
    uint64_t n = g_n_resume; frame(TWICE, 1); SEE(scene, 20, "a rule that does not hold"); CHECK(g_n_resume == n + 1, "the pass went on once"); u[0] = 0; n = g_n_resume; frame(TWICE, 1); SEE(scene, 100, "a rule that holds"); CHECK(g_n_resume == n, "and the pass was not split"); u[0] = 0.75f;
    // An occlusion query over passes that steps split counts every piece: 64 of the world, none of the discarding draw, 2 x 64 of the last pass
    VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = 1}; h_vkCreateQueryPool(dev, &qi, NULL, &g_query);
    CHECK(load("watch src tex $W 1.0\nwatch scene tex $P 1.0\nstep half before $V fx.metal half_of size 2 in src\ndraw times before $V fx.metal times onto target mix mul in half\ndraw plus before $P fx.metal plus onto scene in src\n"), "steps under a query"); frame(TWICE, 1);
    uint64_t got = 0; h_vkGetQueryPoolResults(dev, g_query, 0, 1, sizeof got, &got, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT); CHECK(got == 192, "the query counts the game's own pixels: %llu, expected 192", (unsigned long long)got); g_query = NULL;
    // A view of one array layer, with its channels turned round, is drawn to as the plain texture under it
    { VkImageViewCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = scene, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = RGBA, .components = {VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_A}, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
      h_vkCreateImageView(dev, &ci, NULL, &v_scene_array); s_scene_array = tex_set(v_scene_array); }
    CHECK(load("watch src tex $W 1.0\nwatch scene tex $P 1.0\nstep half before $P fx.metal half_of size 2 in src\ndraw times before $P fx.metal times onto scene mix mul in half\n"), "a turned view"); frame(ARRAY, 1); SEE(scene, 20, "onto a view with turned channels");

    // The pass dump names the shaders, the slots and the camera
    load("# none\n"); char dump[256]; snprintf(dump, sizeof dump, "%s/dump.txt", dir); fflush(stderr); int keep_err = dup(2); FILE *df = freopen(dump, "w", stderr); if (!df) return 1;
    atomic_store(&g_passdump_ask, 1); vpd_frame(); frame(TWICE, 1); frame(0, 1); fflush(stderr); dup2(keep_err, 2); close(keep_err);
    { static char t[1 << 16]; FILE *f = fopen(dump, "r"); size_t k = f ? fread(t, 1, sizeof t - 1, f) : 0; if (f) fclose(f); t[k] = 0; char w[200]; int p = 0; for (const char *c = t; (c = strstr(c, "] F")); c++) if (strstr(c, " P ") && strstr(c, " P ") < strchr(c, '\n')) p++;
      CHECK(p == 2, "the passes of the one frame asked for: %d, expected 2", p);
      snprintf(w, sizeof w, "fs %s vs %s, 3 vertices x1, depth test 1 write 1, opaque", key[FS_WORLD], key[VS_WORLD]); CHECK(strstr(t, w), "the world's draw");
      CHECK(strstr(t, "vs cb push: a perspective projection from byte 48\n"), "the camera is found in the push constants"); CHECK(strstr(t, "fs cb 0.1, 64 bytes"), "a block, by the slot a watch names"); CHECK(strstr(t, "fs tex 1.0 "), "a texture, by its slot");
      if (fails) fputs(t, stderr); }
    unlink(dump); unlink(list); unlink(metal); rmdir(dir);
    printf("t_vk_steps: %s (%d/%d checks)\n", fails ? "FAILED" : "ok", checks - fails, checks); return fails != 0;
} }
