/* 0.5.8 (RACACIT_DEPTH_DIRECT): reads of a depth target in place against reads through a copy, on a real Vulkan
 * driver and through the real queue (rsx_be_proxy.c). One random script -- depth targets of the game's sizes drawn,
 * cleared, blitted and released, read as colour (eng_zdepth_as_color) and with a depth format, filtered -- runs with
 * copies and again in place; every read ends in a colour target that is read back, and both runs must give the same
 * pixels. No window. Built by t_zd/mk.sh.
 * usage: test_depth_direct SEED STEPS   (RACACIT_RES_SCALE as the game's) */
#ifndef ENGINE
#define ENGINE "rsx_draw_engine.c"
#endif
#include ENGINE
#include <math.h>
extern int rsx_vulkan_backend_init(u32 width, u32 height, const char* title);
extern void rsx_vulkan_backend_shutdown(void);

static u32 rng; static u32 rnd(u32 n) { rng = rng * 1664525u + 1013904223u; return (rng >> 8) % n; }
static const char* const PS_FLAT =
"struct PSInput { float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1; float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
"    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7; };\n"
"float4 main(PSInput input) : SV_TARGET { return float4(0.25, 0.5, 0.75, 1.0); }\n";
/* A shadow compare's fetch: filtered, wrapped as the sampler says, every channel used; 24 bits of it kept. */
static const char* const PS_READ =
"struct PSInput { float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1; float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
"    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7; };\n"
"Texture2D    rsx_tex[16] : register(t0);\n"
"SamplerState rsx_samp[16] : register(s0);\n"
"cbuffer PSConstants : register(b1) { float4 fp_constants[1]; float4 fp_alpha; };\n"
"float4 main(PSInput input) : SV_TARGET {\n"
"    float4 d = rsx_tex[0].Sample(rsx_samp[0], input.position.xy * fp_constants[0].xy + fp_constants[0].zw);\n"
"    uint z = min((uint)round(saturate((d.x + d.y + d.z) / 3.0) * 16777215.0), 16777215u);\n"
"    return float4((float)((z >> 16) & 255u), (float)((z >> 8) & 255u), (float)(z & 255u), d.w * 255.0) / 255.0;\n"
"}\n";
static u32 p_guard, p_flat[4], p_read;                 /* depth func LESS / ALWAYS, the same without colour (a shadow map's) */
static u32 s_ctex, s_cw, s_ch;                /* the colour target of the depth passes */
static u8 vcb[ENG_VP_CB_BYTES];

static void common(u32 w, u32 h)
{
    g.be->bind_vs_constants(g.be->user, vcb, ENG_VP_CB_BYTES);
    g.be->set_viewport(g.be->user, 0, 0, (float)w, (float)h);
    g.be->set_scissor(g.be->user, 0, 0, w, h);
    g.be->set_stencil_ref(g.be->user, 0);
}
static void no_tex(void)
{
    u32 t[RSX_BE_MAX_TEXTURES] = {0}; rsx_be_sampler_desc s[RSX_BE_MAX_TEXTURES]; memset(s, 0, sizeof s);
    g.be->bind_textures(g.be->user, t, s, 0);
}
static void wrote(u32 slot)                    /* what sink_end_draw does after a depth write */
{
    eng_zdepth* z = &g.zdepths[slot];
    z->had_write = 1; z->snapshot_valid = 0; z->as_color_valid = 0; z->zview_valid = 0;
    z->last_write = ++g.surf_serial;
}
static u32 color_for(u32 w, u32 h)
{
    if (!s_ctex || s_cw < w || s_ch < h || s_cw != w || s_ch != h) {
        if (s_ctex) g.be->color_target_release(g.be->user, s_ctex);
        s_ctex = g.be->color_target_create(g.be->user, RSX_BE_FMT_R8G8B8A8, w, h, NULL, 0); s_cw = w; s_ch = h;
    }
    return s_ctex;
}
static void draw_depth(u32 slot, u32 w, u32 h, int n, u32 extra_tex)
{
    const u32 only = (g.zdepths[slot].offset >> 20) & 1u ? 2u : rnd(3) ? 2u : 0u;   /* half of them never with colour */
    u32 c = color_for(w, h);
    g.be->bind_targets(g.be->user, &c, 1, g.zdepths[slot].handle);
    g.be->bind_pipeline(g.be->user, p_flat[only + (rnd(4) == 0)]);
    common(w, h);
    if (extra_tex) {
        u32 t[RSX_BE_MAX_TEXTURES] = {0}; rsx_be_sampler_desc s[RSX_BE_MAX_TEXTURES]; memset(s, 0, sizeof s);
        t[0] = extra_tex; g.be->bind_textures(g.be->user, t, s, 1);
    } else no_tex();
    float v[64 * 3][4];
    if (n > 64) n = 64;
    for (int i = 0; i < n * 3; i++) {
        v[i][0] = (float)rnd(2400) / 1000.0f - 1.2f; v[i][1] = (float)rnd(2400) / 1000.0f - 1.2f;
        v[i][2] = (float)rnd(1000001) / 1000000.0f; v[i][3] = 1.0f;
    }
    g.be->draw(g.be->user, RSX_TOPOLOGY_TRIANGLES, v, (u32)n * 3, 16, NULL, 0);
    wrote(slot);
}
__attribute__((weak)) unsigned test_live_objects(void);
/* A shadow map read, then drawn with colour -- which moves it to the scene's scale, on another image -- and read
 * again with everything else as it was: the second picture is the new image's. */
static void demote_case(u32 step);
static u64 fnv(const u8* p, size_t n) { u64 h = 1469598103934665603ull; for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }

/* every read-back of a run, for the comparison */
typedef struct { u8* px; u32 w, h, kind, step; } shot;
static shot* S[2]; static u32 nS[2], capS[2];
static int s_run, s_trace; static u32 s_skip;   /* SKIP: 1 blits, 2 clears before draws, 4 clears alone, 8 as-colour, 16 filtered, 32 draws */
static void keep(u32 surf, u32 w, u32 h, u32 kind, u32 step)
{
    if (nS[s_run] == capS[s_run]) { capS[s_run] = capS[s_run] ? capS[s_run] * 2 : 256; S[s_run] = realloc(S[s_run], capS[s_run] * sizeof(shot)); }
    shot* x = &S[s_run][nS[s_run]++];
    *x = (shot){ malloc((size_t)w * h * 4u), w, h, kind, step };
    memset(x->px, 0xEE, (size_t)w * h * 4u);
    if (g.be->readback(g.be->user, surf, 0, 0, w, h, x->px, w * 4u)) { printf("readback failed (step %u)\n", step); exit(2); }
}
/* One read of a depth target into `out`, over the whole of it or its right half. */
static void read_into(u32 out, u32 ow, u32 oh, u32 slot, u32 w, u32 h, u32 step, int linear, u32 border, int half)
{
    const u32 t0 = eng_zdepth_read(slot, w, h);
    if (!t0) { printf("no depth texture (step %u)\n", step); exit(2); }
    g.be->bind_targets(g.be->user, &out, 1, 0);
    g.be->bind_pipeline(g.be->user, p_read);
    common(ow, oh);
    if (half) g.be->set_scissor(g.be->user, (int)(ow / 2u), 0, ow / 2u, oh);
    const float rs = g_rsx_res_scale, k = 1.0f + (float)rnd(100) / 400.0f;
    const float pc[8] = { k / ((float)ow * rs), k / ((float)oh * rs), -(float)rnd(100) / 900.0f, -(float)rnd(100) / 900.0f };
    g.be->bind_ps_constants(g.be->user, pc, sizeof pc);
    u32 t[RSX_BE_MAX_TEXTURES] = {0}; rsx_be_sampler_desc s[RSX_BE_MAX_TEXTURES]; memset(s, 0, sizeof s);
    t[0] = t0; s[0].min_linear = s[0].mag_linear = (u8)linear; s[0].wrap_s = s[0].wrap_t = s[0].wrap_r = border ? 4 : 3; s[0].border = border;
    g.be->bind_textures(g.be->user, t, s, 1);
    static const float quad[6][4] = { { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, 1, 0, 1 } };
    g.be->draw(g.be->user, RSX_TOPOLOGY_TRIANGLES, quad, 6, 16, NULL, 0);
}
/* again: the same target read a second time beside the first, with a clear of it (and nothing else that would end
 * the pass) in between: the second half must show the cleared depth, the first the old one. */
static void read_filtered(u32 slot, u32 w, u32 h, u32 step, int linear, u32 border, int again)
{
    const u32 ow = 160, oh = 96;
    u32 out = g.be->color_target_create(g.be->user, RSX_BE_FMT_R8G8B8A8, ow, oh, NULL, 0);
    read_into(out, ow, oh, slot, w, h, step, linear, border, 0);
    if (again) {
        g.be->clear_depth_stencil(g.be->user, g.zdepths[slot].handle, RSX_BE_CLEAR_DEPTH, (float)rnd(1001) / 1000.0f, 0); wrote(slot);
        read_into(out, ow, oh, slot, w, h, step, linear, border, 1);
    }
    keep(out, ow, oh, 1u + (u32)linear, step);
    g.be->color_target_release(g.be->user, out);
}

/* the game's sizes: {pass w, h} -- the scene in its larger buffer, shadow maps with their own */
static const u32 SZ[][2] = { { 960, 704 }, { 480, 352 }, { 512, 512 }, { 256, 256 }, { 608, 608 }, { 1024, 1024 }, { 64, 64 }, { 512, 256 }, { 1280, 720 } };
#define NZ 6u
static u32 zsize[NZ];
static void script(u32 seed, u32 steps)
{
    rng = seed * 7919u + 13u;
    for (u32 i = 0; i < NZ; i++) zsize[i] = 0xFFFFFFFFu;
    for (u32 st = 0; st < steps; st++) {
        const u32 i = rnd(NZ), op = rnd(16);
        if (zsize[i] == 0xFFFFFFFFu || rnd(40) == 0) zsize[i] = rnd(sizeof SZ / sizeof SZ[0]);   /* another size at the address */
        const u32 w = SZ[zsize[i]][0], h = SZ[zsize[i]][1];
        const u32 slot = eng_zdepth_get(0, 0x100000u * (i + 1u), w, h);
        if (slot == ENG_INVALID) { printf("no depth target\n"); exit(2); }
        eng_zdepth* z = &g.zdepths[slot];
        if (s_trace) printf("  [%d] step %u slot %u (target %u) %ux%u op %u%s\n", s_run, st, i, z->handle, w, h, op, z->had_write ? "" : " first");
        if (op < 6 || !z->had_write) {
            if (rnd(2)) { const float cv = (float)rnd(1001) / 1000.0f; g.be->bind_targets(g.be->user, (u32[]){ color_for(w, h) }, 1, z->handle);
                          if (!(s_skip & 2u)) g.be->clear_depth_stencil(g.be->user, z->handle, RSX_BE_CLEAR_DEPTH, cv, 0); wrote(slot); }
            draw_depth(slot, w, h, 1 + (int)rnd(40), 0);
        } else if (op < 8) {
            const float cv = (float)rnd(1001) / 1000.0f;
            if (!(s_skip & 4u)) g.be->clear_depth_stencil(g.be->user, z->handle, RSX_BE_CLEAR_DEPTH, cv, 0); wrote(slot);
        } else if (op < 12) {
            if (s_skip & 8u) { (void)rnd(2); continue; }
            const u32 ac = eng_zdepth_as_color(slot);
            if (!ac) { printf("no as-colour (step %u)\n", st); exit(2); }
            if (rnd(2)) keep(ac, w, h, 0, st);
        } else if (op < 15) {
            const u32 rw = rnd(6) ? w : 512, rh = rnd(6) ? h : 512;       /* sometimes read as another size */
            read_filtered(slot, rw, rh, st, (int)rnd(2), rnd(3) ? 0 : 0xFFFFFFFFu, rnd(3) == 0);
        } else if (g.be->blit) {
            const u32 j = rnd(NZ);
            if (j != i && zsize[j] != 0xFFFFFFFFu) {
                const u32 w2 = SZ[zsize[j]][0], h2 = SZ[zsize[j]][1], s2 = eng_zdepth_get(0, 0x100000u * (j + 1u), w2, h2);
                if (!(s_skip & 1u) && g.zdepths[s2].had_write && g.zdepths[s2].handle != g.zdepths[slot].handle) {
                    g.be->blit(g.be->user, g.zdepths[s2].handle, 0, 0, w2, h2, g.zdepths[slot].handle, 0, 0, w, h); wrote(slot);
                }
            }
        }
        if (rnd(12) == 0) g.frames++;
    }
    for (u32 i = 0; i < NZ; i++) if (zsize[i] != 0xFFFFFFFFu) {          /* all of them, at the end */
        const u32 w = SZ[zsize[i]][0], h = SZ[zsize[i]][1], slot = eng_zdepth_get(0, 0x100000u * (i + 1u), w, h);
        if (!g.zdepths[slot].had_write) continue;
        keep(eng_zdepth_as_color(slot), w, h, 0, 1000000u + i); read_filtered(slot, w, h, 1000000u + i, 1, 0, 0);
    }
}
static void drop_all(void)                    /* both runs start with nothing */
{
    for (u32 i = 0; i < g.n_zdepths; i++) {
        eng_zdepth* z = &g.zdepths[i];
        if (z->handle) g.be->depth_target_release(g.be->user, z->handle);
        if (z->as_color) g.be->color_target_release(g.be->user, z->as_color);
        if (z->as_color_spare) g.be->color_target_release(g.be->user, z->as_color_spare);
        memset(z, 0, sizeof *z);
    }
    g.n_zdepths = 0; g.addr_dirty = 1; g.bind_epoch++;
}

static void demote_case(u32 step)
{
    const u32 w = 256, h = 256, slot = eng_zdepth_get(0, 0x1100000u, w, h);   /* its address: depth only at first */
    eng_zdepth* z = &g.zdepths[slot];
    color_for(w, h);
    g.be->clear_depth_stencil(g.be->user, z->handle, RSX_BE_CLEAR_DEPTH, 0.9f, 0); wrote(slot);
    draw_depth(slot, w, h, 12, 0);
    (void)eng_zdepth_as_color(slot);
    z->offset ^= 0x100000u;                                                    /* now with colour (draw_depth's rule), */
    for (int k = 0; k < 3; k++) draw_depth(slot, w, h, 9, 0);                  /* one of three at least */
    z->offset ^= 0x100000u;
    keep(eng_zdepth_as_color(slot), w, h, 0, step);
    g.be->depth_target_release(g.be->user, z->handle); g.be->color_target_release(g.be->user, z->as_color);
    z->handle = 0; z->as_color = 0; z->w = z->h = 0; z->had_write = 0; g.addr_dirty = 1; g.bind_epoch++;
}

int main(int argc, char** argv)
{
    const u32 seed = argc > 1 ? (u32)atoi(argv[1]) : 1, steps = argc > 2 ? (u32)atoi(argv[2]) : 400;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (rsx_vulkan_backend_init(1280, 720, "test")) { printf("no Vulkan\n"); return 2; }
    if (!g.be) { printf("no engine backend\n"); return 2; }
    const unsigned how = g_rsx_depth_direct;
    s_trace = getenv("TRACE") != NULL; s_skip = getenv("SKIP") ? (u32)atoi(getenv("SKIP")) : 0u;
    { const float one[4] = { 1, 1, 1, 0 }; memcpy(vcb + RSX_DSP_NUM_CONSTANTS * 16u, one, sizeof one); }
    rsx_vertex_layout_plan lp; rsx_vertex_layout_plan_init(&lp, 1u);
    rsx_be_render_state rs; memset(&rs, 0, sizeof rs);
    rs.color_mask = 0x01010101u;
    p_read = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, PS_READ, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
    rs.depth_test = 1; rs.depth_write = 1; rs.depth_func = 0x201;       /* LESS */
    p_flat[0] = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, PS_FLAT, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
    rs.depth_func = 0x207;                                             /* ALWAYS */
    p_flat[1] = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, PS_FLAT, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
    p_guard = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, kEngDepthAsColorPS, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
    rs.color_mask = 0;
    p_flat[3] = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, PS_FLAT, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
    rs.depth_func = 0x201;
    p_flat[2] = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, PS_FLAT, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
    if (!p_read || !p_flat[0] || !p_flat[1] || !p_flat[2] || !p_flat[3]) { printf("no pipelines\n"); return 2; }
    if (getenv("BENCH")) {   /* a frame's worth: the scene's depth drawn and read as colour twice, a shadow map drawn and filtered */
        extern unsigned long long ps3_qpc_us(void); const int n = atoi(getenv("BENCH"));
        for (int rep = 0; rep < 3; rep++) for (int m = 0; m < 3; m++) {
            g_rsx_depth_direct = m == 1 ? how : 0; rng = 77;
            u32 out = g.be->color_target_create(g.be->user, RSX_BE_FMT_R8G8B8A8, 960, 704, NULL, 0); u8 px[4];
            unsigned long long t0 = 0;
            for (int i = -10; i < n; i++) {
                if (i == 0) { g.be->readback(g.be->user, out, 0, 0, 1, 1, px, 4); t0 = ps3_qpc_us(); }
                for (int k = 0; k < 2; k++) {
                    const u32 a = eng_zdepth_get(0, 0x100000u, 960, 704); draw_depth(a, 960, 704, 4, 0);
                    if (m < 2) (void)eng_zdepth_as_color(a);
                }
                const u32 b = eng_zdepth_get(0, 0x300000u, 512, 512); draw_depth(b, 512, 512, 4, 0);
                if (m < 2) read_into(out, 960, 704, b, 512, 512, 0, 1, 0, 0);
            }
            g.be->readback(g.be->user, out, 0, 0, 1, 1, px, 4);
            if (rep) printf("%s %.3f ms a frame\n", m == 0 ? "copies  " : m == 1 ? "in place" : "no reads", (double)(ps3_qpc_us() - t0) / 1000.0 / n);
            g.be->color_target_release(g.be->user, out);
        }
        rsx_vulkan_backend_shutdown(); return 0;
    }
    u32 live[2] = { 0, 0 };
    u64 reads[2], snaps[2];
    for (s_run = 0; s_run < 2; s_run++) {
        g_rsx_depth_direct = getenv("FLAG_ONLY") ? 0 : s_run || getenv("BOTH") ? how : 0;
        s_zview_reads = s_snap_builds = 0;
        script(seed, steps);
        for (u32 k = 0; k < 4; k++) demote_case(2000000u + k);
        reads[s_run] = s_zview_reads; snaps[s_run] = s_snap_builds;
        drop_all();
        g.be->color_target_release(g.be->user, s_ctex); s_ctex = 0;
        g.be->readback(g.be->user, 0, 0, 0, 1, 1, vcb + 16, 4);   /* the queue is empty now */
        if (test_live_objects) live[s_run] = test_live_objects();
    }
    u32 bad = 0, badf = 0, n0 = 0, n1 = 0, n2 = 0; u32 worst = 0; u64 h = 0, off = 0, flat = 0;
    if (nS[0] != nS[1]) { printf("the runs differ in length: %u %u\n", nS[0], nS[1]); return 1; }
    for (u32 i = 0; i < nS[0]; i++) {
        const shot *a = &S[0][i], *b = &S[1][i];
        if (a->w != b->w || a->h != b->h || a->kind != b->kind) { printf("shot %u: another shape\n", i); return 1; }
        const size_t n = (size_t)a->w * a->h;
        if (a->kind == 0) n0++; else if (a->kind == 1) n1++; else n2++;
        h ^= fnv(a->px, n * 4u);
        { size_t k = 1; while (k < n && !memcmp(a->px, a->px + k * 4, 4)) k++; if (k == n) flat++; }
        if (a->kind < 2) {                               /* texels: bit for bit */
            size_t d = 0, first = 0; for (size_t k = 0; k < n; k++) if (memcmp(a->px + k * 4, b->px + k * 4, 4)) { if (!d) first = k; d++; }
            if (d && bad++ < 6) printf("BAD step %u kind %u %ux%u: %zu pixels differ, first (%zu,%zu): %02X%02X%02X%02X / %02X%02X%02X%02X\n", a->step, a->kind,
                a->w, a->h, d, first % a->w, first / a->w, a->px[first*4], a->px[first*4+1], a->px[first*4+2], a->px[first*4+3],
                b->px[first*4], b->px[first*4+1], b->px[first*4+2], b->px[first*4+3]);
        } else {                                         /* filtered: the largest difference in 2^-24 steps */
            u32 w_ = 0; for (size_t k = 0; k < n; k++) {
                const u8 *p = a->px + k * 4, *q = b->px + k * 4;
                const int va = p[0] << 16 | p[1] << 8 | p[2], vb = q[0] << 16 | q[1] << 8 | q[2]; const u32 d = (u32)abs(va - vb);
                if (d) off++;
                if (p[3] != q[3]) w_ = 0xFFFFFF; if (d > w_) w_ = d; }
            if (w_ > worst) worst = w_;
            if (w_ > 4096u && badf++ < 6) printf("BADF step %u %ux%u: off by %u/2^24\n", a->step, a->w, a->h, w_);
        }
    }
    printf("seed %u: in place %u (level %u): %u as-colour, %u point, %u filtered compared; bad %u, filtered bad %u (largest %u/2^24, %llu pixels); "
           "one-colour pictures %llu; copies %llu -> %llu, in place %llu -> %llu; hash %016llx\n",
           seed, how != 0, how, n0, n1, n2, bad, badf, worst, (unsigned long long)off, (unsigned long long)flat,
           (unsigned long long)snaps[0], (unsigned long long)snaps[1], (unsigned long long)reads[0], (unsigned long long)reads[1], (unsigned long long)h);

    if (live[0] != live[1]) { printf("objects left: %u with copies, %u in place\n", live[0], live[1]); bad++; }
    if (getenv("SHOW")) printf("objects left %u / %u\n", live[0], live[1]);
    if (flat * 2u > nS[0]) { printf("most pictures are one colour: nothing is drawn, nothing is tested\n"); bad++; }

    /* A draw that reads the depth it has bound: a copy, as before (vk_eng_zview_guard). The game's own
     * route never does this; the picture must still be the target's content before the draw. */
    if (how && !getenv("NO_GUARD")) {
        g_rsx_depth_direct = how; rng = 5;
        const u32 slot = eng_zdepth_get(0, 0x100000u, 512, 512);
        g.be->clear_depth_stencil(g.be->user, g.zdepths[slot].handle, RSX_BE_CLEAR_DEPTH, 0.5f, 0); wrote(slot);
        draw_depth(slot, 512, 512, 20, 0);
        const u32 before = eng_zdepth_as_color(slot); u8* p0 = malloc(512 * 512 * 4); u8* p1 = malloc(512 * 512 * 4);
        g.be->readback(g.be->user, before, 0, 0, 512, 512, p0, 2048);
        const u32 dv = eng_zdepth_direct(slot, 2u);
        u32 out = g.be->color_target_create(g.be->user, RSX_BE_FMT_R8G8B8A8, 512, 512, NULL, 0);
        g.be->bind_targets(g.be->user, &out, 1, g.zdepths[slot].handle);
        g.be->bind_pipeline(g.be->user, p_guard); common(512, 512);   /* writes 0 over all of the depth it reads */
        const float w_ = 1.0f / (float)(u32)(512.0f * g_rsx_res_scale + 0.5f), pc[8] = { w_, w_ };
        g.be->bind_ps_constants(g.be->user, pc, sizeof pc);
        u32 t[RSX_BE_MAX_TEXTURES] = {0}; rsx_be_sampler_desc s[RSX_BE_MAX_TEXTURES]; memset(s, 0, sizeof s);
        t[0] = dv; g.be->bind_textures(g.be->user, t, s, 1);
        static const float quad[6][4] = { { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, 1, 0, 1 } };
        g.be->draw(g.be->user, RSX_TOPOLOGY_TRIANGLES, quad, 6, 16, NULL, 0);
        g.be->readback(g.be->user, out, 0, 0, 512, 512, p1, 2048);
        const int same = !memcmp(p0, p1, 512 * 512 * 4);
        printf("read while bound: %s\n", same ? "same picture" : "DIFFERS");
        if (!same) bad++;
    }
    if (getenv("SHOW")) {
        extern void rsx_vulkan_engine_stats_report(void); rsx_vulkan_engine_stats_report();
        for (u32 i = 0; i < nS[0] && i < 40; i++) { const shot* a = &S[0][i]; printf("shot %u kind %u step %u %ux%u:", i, a->kind, a->step, a->w, a->h);
            for (u32 k = 0; k < 6; k++) { const u8* p = a->px + 4 * (size_t)((a->h / 7 * (k + 1)) * a->w + a->w / 7 * (k + 1)); printf(" %02X%02X%02X%02X", p[0], p[1], p[2], p[3]); } printf("\n"); }
    }
    rsx_vulkan_backend_shutdown();
    printf(bad || badf ? "FAILED\n" : "ok\n");
    return bad || badf ? 1 : 0;
}
