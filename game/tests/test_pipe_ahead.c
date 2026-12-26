/* RACACIT_PIPE_AHEAD (rsx_be_proxy.c px_look_ahead, rsx_vulkan_backend.c vk_ap_*): the command queue, its worker and
 * the Vulkan backend's draw path as they are, against a stand-in driver that takes time to compile a pipeline and has
 * pipeline caches of its own. Every draw carries its number in its first vertex; the stand-in checks, in order, that
 * the pipeline bound for it is the one the caller asked for (programs, blending, topology, cull mode), alive, and not
 * replaced by one built for something else. Handle numbers are used again across pipelines and textures.
 *   test_pipe_ahead run <draws> <seed>      many small random frames, the clock running 50 times as fast
 *   test_pipe_ahead level [load|known]          a level's first frames in real time: what the player waits for
 *   test_pipe_ahead fight [known]           20 s at the GPU's limit, 26 ms a frame: 3 new pipelines every 10th frame, 28-64 ms each
 *                                           (known: they are in the saved cache; every frame brings 5)
 * Built with pipe_sdl.c (SDL's threads on Win32) and the unchanged rsx_be_proxy.c. */
#define _SC_NPROCESSORS_ONLN 0
static long sysconf(int n) { (void)n; return 8; }
#ifndef BACKEND
#define BACKEND "../../tools/ps3recomp/libs/video/rsx_vulkan_backend.c"
#endif
#include BACKEND
#include <stdatomic.h>

const rsx_draw_backend* rsx_be_proxy_wrap(const rsx_draw_backend* real);
extern double t_clock_scale; void t_sleep_us(unsigned us); unsigned long long t_real_us(void);
_Thread_local const rsx_prog_inputs* rsx_draw_engine_cur_prog; _Thread_local const u8* rsx_draw_engine_cur_vp; _Thread_local const u8* rsx_draw_engine_cur_fp;
volatile int g_racacit_spare;

static uint64_t t_seed;
static u32 rnd(void) { t_seed ^= t_seed << 13; t_seed ^= t_seed >> 7; t_seed ^= t_seed << 17; return (u32)(t_seed >> 16); }
static u32 rn(u32 n) { return rnd() % n; }
static atomic_long s_bad;
#define BAD(...) do { if (atomic_fetch_add(&s_bad, 1) < 12) { fprintf(stderr, "BAD: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static u32 mix(u32 x) { x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16; return x; }

/* ---- the stand-in driver */
enum { M_LEVEL = 1, M_FIGHT = 2 };
static int s_mode, s_load, s_onelock, s_nofail;      /* s_load: builds are 4x as slow while the game runs; s_onelock: one creation at a time in the whole driver */
static volatile LONG s_dl; static void dlock(void) { while (InterlockedExchange(&s_dl, 1)) SwitchToThread(); } static void dunlock(void) { InterlockedExchange(&s_dl, 0); }
static SRWLOCK s_onel = SRWLOCK_INIT;
typedef struct { u32 id, stage; atomic_int live; } smod;
typedef struct { atomic_int live, users; u32 n; u64* keys; u32 cap; } fcache;
typedef struct { u64 key; atomic_int live; } fpipe;
static atomic_long n_live_pipe, n_live_mod, n_build, n_hit, n_miss, n_again, n_merge, n_par, n_par_max;
#define KEYS 65536u
static u64 s_ck[KEYS]; static u32 s_cn[KEYS];        /* how often each state was compiled */
static int cache_has(const fcache* c, u64 k) { for (u32 i = 0; i < c->n; i++) if (c->keys[i] == k) return 1; return 0; }
static void cache_add(fcache* c, u64 k) { if (cache_has(c, k)) return; if (c->n == c->cap) c->keys = (u64*)realloc(c->keys, (c->cap = c->cap ? c->cap * 2 : 64) * 8u); c->keys[c->n++] = k; }
static u64 keyof(u32 vs, u32 fs, u32 topo, u32 blend, u32 cull, u32 stride) /* cull: | front << 3 where they are not dynamic */ { return (u64)vs << 40 | (u64)fs << 20 | topo << 16 | blend << 12 | cull << 8 | stride; }
static int failing(u64 k) { return !s_nofail && !s_mode && mix((u32)(k ^ k >> 29) + 77u) % 61u == 0; }
static const u8 k_ms[16] = { 29, 25, 6, 7, 19, 26, 8, 12, 20, 11, 10, 4, 5, 11, 10, 43 };       /* the owner's log, 2026-12-20: alone on the machine */
static unsigned cost_us(u64 k) { const u32 h = mix((u32)(k ^ k >> 31)); return s_mode == M_FIGHT ? 28000u + h % 36000u : s_mode == M_LEVEL ? k_ms[h & 15] * 1000u : h % 5 ? 100u + h % 900u : 1000u + h % 4000u; }
static void spin_us(double us) { const unsigned long long t0 = t_real_us(); while ((double)(t_real_us() - t0) < us) YieldProcessor(); }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateGp(VkDevice dv, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo* ci, const VkAllocationCallbacks* a, VkPipeline* out)
{
    fcache* c = (fcache*)pc; *out = VK_NULL_HANDLE;
    if (n != 1 || !c || !atomic_load(&c->live)) { BAD("a pipeline without a live cache"); return VK_ERROR_UNKNOWN; }
    smod* vm = (smod*)ci->pStages[0].module; smod* fm = (smod*)ci->pStages[1].module;
    if (!atomic_load(&vm->live) || !atomic_load(&fm->live) || vm->stage != 0 || fm->stage != 1) BAD("compiled from a destroyed or wrong shader module");
    const u64 k = keyof(vm->id, fm->id, (u32)ci->pInputAssemblyState->topology, ci->pColorBlendState->pAttachments[0].blendEnable,
                        (u32)ci->pRasterizationState->cullMode | (u32)(ci->pRasterizationState->frontFace == VK_FRONT_FACE_CLOCKWISE ? 8 : 0) * !s_vk_dyn_cull, ci->pVertexInputState->pVertexBindingDescriptions[0].stride);
    atomic_fetch_add(&c->users, 1);
    const int locked = s_onelock; if (locked) AcquireSRWLockExclusive(&s_onel);
    dlock(); const int hit = cache_has(c, k); dunlock();
    VkResult r = VK_SUCCESS;
    if (!hit && (ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT_EXT)) { atomic_fetch_add(&n_miss, 1); r = VK_PIPELINE_COMPILE_REQUIRED_EXT; }
    else {
        if (hit) { atomic_fetch_add(&n_hit, 1); if (s_mode) spin_us(300); }
        else {
            const long par = atomic_fetch_add(&n_par, 1) + 1; long m = atomic_load(&n_par_max); while (par > m && !atomic_compare_exchange_weak(&n_par_max, &m, par)) { }
            t_sleep_us(cost_us(k) * (s_load && !s_ap.waiting ? 4u : 1u));
            atomic_fetch_sub(&n_par, 1); atomic_fetch_add(&n_build, 1);
            if (failing(k)) r = VK_ERROR_UNKNOWN;
            else {
                dlock(); cache_add(c, k); u32 j = mix((u32)(k ^ k >> 33)) % KEYS; while (s_ck[j] && s_ck[j] != k) j = (j + 1) % KEYS; s_ck[j] = k;
                if (s_cn[j]++) atomic_fetch_add(&n_again, 1); dunlock();
            }
        }
        if (r == VK_SUCCESS) { fpipe* p = (fpipe*)calloc(1, sizeof *p); p->key = k; atomic_store(&p->live, 1); atomic_fetch_add(&n_live_pipe, 1); *out = (VkPipeline)p; }
    }
    if (locked) ReleaseSRWLockExclusive(&s_onel);
    if (!atomic_load(&vm->live) || !atomic_load(&fm->live)) BAD("its shader module was destroyed during a compile");
    if (!atomic_load(&c->live)) BAD("its cache was destroyed during a compile");
    atomic_fetch_sub(&c->users, 1);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL f_DestroyPipe(VkDevice d, VkPipeline p, const VkAllocationCallbacks* a)
{ if (!p) return; if (!atomic_exchange(&((fpipe*)p)->live, 0)) BAD("a pipeline destroyed twice"); else atomic_fetch_sub(&n_live_pipe, 1); }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateMod(VkDevice d, const VkShaderModuleCreateInfo* i, const VkAllocationCallbacks* a, VkShaderModule* m)
{ smod* f = (smod*)calloc(1, sizeof *f); f->id = i->pCode[1]; f->stage = i->pCode[2]; atomic_store(&f->live, 1); atomic_fetch_add(&n_live_mod, 1); *m = (VkShaderModule)f; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL f_DestroyMod(VkDevice d, VkShaderModule m, const VkAllocationCallbacks* a)
{ if (!m) return; if (!atomic_exchange(&((smod*)m)->live, 0)) BAD("a shader module destroyed twice"); else atomic_fetch_sub(&n_live_mod, 1); }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateCache(VkDevice d, const VkPipelineCacheCreateInfo* i, const VkAllocationCallbacks* a, VkPipelineCache* c)
{ fcache* f = (fcache*)calloc(1, sizeof *f); atomic_store(&f->live, 1); *c = (VkPipelineCache)f; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL f_DestroyCache(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks* a)
{ if (!c) return; if (atomic_load(&((fcache*)c)->users)) BAD("a cache destroyed while a pipeline is made with it"); atomic_store(&((fcache*)c)->live, 0); }
static VKAPI_ATTR VkResult VKAPI_CALL f_CacheData(VkDevice d, VkPipelineCache c, size_t* n, void* p) { *n = 64; if (p) memset(p, 0, 64); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_MergeCaches(VkDevice d, VkPipelineCache dst, uint32_t n, const VkPipelineCache* src)
{
    fcache* c = (fcache*)dst; atomic_fetch_add(&n_merge, 1);
    if (atomic_load(&c->users)) BAD("merged into a cache in use");
    dlock(); for (u32 i = 0; i < n; i++) { const fcache* s = (const fcache*)src[i]; if (s == c) BAD("merged into itself"); for (u32 k = 0; k < s->n; k++) cache_add(c, s->keys[k]); } dunlock();
    if (atomic_load(&c->users)) BAD("merged into a cache in use");
    return VK_SUCCESS;
}
int rsx_hlsl_to_spirv(const char* h, int stage, u32* w, u32 max, u32* n, char* log, u32 ln)
{ w[0] = 0x07230203u; w[1] = (u32)atoi(h + 3); w[2] = stage == RSX_SHADER_STAGE_VERTEX ? 0u : 1u; w[3] = 1; *n = 4; return 0; }

/* what the caller drew, in order */
typedef struct { u64 key; u32 cull, front; } want;
#define WANTS (1u << 17)
static want W[WANTS]; static atomic_ulong s_nw, s_next; static unsigned long n_skip, n_drawn, n_drop_ok; static int s_noskip;
typedef struct { u8* p; VkDeviceSize size; } fbuf;
static struct { const fpipe* pipe; const fbuf* vb; VkDeviceSize vo; const fbuf* ib; VkDeviceSize io; VkIndexType it; int pass; u32 cull, front; } S;
static void skipped(unsigned long upto)
{
    for (unsigned long i = atomic_load(&s_next); i < upto; i++) { if (failing(W[i % WANTS].key)) n_drop_ok++; else { n_skip++; if (s_noskip) BAD("draw %lu was skipped", i); } }
}
static void seen(u32 d)
{
    const unsigned long at = atomic_load(&s_next);
    if (d < at || d >= atomic_load(&s_nw)) { BAD("draw %u drawn out of order (next is %lu of %lu)", d, at, atomic_load(&s_nw)); return; }
    skipped(d);
    const want* w = &W[d % WANTS];
    if (!S.pass) BAD("draw %u outside a pass", d);
    if (!S.pipe || !atomic_load(&S.pipe->live)) BAD("draw %u with a destroyed pipeline", d);
    else if (S.pipe->key != w->key) BAD("draw %u with another draw's pipeline: %llx, not %llx", d, (unsigned long long)S.pipe->key, (unsigned long long)w->key);
    if (s_vk_dyn_cull && (S.cull != w->cull || S.front != w->front)) BAD("draw %u: cull mode %u/%u, not %u/%u", d, S.cull, S.front, w->cull, w->front);
    n_drawn++; atomic_store(&s_next, d + 1ul);
    if (s_mode == M_FIGHT) spin_us(2.5);
}
static u32 vword(long long v, const vk_eng_pipe* P) { u32 d = ~0u; const long long o = (long long)S.vo + v * P->stride; if (!S.vb || o < 0 || o + 4 > (long long)S.vb->size) BAD("no such vertex"); else memcpy(&d, S.vb->p + o, 4); return d; }
static VKAPI_ATTR void VKAPI_CALL f_Draw(VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, uint32_t fi) { seen(vword(f, s_draw_P)); }
static VKAPI_ATTR void VKAPI_CALL f_DrawIndexed(VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, int32_t v, uint32_t fi)
{ const u32 isz = S.it == VK_INDEX_TYPE_UINT16 ? 2 : 4; u32 k = 0; memcpy(&k, S.ib->p + S.io + (VkDeviceSize)f * isz, isz); seen(vword((long long)(int32_t)k + v, s_draw_P)); }
static VKAPI_ATTR void VKAPI_CALL f_BindPipeline(VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p) { S.pipe = (const fpipe*)p; }
static VKAPI_ATTR void VKAPI_CALL f_BindDescriptorSets(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t f, uint32_t n, const VkDescriptorSet* s, uint32_t dn, const uint32_t* d) { }
static VKAPI_ATTR void VKAPI_CALL f_BindVertexBuffers(VkCommandBuffer c, uint32_t f, uint32_t n, const VkBuffer* b, const VkDeviceSize* o) { S.vb = (const fbuf*)b[0]; S.vo = o[0]; }
static VKAPI_ATTR void VKAPI_CALL f_BindIndexBuffer(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t) { S.ib = (const fbuf*)b; S.io = o; S.it = t; }
static VKAPI_ATTR void VKAPI_CALL f_BeginRenderPass(VkCommandBuffer c, const VkRenderPassBeginInfo* b, VkSubpassContents s) { S.pass = 1; }
static VKAPI_ATTR void VKAPI_CALL f_EndRenderPass(VkCommandBuffer c) { S.pass = 0; }
static VKAPI_ATTR void VKAPI_CALL f_SetViewport(VkCommandBuffer c, uint32_t f, uint32_t n, const VkViewport* v) { }
static VKAPI_ATTR void VKAPI_CALL f_SetScissor(VkCommandBuffer c, uint32_t f, uint32_t n, const VkRect2D* v) { }
static VKAPI_ATTR void VKAPI_CALL f_SetStencilReference(VkCommandBuffer c, VkStencilFaceFlags f, uint32_t r) { }
static VKAPI_ATTR void VKAPI_CALL f_SetDepthBias(VkCommandBuffer c, float a, float b, float d) { }
static VKAPI_ATTR void VKAPI_CALL f_SetBlendConstants(VkCommandBuffer c, const float b[4]) { }
static VKAPI_ATTR void VKAPI_CALL f_SetCull(VkCommandBuffer c, VkCullModeFlags m) { S.cull = (u32)m; }
static VKAPI_ATTR void VKAPI_CALL f_SetFront(VkCommandBuffer c, VkFrontFace m) { S.front = (u32)m; }
static VKAPI_ATTR void VKAPI_CALL f_Barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags d, uint32_t n, const VkMemoryBarrier* m, uint32_t bn, const VkBufferMemoryBarrier* bb, uint32_t in, const VkImageMemoryBarrier* ib) { }
static VKAPI_ATTR VkResult VKAPI_CALL f_Begin(VkCommandBuffer c, const VkCommandBufferBeginInfo* b) { memset(&S, 0, sizeof S); S.cull = S.front = 99; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_End(VkCommandBuffer c) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_ResetPool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_ResetDPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_Submit(VkQueue q, uint32_t n, const VkSubmitInfo* s, VkFence f) { memset(&S, 0, sizeof S); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_Wait(VkDevice d, uint32_t n, const VkFence* f, VkBool32 a, uint64_t t) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_ResetFences(VkDevice d, uint32_t n, const VkFence* f) { return VK_SUCCESS; }
static uintptr_t s_h = 0x1000;
static VKAPI_ATTR VkResult VKAPI_CALL f_AllocSets(VkDevice d, const VkDescriptorSetAllocateInfo* a, VkDescriptorSet* s) { *s = (VkDescriptorSet)(s_h += 16); return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL f_UpdateSets(VkDevice d, uint32_t n, const VkWriteDescriptorSet* w, uint32_t cn, const VkCopyDescriptorSet* c) { }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateFb(VkDevice d, const VkFramebufferCreateInfo* i, const VkAllocationCallbacks* a, VkFramebuffer* f) { *f = (VkFramebuffer)(s_h += 16); return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL f_DestroyFb(VkDevice d, VkFramebuffer f, const VkAllocationCallbacks* a) { }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateRp(VkDevice d, const VkRenderPassCreateInfo* i, const VkAllocationCallbacks* a, VkRenderPass* f) { *f = (VkRenderPass)(s_h += 16); return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL f_CreateSampler(VkDevice d, const VkSamplerCreateInfo* i, const VkAllocationCallbacks* a, VkSampler* f) { *f = (VkSampler)(s_h += 16); return VK_SUCCESS; }
#define MISSING(n) static void VKAPI_CALL m_##n(void) { fprintf(stderr, "driver function not stood in for: " #n "\n"); exit(3); }
VK_DEVICE_FNS(MISSING)
static void mkbuf(vk_buffer* b, VkDeviceSize size)
{
    fbuf* f = (fbuf*)calloc(1, sizeof *f); f->p = (u8*)malloc(size); f->size = size; memset(f->p, 0xCD, size);
    b->buf = (VkBuffer)f; b->mem = (VkDeviceMemory)f; b->ptr = f->p; b->size = size; b->coherent = 1;
}

/* ---- the backend the queue replays into: the real one, but for textures, presents and set-up */
static atomic_uint s_tex_live[1u << 16]; static u32 s_ntex;
static u32 x_tex_create(void* u, rsx_be_format f, u32 w, u32 h, u32 m, u32 fc, u32 r, u32 rf) { const u32 t = ++s_ntex & 0xFFFFu; atomic_store(&s_tex_live[t], w); return 0x1000000u | t; }
static void x_tex_release(void* u, u32 t) { if ((t >> 16) != 0x100u || !atomic_exchange(&s_tex_live[t & 0xFFFF], 0)) BAD("released a texture that is not one: %08X", t); }
static u32 s_want_tex[1u << 14]; static atomic_uint s_ntw; static u32 s_nts;     /* sizes, in order */
static void x_bind_tex(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask)
{ const u32 w = s_want_tex[s_nts++ & 0x3FFF]; if ((t[0] >> 16) != 0x100u || atomic_load(&s_tex_live[t[0] & 0xFFFF]) != w) BAD("texture handle %08X does not name the texture of size %u", t[0], w); }
static u32 x_color_create(void* u, rsx_be_format f, u32 w, u32 h, const void* s, u32 r) { return 1; }
static int x_init(void* u, u32 w, u32 h) { return 0; }
static u32 s_held;
static void x_shutdown(void* u) { skipped(atomic_load(&s_nw));
    for (u32 i = 0; i < s_nfl; i++) if (!SDL_AtomicGet(&s_epipe[s_fl[i].pi].pend[s_fl[i].t])) { BAD("a build under way that is none: pipeline %u", s_fl[i].pi); break; }
    vk_ap_stop();
    if (SDL_AtomicGet(&s_ap.active) != (int)(s_ap.tail - s_ap.head)) BAD("%d builds counted, %u queued", SDL_AtomicGet(&s_ap.active), s_ap.tail - s_ap.head); u32 n = 0; for (u32 i = 0; i < VK_ENG_MAX_PIPE; i++) n += s_epipe[i].used != 0; if (n != s_held) BAD("%u pipelines exist, the caller holds %u", n, s_held); for (u32 i = 1; i <= VK_ENG_MAX_PIPE; i++) vk_eng_pipeline_release(u, i); for (u32 i = 0; i < VK_BT_SLOTS; i++) vk_bt_free_garbage(&s_bt.s[i]); }
static unsigned long long s_pt[4096]; static u32 s_np; static unsigned long s_pskip[4096];
static unsigned long long s_gpu[2];       /* fight: when the GPU is done with the last two frames */
static void x_present(void* u, u32 s) { vk_bt_submit(0, VK_NULL_HANDLE, VK_NULL_HANDLE);
    if (s_mode == M_FIGHT) { while (t_real_us() < s_gpu[0]) Sleep(0); const unsigned long long now = t_real_us(); s_gpu[0] = s_gpu[1]; s_gpu[1] = (s_gpu[1] > now ? s_gpu[1] : now) + 26000; } vk_pcache_save(0); vk_ap_note(); if (s_np < 4096) { s_pskip[s_np] = n_skip; s_pt[s_np++] = t_real_us(); } }

/* ---- the caller */
typedef struct { u32 h, prog, blend, cull, front, nslots, topo, used; } def;
#define NDEF 6000
static def D[NDEF];
static const rsx_draw_backend* P_;
static void mkdef(def* d, u32 i) { d->prog = 1 + (s_mode == M_LEVEL ? i : rn(700)); d->blend = rn(2); d->cull = rn(3); d->front = rn(2); d->nslots = 1 + rn(3); d->topo = rn(5) ? RSX_TOPOLOGY_TRIANGLES : RSX_TOPOLOGY_POINTS + rn(5); }
static void ensure(def* d)
{
    if (d->h) return;
    static char vs[300000]; char ps[64]; const int at = snprintf(vs, 96, "vs %u vp_c[1] vp_c[3]", d->prog);
    if (d->prog % 40 == 0) { memset(vs + at, ' ', sizeof vs - 1 - at); vs[sizeof vs - 1] = 0; }   /* a text too long for the queue itself */ snprintf(ps, sizeof ps, "ps %u", d->prog);
    rsx_be_render_state rs; memset(&rs, 0, sizeof rs); rs.color_mask = 0xFFFFFFFFu; rs.depth_test = 1; rs.depth_func = 0x0203; rs.blend_enable = d->blend; rs.sf_rgb = rs.sf_a = 0x0302; rs.df_rgb = rs.df_a = 0x0303; rs.eq_rgb = rs.eq_a = 0x8006;
    rs.cull_enable = d->cull != 0; rs.cull_face = d->cull == 1 ? 0x0404u : 0x0405u; rs.front_face = d->front ? 0x0901u : 0x0900u;
    rsx_vertex_layout_plan l; memset(&l, 0, sizeof l); l.count = (u8)d->nslots; l.stride = 16 * d->nslots; l.mask = (1u << d->nslots) - 1u;
    d->h = P_->pipeline_create(P_->user, vs, ps, &rs, &l, l.stride, RSX_BE_FMT_R8G8B8A8, 1);
    if (!d->h) BAD("no handle for a pipeline");
}
static void draw(const def* d)
{
    const u32 dt = s_mode || rn(5) ? d->topo : 1 + (d->topo + 1) % 5;     /* now and then as another topology: a second build of the same pipeline */
    const unsigned long no = atomic_load(&s_nw); want* w = &W[no % WANTS]; const u32 st = 16 * d->nslots;
    w->key = keyof(d->prog, d->prog, (u32)k_vk_topo[dt - 1], d->blend, s_vk_dyn_cull ? 0 : d->cull | (d->front ? 0u : 8u), st);
    w->cull = d->cull; w->front = d->front ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
    while (no - atomic_load(&s_next) >= WANTS - 2) SwitchToThread();
    atomic_store(&s_nw, no + 1);
    u32 v[3 * 12]; for (u32 i = 0; i < 36; i++) v[i] = 0xDDDDDDDDu; for (u32 i = 0; i < 3; i++) v[i * st / 4] = (u32)no;
    P_->bind_pipeline(P_->user, d->h);
    const u32 kind = s_mode == M_LEVEL ? 0 : rn(4); static const u32 ix[3] = { 0, 1, 2 };
    if (kind < 2) P_->draw(P_->user, (rsx_topology)dt, v, 3, st, kind ? ix : NULL, kind ? 3 : 0);
    else {
        const u32 g = P_->geom_upload(P_->user, v, 3 * st, kind == 2 ? ix : NULL, kind == 2 ? 12 : 0, st);
        if (!g) P_->draw(P_->user, (rsx_topology)dt, v, 3, st, NULL, 0);
        else {
            if (kind == 2) P_->draw_cached(P_->user, (rsx_topology)dt, g, 3, st, 3); else { const u32 lo = rn(3) ? 500 : 0, i2[3] = { lo, lo + 1, lo + 2 }; P_->draw_cached_vi(P_->user, (rsx_topology)dt, g, 3, st, i2, 3, -(int)lo); }
            P_->geom_release(P_->user, g);
        }
    }
}

int main(int argc, char** argv)
{
    s_mode = argc > 1 && !strcmp(argv[1], "level") ? M_LEVEL : argc > 1 && !strcmp(argv[1], "fight") ? M_FIGHT : 0; const int known = argc > 2 && !strcmp(argv[2], "known"); s_load = argc > 2 && !strcmp(argv[2], "load");
    const long draws = !s_mode && argc > 2 ? atol(argv[2]) : 100000;
    t_seed = 0x9E3779B97F4A7C15ull ^ (!s_mode && argc > 3 ? strtoull(argv[3], 0, 0) * 0x2545F4914F6CDD1Dull : 1234567);
    const char* e = getenv("T_ONELOCK"); s_onelock = e && *e == '1'; e = getenv("T_NOPCC"); s_vk_pcc = !(e && *e == '1'); e = getenv("T_NOFAIL"); s_nofail = e && *e == '1';
    e = getenv("T_NODYN"); s_vk_dyn_cull = !(e && *e == '1');
    t_clock_scale = s_mode ? 1.0 : 50.0; _putenv("RACACIT_PRESENT_PACE=0"); if (!getenv("RSX_PIPELINE_CACHE")) _putenv("RSX_PIPELINE_CACHE=tpa_cache.tmp");
    pvkCmdBindPipeline = f_BindPipeline; pvkCmdBindDescriptorSets = f_BindDescriptorSets; pvkCmdBindVertexBuffers = f_BindVertexBuffers;
    pvkCmdBindIndexBuffer = f_BindIndexBuffer; pvkCmdDraw = f_Draw; pvkCmdDrawIndexed = f_DrawIndexed; pvkCmdBeginRenderPass = f_BeginRenderPass;
    pvkCmdEndRenderPass = f_EndRenderPass; pvkCmdSetViewport = f_SetViewport; pvkCmdSetScissor = f_SetScissor; pvkCmdSetStencilReference = f_SetStencilReference;
    pvkCmdSetDepthBias = f_SetDepthBias; pvkCmdSetBlendConstants = f_SetBlendConstants; pvkCmdPipelineBarrier = f_Barrier; pvkBeginCommandBuffer = f_Begin;
    pvkEndCommandBuffer = f_End; pvkResetCommandPool = f_ResetPool; pvkResetDescriptorPool = f_ResetDPool; pvkQueueSubmit = f_Submit; pvkWaitForFences = f_Wait;
    pvkResetFences = f_ResetFences; pvkAllocateDescriptorSets = f_AllocSets; pvkUpdateDescriptorSets = f_UpdateSets; pvkCreateFramebuffer = f_CreateFb; pvkDestroyFramebuffer = f_DestroyFb;
    pvkCreateRenderPass = f_CreateRp; pvkCreateSampler = f_CreateSampler; if (s_vk_dyn_cull) { pvkCmdSetCullModeEXT = f_SetCull; pvkCmdSetFrontFaceEXT = f_SetFront; }
    pvkCreateGraphicsPipelines = f_CreateGp; pvkDestroyPipeline = f_DestroyPipe; pvkCreateShaderModule = f_CreateMod; pvkDestroyShaderModule = f_DestroyMod;
    pvkCreatePipelineCache = f_CreateCache; pvkDestroyPipelineCache = f_DestroyCache; pvkGetPipelineCacheData = f_CacheData; pvkMergePipelineCaches = f_MergeCaches;
#define FILL(n) if (!p##n) p##n = (PFN_##n)m_##n;
    VK_DEVICE_FNS(FILL)
    for (u32 i = 0; i < VK_BT_SLOTS; i++) {
        vk_bt_slot* sl = &s_bt.s[i];
        sl->cmd = (VkCommandBuffer)(s_h += 16); sl->cpool = (VkCommandPool)(s_h += 16); sl->fence = (VkFence)(s_h += 16); sl->pool = (VkDescriptorPool)(s_h += 16);
        mkbuf(&sl->arena, 8u << 20);
    }
    s_bt.ubo_align = 64; s_bt.ready = 1; s_g.on = 1; s_g.ps_off = 16384; s_g.ubo.size = 32768; s_g.spv = (u32*)malloc(VK_SPV_WORDS * 4u);
    { VkPipelineCacheCreateInfo ci = { 0 }; f_CreateCache(NULL, &ci, NULL, &s_g.pcache); }
    s_vk.dummy.view = (VkImageView)(s_h += 16); s_vk.dummy_cube.view = (VkImageView)(s_h += 16);
    mkbuf(&s_geo_heap, 8u << 20); if (vk_geo_init(8u << 20)) return 2; s_geo_state = 1;
    s_e2.scratch_depth.view = (VkImageView)(s_h += 16); s_e2.scratch_w = s_e2.scratch_h = 8192;
    { vk_eng_obj* o = &s_eobj[1]; o->kind = VK_ENG_COLOR; o->fmt = VK_FORMAT_R8G8B8A8_UNORM; o->w = o->lw = 640; o->h = o->lh = 360; o->im.img = (VkImage)(s_h += 16); o->im.view = (VkImageView)(s_h += 16); }
    static u8 vs[8192 + 256], ps[64]; static rsx_draw_backend B; B = s_vk_engine_backend;
    B.init = x_init; B.shutdown = x_shutdown; B.texture_create = x_tex_create; B.texture_release = x_tex_release; B.bind_textures = x_bind_tex; B.color_target_create = x_color_create; B.present = x_present;
    P_ = rsx_be_proxy_wrap(&B); if (P_ == &B || P_->init(P_->user, 640, 360)) return 2;
    s_noskip = !s_vk_pcc || (vk_ap_mode() != 3 && vk_ap_mode() != 1); if (!vk_ap_ahead_on() && !s_vk_pcc) s_noskip = 1;
    const u32 rt = P_->color_target_create(P_->user, RSX_BE_FMT_R8G8B8A8, 640, 360, NULL, 0);
    for (u32 i = 0; i < NDEF; i++) mkdef(&D[i], i);
    unsigned long long t0 = t_real_us(); long nd = 0, made = 0, rel = 0; u32 frames = 0;
#define KNOWN(i) do { dlock(); cache_add((fcache*)s_g.pcache, keyof(D[i].prog, D[i].prog, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, D[i].blend, s_vk_dyn_cull ? 0 : D[i].cull | (D[i].front ? 0u : 8u), 16 * D[i].nslots)); dunlock(); } while (0)
    if (s_mode == M_LEVEL) {
        /* 60 quiet frames, then the level: 66 new pipelines in its first frame, 62 more over the next 40; 3000 draws and 12 ms a frame */
        for (u32 i = 0; i < 128; i++) { D[i].topo = RSX_TOPOLOGY_TRIANGLES; if (known) KNOWN(i); }
        for (u32 f = 0; f < 90; f++, frames++) {
            const u32 have = f < 10 ? 2 : f == 10 ? 68 : 68 + (f - 10) * 62 / 40 > 130 ? 130 : 68 + (f - 10) * 62 / 40; const unsigned long long ft = t_real_us();
            P_->bind_targets(P_->user, &rt, 1, 0); P_->bind_vs_constants(P_->user, vs, sizeof vs); P_->bind_ps_constants(P_->user, ps, sizeof ps);
            for (u32 i = 0; i < 3000; i++) { def* d = &D[i * have / 3000]; const int isnew = !d->h; ensure(d); draw(d); spin_us(isnew ? 250 : 3); nd++; }
            P_->present(P_->user, rt); while (t_real_us() - ft < 16600) Sleep(0);
        }
    } else if (s_mode == M_FIGHT) {
        /* 3000 draws, 12 ms of the caller's time a frame; the queue is two frames long, as in the game at the GPU's limit */
        for (u32 i = 0; i < NDEF; i++) { D[i].topo = RSX_TOPOLOGY_TRIANGLES; D[i].prog = 1 + i;
            if (known) KNOWN(i); }
        for (u32 f = 0; f < 770; f++, frames++) {
            const u32 have = known ? 20 + f * 5 : 20 + f / 10 * 3;
            P_->bind_targets(P_->user, &rt, 1, 0); P_->bind_vs_constants(P_->user, vs, sizeof vs); P_->bind_ps_constants(P_->user, ps, sizeof ps);
            for (u32 i = 0; i < 3000; i++) { def* d = &D[i % 97 == 50 && i / 97 < 20 ? have - 1 - i / 97 : i % 20]; const int isnew = !d->h; ensure(d); draw(d); spin_us(isnew ? 250 : 3); nd++; }
            P_->present(P_->user, rt);
        }
    } else {
        u32 base = 0, span = 30; static struct { u32 h, w; } T[64];
        for (; nd < draws; frames++) {
            P_->bind_targets(P_->user, &rt, 1, 0); if (!rn(3)) vs[rn(8192)]++; P_->bind_vs_constants(P_->user, vs, sizeof vs); P_->bind_ps_constants(P_->user, ps, sizeof ps);
            if (!rn(12)) { base = rn(NDEF - 400); span = 5 + rn(120); } else if (!rn(3)) span += rn(6); if (span > 390) span = 390;   /* another place; more of this one */
            for (u32 i = 0, n = 20 + rn(300); i < n && nd < draws; i++) {
                if (!rn(6)) { const u32 k = rn(64); if (T[k].h && rn(2)) { P_->texture_release(P_->user, T[k].h); T[k].h = 0; }
                    if (!T[k].h) { T[k].w = 1 + rn(60000); T[k].h = P_->texture_create(P_->user, RSX_BE_FMT_R8G8B8A8, T[k].w, 1, 1, 1, 0, 0); }
                    u32 t[RSX_BE_MAX_TEXTURES] = { T[k].h }; rsx_be_sampler_desc sd[RSX_BE_MAX_TEXTURES]; memset(sd, 0, sizeof sd); static u32 lt; if (lt == T[k].h) { } lt = T[k].h;
                    s_want_tex[atomic_load(&s_ntw) & 0x3FFF] = T[k].w; const u32 before = atomic_fetch_add(&s_ntw, 1); (void)before; sd[0].wrap_s = 1 + (before & 0xFFFF); P_->bind_textures(P_->user, t, sd, 1); }
                if (!rn(25)) { def* d = &D[base + rn(span)]; if (d->h) { P_->pipeline_release(P_->user, d->h); d->h = 0; rel++; if (rn(2)) mkdef(d, 0); } }
                def* d = &D[base + (rn(3) ? rn(span) : rn(1 + span / 4))]; if (!d->h) { ensure(d); made++; if (!rn(8)) { P_->pipeline_release(P_->user, d->h); d->h = 0; ensure(d); rel++; made++; } }
                for (u32 k = 1 + (rn(4) ? 0 : rn(5)); k; k--) { draw(d); nd++; }
            }
            P_->present(P_->user, rt);
            for (u32 i = 0; i < NDEF && !(frames % 40); i++) if (D[i].h && (i < base || i >= base + span) && rn(2)) { P_->pipeline_release(P_->user, D[i].h); D[i].h = 0; rel++; }   /* the engine's table of used ones */
        }
    }
    const unsigned long long t1 = t_real_us();
    for (u32 i = 0; i < NDEF; i++) s_held += D[i].h != 0;
    P_->shutdown(P_->user);
    if (atomic_load(&n_live_pipe) || atomic_load(&n_live_mod)) BAD("left behind: %ld pipelines, %ld shader modules", atomic_load(&n_live_pipe), atomic_load(&n_live_mod));
    printf("look-ahead %s, mode %d, %s, %s%s: %ld draws in %u frames, %.1f s; drawn %lu, skipped %lu, without a pipeline that compiles %lu; bad %ld\n", vk_ap_ahead_on() ? "on" : "OFF", vk_ap_mode(), s_vk_pcc ? "cache control" : "no cache control",
           s_vk_dyn_cull ? "shared by cull mode" : "not shared", s_onelock ? ", one creation at a time" : "", nd, frames, (t1 - t0) / 1e6, n_drawn, n_skip, n_drop_ok, atomic_load(&s_bad));
    printf("  compiles %ld (the same state again %ld), found in a cache %ld, asked and not there %ld, at most %ld at once; asked for ahead %u, builder found %u; merges %ld; waits %u, gave up %u; pipelines made %ld, released %ld\n",
           atomic_load(&n_build), atomic_load(&n_again), atomic_load(&n_hit), atomic_load(&n_miss), atomic_load(&n_par_max), s_ap.ahead, s_ap.hits, atomic_load(&n_merge), s_ap_waits, s_ap_giveups, made, rel);
    if (s_mode) {
        double worst = 0, over = 0; u32 n50 = 0, sk = 0; const double due = s_mode == M_FIGHT ? 26 : 16.6;
        for (u32 i = s_mode == M_FIGHT ? 20 : 1; i < s_np; i++) { const double ms = (s_pt[i] - s_pt[i - 1]) / 1e3; if (ms > worst) worst = ms; if (ms > due + 1.4) over += ms - due; if (ms > 50) n50++; if (s_pskip[i] != s_pskip[i - 1]) sk++; }
        printf("  longest frame %.0f ms, %u frames over 50 ms, %.0f ms lost in all, %u frames with something missing\n", worst, n50, over, sk);
    }
    return atomic_load(&s_bad) || atomic_load(&s_next) > atomic_load(&s_nw) || n_drawn + n_skip + n_drop_ok != (unsigned long)nd;
}
