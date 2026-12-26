/* RACACIT_HEAP_BIND (rsx_vulkan_backend.c): the draw path against a stand-in driver.
 * The stand-in keeps the state a command buffer has (pipeline, set, vertex and index buffer) and at every draw
 * fetches what the GPU would: each index, each vertex, the constants. They must be the bytes the caller gave.
 * Draws of every kind (cached with indices, cached with the draw's own 32- or 16-bit ones, uncached; with and
 * without indices), all vertex sizes, batches that fill up, blocks freed and used again, binds by other code.
 *   test_heap_bind [draws] [seed]      (RACACIT_HEAP_BIND=0: the old way; prints the driver calls a draw) */
#define _SC_NPROCESSORS_ONLN 0
static long sysconf(int n) { (void)n; return 4; }
#ifndef BACKEND
#define BACKEND "../../tools/ps3recomp/libs/video/rsx_vulkan_backend.c"
#endif
#include BACKEND

static uint64_t t_seed;
static u32 rnd(void) { t_seed ^= t_seed << 13; t_seed ^= t_seed >> 7; t_seed ^= t_seed << 17; return (u32)(t_seed >> 16); }
static u32 rn(u32 n) { return rnd() % n; }
static long s_fail, s_draw_no;
#define BAD(...) do { if (s_fail++ < 10) { fprintf(stderr, "draw %ld: ", s_draw_no); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* ---- the stand-in driver */
typedef struct { u8* p; VkDeviceSize size; } fbuf;
static struct { VkPipeline pipe; VkDescriptorSet set; u32 uvo, upo; const fbuf* vb; VkDeviceSize vo; const fbuf* ib; VkDeviceSize io; VkIndexType it; int pass, cull; } S;
static unsigned long n_call[8];   /* pipeline, set, vertex buffer, index buffer, draw, other, submits */
static const char* const k_call[7] = { "pipeline", "set", "vertices", "indices", "draw", "state", "submit" };
/* what this draw must fetch */
static struct { const u8* v; u32 vcount, stride; const u32* idx; u32 n; int vofs; VkPipeline pipe; int seen; } X;
static const u8* s_vs; static const u8* s_ps; static u32 s_vsb, s_psb; static const vk_eng_pipe* s_xp;

static void check_draw(int indexed, u32 count, u32 first, int32_t base)
{
    n_call[4]++; X.seen++;
    if (!S.pass) BAD("outside a pass");
    if (S.pipe != X.pipe) BAD("wrong pipeline");
    if (!S.cull) BAD("cull mode not set after a new command buffer");
    if (indexed != (X.idx != NULL) || count != X.n) { BAD("%s draw of %u, not %s of %u", indexed ? "indexed" : "plain", count, X.idx ? "indexed" : "plain", X.n); return; }
    if (!S.vb || (indexed && !S.ib)) { BAD("no buffer bound"); return; }
    const u32 isz = S.it == VK_INDEX_TYPE_UINT16 ? 2 : 4;
    if (indexed && S.io % isz) BAD("index buffer offset %llu not a multiple of %u", (unsigned long long)S.io, isz);
    if (S.vo % 4 && !(X.stride % 4)) BAD("vertex buffer offset %llu", (unsigned long long)S.vo);
    for (u32 i = 0; i < count; i++) {
        long long at; u32 want;
        if (indexed) {
            const VkDeviceSize a = S.io + ((VkDeviceSize)first + i) * isz;
            if (a + isz > S.ib->size) { BAD("index %u past the buffer", i); return; }
            u32 k = 0; memcpy(&k, S.ib->p + a, isz);
            at = (long long)k + base; want = X.idx[i] + (u32)X.vofs;
        } else { at = (long long)first + i; want = i; }
        const long long b = (long long)S.vo + at * X.stride;
        if (at < 0 || b + X.stride > (long long)S.vb->size) { BAD("vertex %lld outside the buffer", at); return; }
        if (memcmp(S.vb->p + b, X.v + (size_t)want * X.stride, X.stride)) { BAD("vertex %u of %u (stride %u, base %d, first %u) is not the caller's", i, count, X.stride, base, first); return; }
    }
    const fbuf* A = (const fbuf*)s_bt.s[s_bt.cur].arena.buf;
    for (u32 c = 0; c < 512; c++) if ((s_xp->vuse[c >> 6] >> (c & 63)) & 1u)
        if (memcmp(A->p + S.uvo + c * 16u, s_vs + c * 16u, 16)) { BAD("vertex constant %u is old", c); return; }
    if (memcmp(A->p + S.uvo + 8192, s_vs + 8192, s_vsb - 8192)) BAD("the constants' tail is old");
    if (memcmp(A->p + S.upo, s_ps, s_psb)) BAD("pixel constants are old");
}
static VKAPI_ATTR void VKAPI_CALL f_BindPipeline(VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p) { n_call[0]++; S.pipe = p; }
static VKAPI_ATTR void VKAPI_CALL f_BindDescriptorSets(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t f, uint32_t n, const VkDescriptorSet* s, uint32_t dn, const uint32_t* d)
{ n_call[1]++; S.set = s[0]; S.uvo = d[0]; S.upo = d[1]; }
static VKAPI_ATTR void VKAPI_CALL f_BindVertexBuffers(VkCommandBuffer c, uint32_t f, uint32_t n, const VkBuffer* b, const VkDeviceSize* o) { n_call[2]++; S.vb = (const fbuf*)b[0]; S.vo = o[0]; }
static VKAPI_ATTR void VKAPI_CALL f_BindIndexBuffer(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t) { n_call[3]++; S.ib = (const fbuf*)b; S.io = o; S.it = t; }
static VKAPI_ATTR void VKAPI_CALL f_Draw(VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, uint32_t fi) { check_draw(0, n, f, 0); }
static VKAPI_ATTR void VKAPI_CALL f_DrawIndexed(VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, int32_t v, uint32_t fi) { check_draw(1, n, f, v); }
static VKAPI_ATTR void VKAPI_CALL f_BeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo* b, VkSubpassContents s) { S.pass = 1; }
static VKAPI_ATTR void VKAPI_CALL f_EndRenderPass(VkCommandBuffer c) { S.pass = 0; }
static VKAPI_ATTR void VKAPI_CALL f_SetViewport(VkCommandBuffer c, uint32_t f, uint32_t n, const VkViewport* v) { n_call[5]++; }
static VKAPI_ATTR void VKAPI_CALL f_SetScissor(VkCommandBuffer c, uint32_t f, uint32_t n, const VkRect2D* v) { n_call[5]++; }
static VKAPI_ATTR void VKAPI_CALL f_SetStencilReference(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t r) { n_call[5]++; }
static VKAPI_ATTR void VKAPI_CALL f_SetDepthBias(VkCommandBuffer c, float a, float b, float d) { n_call[5]++; }
static VKAPI_ATTR void VKAPI_CALL f_SetBlendConstants(VkCommandBuffer c, const float b[4]) { n_call[5]++; }
static VKAPI_ATTR void VKAPI_CALL f_SetCull(VkCommandBuffer c, VkCullModeFlags m) { n_call[5]++; S.cull = 1; }
static VKAPI_ATTR void VKAPI_CALL f_SetFront(VkCommandBuffer c, VkFrontFace m) { n_call[5]++; }
static VKAPI_ATTR void VKAPI_CALL f_Barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags d, uint32_t n, const VkMemoryBarrier* m, uint32_t bn, const VkBufferMemoryBarrier* bb, uint32_t in, const VkImageMemoryBarrier* ib) { }
static VKAPI_ATTR VkResult VKAPI_CALL f_Begin(VkCommandBuffer c, const VkCommandBufferBeginInfo* b) { memset(&S, 0, sizeof S); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_End(VkCommandBuffer c) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_ResetPool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_ResetDPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_Submit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) { n_call[6]++; memset(&S, 0, sizeof S); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_Wait(VkDevice d, uint32_t n, const VkFence* f, VkBool32 a, uint64_t t) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_ResetFences(VkDevice d, uint32_t n, const VkFence* f) { return VK_SUCCESS; }
static uintptr_t s_h = 0x1000;
static VKAPI_ATTR VkResult VKAPI_CALL f_AllocSets(VkDevice d, const VkDescriptorSetAllocateInfo* a, VkDescriptorSet* s) { *s = (VkDescriptorSet)(s_h += 16); return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL f_UpdateSets(VkDevice d, uint32_t n, const VkWriteDescriptorSet* w, uint32_t cn, const VkCopyDescriptorSet* c) { }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateFb(VkDevice d, const VkFramebufferCreateInfo* i, const VkAllocationCallbacks* a, VkFramebuffer* f) { *f = (VkFramebuffer)(s_h += 16); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateRp(VkDevice d, const VkRenderPassCreateInfo* i, const VkAllocationCallbacks* a, VkRenderPass* f) { *f = (VkRenderPass)(s_h += 16); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateSampler(VkDevice d, const VkSamplerCreateInfo* i, const VkAllocationCallbacks* a, VkSampler* f) { *f = (VkSampler)(s_h += 16); return VK_SUCCESS; }

#define MISSING(n) static void VKAPI_CALL m_##n(void) { fprintf(stderr, "driver function not stood in for: " #n "\n"); exit(3); }
VK_DEVICE_FNS(MISSING)
static void mkbuf(vk_buffer* b, VkDeviceSize size)
{
    fbuf* f = (fbuf*)calloc(1, sizeof *f); f->p = (u8*)malloc(size); f->size = size; memset(f->p, 0xCD, size);
    b->buf = (VkBuffer)f; b->mem = (VkDeviceMemory)f; b->ptr = f->p; b->size = size; b->coherent = 1;
}
#define NPIPE 40
#define NGEO 600
typedef struct { u32 h, stride, vcount, n, vi; u8* v; u32* idx; } geo;

int main(int argc, char** argv)
{
    const long draws = argc > 1 ? atol(argv[1]) : 200000;
    t_seed = 0x9E3779B97F4A7C15ull ^ (argc > 2 ? strtoull(argv[2], 0, 0) * 0x2545F4914F6CDD1Dull : 0);
    pvkCmdBindPipeline = f_BindPipeline; pvkCmdBindDescriptorSets = f_BindDescriptorSets; pvkCmdBindVertexBuffers = f_BindVertexBuffers;
    pvkCmdBindIndexBuffer = f_BindIndexBuffer; pvkCmdDraw = f_Draw; pvkCmdDrawIndexed = f_DrawIndexed; pvkCmdBeginRenderPass = f_BeginRenderPass;
    pvkCmdEndRenderPass = f_EndRenderPass; pvkCmdSetViewport = f_SetViewport; pvkCmdSetScissor = f_SetScissor; pvkCmdSetStencilReference = f_SetStencilReference;
    pvkCmdSetDepthBias = f_SetDepthBias; pvkCmdSetBlendConstants = f_SetBlendConstants; pvkCmdPipelineBarrier = f_Barrier; pvkBeginCommandBuffer = f_Begin;
    pvkEndCommandBuffer = f_End; pvkResetCommandPool = f_ResetPool; pvkResetDescriptorPool = f_ResetDPool; pvkQueueSubmit = f_Submit; pvkWaitForFences = f_Wait;
    pvkResetFences = f_ResetFences; pvkAllocateDescriptorSets = f_AllocSets; pvkUpdateDescriptorSets = f_UpdateSets; pvkCreateFramebuffer = f_CreateFb;
    pvkCreateRenderPass = f_CreateRp; pvkCreateSampler = f_CreateSampler; pvkCmdSetCullModeEXT = f_SetCull; pvkCmdSetFrontFaceEXT = f_SetFront;
#define FILL(n) if (!p##n) p##n = (PFN_##n)m_##n;
    VK_DEVICE_FNS(FILL)
    s_vk_dyn_cull = 1;
    for (u32 i = 0; i < VK_BT_SLOTS; i++) {
        vk_bt_slot* sl = &s_bt.s[i];
        sl->cmd = (VkCommandBuffer)(s_h += 16); sl->cpool = (VkCommandPool)(s_h += 16); sl->fence = (VkFence)(s_h += 16); sl->pool = (VkDescriptorPool)(s_h += 16);
        mkbuf(&sl->arena, (3u + i) << 20);      /* small: it fills up often */
    }
    s_bt.ubo_align = 64; s_bt.ready = 1; s_g.on = 1; s_g.ps_off = 16384; s_g.ubo.size = 32768;
    s_vk.dummy.view = (VkImageView)(s_h += 16); s_vk.dummy_cube.view = (VkImageView)(s_h += 16);
    mkbuf(&s_geo_heap, 8u << 20); if (vk_geo_init(8u << 20)) return 2; s_geo_state = 1;
    s_e2.scratch_depth.view = (VkImageView)(s_h += 16); s_e2.scratch_w = s_e2.scratch_h = 8192;
    for (u32 t = 1; t <= 3; t++) {
        vk_eng_obj* o = &s_eobj[t]; o->kind = VK_ENG_COLOR; o->fmt = VK_FORMAT_R8G8B8A8_UNORM; o->w = 640 * t; o->h = 360 * t; o->lw = o->w; o->lh = o->h;
        o->im.img = (VkImage)(s_h += 16); o->im.view = (VkImageView)(s_h += 16);
    }
    const int fi = vk_eng_rt_fi(VK_FORMAT_R8G8B8A8_UNORM); if (fi < 0) { printf("format\n"); return 2; }
    static const u32 strides[] = { 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60, 64, 72, 76, 84, 96, 100, 124, 128, 160, 252, 256, 260, 512, 6, 10, 18, 31 };
    for (u32 p = 0; p < NPIPE; p++) {
        vk_eng_pipe* P = &s_epipe[p]; P->used = 1; P->stride = strides[p < 32 ? p : rn(32)]; P->rt_count = 1; P->rt_fi = (u32)fi; P->nslots = 1;
        P->rs.color_mask = 0xFFFFFFFFu; P->rs.depth_test = 1; P->rs.cull_enable = p & 1;
        for (u32 t = 0; t < VK_ENG_TOPOLOGIES; t++) P->variant[t] = (VkPipeline)(s_h += 16);
        P->vlo = 0; P->vhi = VK_VP_C_BYTES; char txt[512]; int at = 0;
        const u32 lo = rn(300), hi = lo + 1 + rn(200); P->vlo = lo * 16; P->vhi = hi * 16;
        at = snprintf(txt, sizeof txt, "vp_c[%u] vp_c[%u]", lo, hi - 1); for (u32 k = rn(12); k; k--) at += snprintf(txt + at, sizeof txt - at, " vp_c[%u]", lo + rn(hi - lo));
        vk_vs_const_mask(P, txt);
    }
    static geo G[NGEO];
    static u8 vs[8192 + 256], ps[64]; s_vsb = sizeof vs; s_psb = sizeof ps;
    for (u32 i = 0; i < sizeof vs; i++) vs[i] = (u8)rnd(); for (u32 i = 0; i < sizeof ps; i++) ps[i] = (u8)rnd();
    s_vs = vs; s_ps = ps; vk_eng_bind_vs_constants(NULL, vs, sizeof vs); vk_eng_bind_ps_constants(NULL, ps, sizeof ps);
    u32 tg = 1; { const u32 t[1] = { tg }; s_eng_bound.rt[0] = t[0]; s_eng_bound.nrt = 1; }
    vk_buffer other; mkbuf(&other, 4096);
    static u8 uv[1 << 20]; static u32 ui[1 << 16]; static u16 ui16[1 << 16];
    unsigned long kind[8] = {0}; long refused = 0, padded = 0, blocks = 0;
    for (s_draw_no = 0; s_draw_no < draws; s_draw_no++) {
        const u32 ev = rn(1000);
        if (ev < 2) { vk_bt_submit(0, VK_NULL_HANDLE, VK_NULL_HANDLE); }
        else if (ev < 6 && s_bt.recording) {       /* another part of the backend draws something of its own */
            vk_bt_end_pass(); S.pass = 1; const VkDeviceSize z = rn(16) * 4;
            pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, (VkPipeline)(uintptr_t)8); const uint32_t zo[2] = { 0, 0 }; VkDescriptorSet ds = (VkDescriptorSet)(uintptr_t)8;
            pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout, 0, 1, &ds, 2, zo);
            pvkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &other.buf, &z); pvkCmdBindIndexBuffer(s_vk.cmd, other.buf, z, rn(2) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
            S.pass = 0; s_vk_foreign_bind = 1;
        }
        else if (ev < 30) { tg = 1 + rn(3); s_eng_bound.rt[0] = tg; }
        if (rn(3)) { const u32 lo = rn(512), n = 1 + rn(12), hi = lo + n > 512 ? 512 : lo + n; for (u32 i = lo * 16; i < hi * 16; i++) vs[i] = (u8)rnd(); vk_eng_bind_vs_constants_delta(NULL, vs, sizeof vs, lo * 16, hi * 16); }
        if (!rn(40)) { ps[rn(64)]++; vk_eng_bind_ps_constants(NULL, ps, sizeof ps); }
        if (!rn(200)) { s_e2.stencil_ref = rn(256); }
        geo* g = &G[rn(NGEO)];
        if (g->h && !rn(60)) { vk_eng_geom_release(NULL, g->h); g->h = 0; free(g->v); free(g->idx); g->v = NULL; g->idx = NULL; }
        u32 p = rn(NPIPE);
        if (!g->h) {
            const u32 st = s_epipe[p].stride; g->stride = st; g->vcount = 1 + rn(rn(8) ? 60 : 900); if (!rn(400)) g->vcount = 65536 / st + rn(100000 / st + 1);
            g->vi = rn(2); g->n = g->vi ? 0 : rn(5) ? 3 * (1 + rn(80)) : 0;
            g->v = (u8*)malloc((size_t)g->vcount * st); for (u32 i = 0; i < g->vcount * st; i++) g->v[i] = (u8)rnd();
            g->idx = g->n ? (u32*)malloc(g->n * 4u) : NULL; for (u32 i = 0; i < g->n; i++) g->idx[i] = rn(g->vcount);
            g->h = vk_eng_geom_upload(NULL, g->v, g->vcount * st, g->idx, g->n * 4u, rn(20) ? st : 0);
            if (!g->h) { refused++; free(g->v); free(g->idx); g->v = NULL; g->idx = NULL; goto plain; }
            blocks++; const VkDeviceSize o0 = vk_geo_off(g->h), o1 = o0 + (256ull << vk_geo_cls(g->h)), vo = vk_geo_voff(g->h, st), ve = vo + (u64)g->vcount * st; if (vo != o0) padded++;
            for (u32 i = 0; i < NGEO; i++) if (&G[i] != g && G[i].h) {   /* no two blocks share a byte */
                const VkDeviceSize b0 = vk_geo_off(G[i].h);
                if (o0 < b0 + (256ull << vk_geo_cls(G[i].h)) && b0 < o1) BAD("blocks overlap");
            }
            if (ve > o1 || (g->n && vk_geo_ioff(vo, ve - vo) + g->n * (vk_geo_i16(g->h) ? 2u : 4u) > o1)) BAD("block overrun");
        }
        while (s_epipe[p].stride != g->stride) p = (p + 1) % NPIPE;
        s_e2.pipeline = p + 1; s_xp = &s_epipe[p];
        const u32 topo = rn(4) ? RSX_TOPOLOGY_TRIANGLES : RSX_TOPOLOGY_POINTS + rn(5); X.pipe = s_epipe[p].variant[topo - 1]; X.seen = 0; X.v = g->v; X.stride = g->stride;
        if (!g->vi) {
            X.idx = g->idx; X.n = g->n ? g->n : g->vcount; X.vofs = 0; X.vcount = g->vcount; kind[g->n ? 0 : 1]++;
            vk_eng_draw_cached(NULL, (rsx_topology)topo, g->h, g->vcount, g->stride, g->n);
        } else {
            const u32 n = 1 + rn(300); const int i16 = g->vcount <= 65536 && rn(4), vofs = i16 ? 0 : -(int)rn(rn(2) ? 5000 : 200000);   /* (the engine only ever takes the block's first element off) */
            for (u32 i = 0; i < n; i++) { const u32 k = rn(g->vcount); ui[i] = k - (u32)vofs; ui16[i] = (u16)k; }
            X.idx = ui; X.n = n; X.vofs = vofs; X.vcount = g->vcount; kind[i16 ? 2 : 3]++;
            if (i16) vk_eng_draw_cached_vi16(NULL, (rsx_topology)topo, g->h, g->vcount, g->stride, ui16, n);
            else vk_eng_draw_cached_vi(NULL, (rsx_topology)topo, g->h, g->vcount, g->stride, ui, n, vofs);
        }
        if (X.seen != 1) BAD("%d draws reached the driver, not 1", X.seen);
        if (!rn(12)) { plain: ;                       /* a draw of data the heap never saw */
            p = rn(NPIPE); const u32 st = s_epipe[p].stride, vc = 1 + rn(200), n = rn(2) ? 1 + rn(300) : 0;
            for (u32 i = 0; i < vc * st; i++) uv[i] = (u8)rnd(); for (u32 i = 0; i < n; i++) ui[i] = rn(vc);
            s_e2.pipeline = p + 1; s_xp = &s_epipe[p]; X.pipe = s_epipe[p].variant[0]; X.seen = 0; X.v = uv; X.stride = st; X.idx = n ? ui : NULL; X.n = n ? n : vc; X.vofs = 0;
            kind[n ? 4 : 5]++; vk_eng_draw(NULL, (rsx_topology)(RSX_TOPOLOGY_POINTS), uv, vc, st, n ? ui : NULL, n);
            if (X.seen != 1) BAD("%d draws reached the driver, not 1", X.seen);
        }
    }
    printf("RACACIT_HEAP_BIND %d: %lu draws (%lu %lu cached, %lu %lu own indices, %lu %lu uncached), failures %ld; %ld blocks, %ld moved up to a multiple, %ld refused\n  driver calls a draw:",
           vk_heap_bind(), n_call[4], kind[0], kind[1], kind[2], kind[3], kind[4], kind[5], s_fail, blocks, padded, refused);
    for (int i = 0; i < 7; i++) printf(" %s %.3f", k_call[i], (double)n_call[i] / (double)n_call[4]);
    printf("\n  counters: draws %lu, buffer binds %lu, sets %lu, same state %lu, same base %lu\n", g_rsx_vk_n[0], g_rsx_vk_n[1], g_rsx_vk_n[2], g_rsx_vk_n[3], g_rsx_vk_n[4]);
    if (g_rsx_vk_n[0] != n_call[4] || g_rsx_vk_n[2] > n_call[1]) { printf("counters differ from the driver's\n"); s_fail++; }
    return s_fail != 0;
}
