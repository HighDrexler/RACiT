/* RACACIT_ZFREE (rsx_vulkan_backend.c, vk_eng_draw): passes that begin with a draw that does not test depth go without their
 * depth target, the scratch depth buffer in its place and undefined; a draw that tests depth starts the pass again with the real
 * one, and one without a depth target gets the scratch buffer cleared. Random draws of flat rectangles into colour targets of
 * several sizes, with and without a depth target, on a real driver, against the same rules in plain C, passes counted too.
 *   test_zfree [seed] [draws]; RACACIT_ZFREE=1: only passes without a depth target; 0: the old rules, whose scratch depth is
 *   undefined after a pass that did not test it, so NVIDIA differs from the model there (a fault of the old rules);  BENCH=n: n frames of 16 passes that need no depth */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef BACKEND
#define BACKEND "rsx_vulkan_backend.c"
#endif
#define VK_ZL_N 5u
#include BACKEND
static const char* const VS =
"struct VSInput { float4 a0:ATTR0; };\n"
"struct VSOutput { float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1; float4 fog:FOG;\n"
"    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7; };\n"
"cbuffer VPConst : register(b0) { float4 vp_c[512]; float4 vp_posscale; float4 vp_posoffset; };\n"
"VSOutput main(VSInput input) { VSOutput Out; Out.pos = float4(input.a0.xyz * vp_posscale.xyz, 1.0);\n"
"    Out.col0 = Out.col1 = Out.fog = Out.t0 = Out.t1 = Out.t2 = Out.t3 = Out.t4 = Out.t5 = Out.t6 = Out.t7 = (float4)0; return Out; }\n";
static const char* const PS =
"struct PSInput { float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1; float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3; float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7; };\n"
"cbuffer PSConstants : register(b1) { float4 fp_constants[1]; float4 fp_alpha; };\n"
"float4 main(PSInput input) : SV_TARGET { return fp_constants[0]; }\n";
static u32 rng; static u32 rnd(u32 n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }
#define NT 4
#define MW 320
#define MH 320
/* (no depth target with two power-of-two sides: that is a shadow map, which has its own rules) */
static const u16 SZ[NT][2] = { { 320, 176 }, { 320, 176 }, { 256, 240 }, { 160, 320 } };
static u32 T[NT], Z[NT], P[3]; static u32 mc[NT][MW * MH]; static float mz[NT][MW * MH], ms[MW * MH];   /* the model: colours, the depth targets (of targets 0 and 2), the scratch */
static u32 n_pass; static PFN_vkCmdBeginRenderPass real_begin;
static VKAPI_ATTR void VKAPI_CALL count_begin(VkCommandBuffer c, const VkRenderPassBeginInfo* i, VkSubpassContents s) { n_pass++; real_begin(c, i, s); }
static u8 cb[512 * 16 + 32];
static void setup(u32 w, u32 h) { vk_eng_bind_vs_constants(NULL, cb, sizeof cb); vk_eng_set_viewport(NULL, 0, 0, (float)w, (float)h); vk_eng_set_scissor(NULL, 0, 0, w, h); vk_eng_set_stencil_ref(NULL, 0);
    const u32 t[RSX_BE_MAX_TEXTURES] = { 0 }; rsx_be_sampler_desc sd[RSX_BE_MAX_TEXTURES]; memset(sd, 0, sizeof sd); vk_eng_bind_textures(NULL, t, sd, 0); }
static void quad(u32 t, u32 depth, u32 p, u32 x0, u32 y0, u32 x1, u32 y1, float z, const u8 c[4])
{
    const float W = SZ[t][0], H = SZ[t][1], l = x0 * 2.0f / W - 1.0f, r = x1 * 2.0f / W - 1.0f, a = 1.0f - y0 * 2.0f / H, b = 1.0f - y1 * 2.0f / H;
    const float v[6][4] = { { l, a, z, 1 }, { r, a, z, 1 }, { r, b, z, 1 }, { l, a, z, 1 }, { r, b, z, 1 }, { l, b, z, 1 } };
    const float pc[8] = { c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f };
    vk_eng_bind_targets(NULL, &T[t], 1, depth); vk_eng_bind_pipeline(NULL, P[p]); setup(SZ[t][0], SZ[t][1]); vk_eng_bind_ps_constants(NULL, pc, sizeof pc);
    vk_eng_draw(NULL, RSX_TOPOLOGY_TRIANGLES, v, 6, 16, NULL, 0);
}
int main(int argc, char** argv)
{
    const u32 seed = argc > 1 ? (u32)atoi(argv[1]) : 1, draws = argc > 2 ? (u32)atoi(argv[2]) : 3000; rng = 2463534242u ^ seed * 7919u;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (rsx_vulkan_backend_init(1280, 720, "test") || !s_bt.ready) { printf("no Vulkan\n"); return 2; }
    { const float one[4] = { 1, 1, 1, 0 }; memcpy(cb + 512 * 16, one, sizeof one); }
    rsx_vertex_layout_plan lp; rsx_vertex_layout_plan_init(&lp, 1u); rsx_be_render_state rs; memset(&rs, 0, sizeof rs); rs.color_mask = 0x01010101u;
    P[0] = vk_eng_pipeline_create(NULL, VS, PS, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1);
    rs.depth_test = 1; rs.depth_write = 1; rs.depth_func = 0x201; P[1] = vk_eng_pipeline_create(NULL, VS, PS, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1);
    rs.depth_write = 0; P[2] = vk_eng_pipeline_create(NULL, VS, PS, &rs, &lp, lp.stride, RSX_BE_FMT_R8G8B8A8, 1);
    if (!P[0] || !P[1] || !P[2]) { printf("no pipelines\n"); return 2; }
    if (getenv("BENCH")) {
        const int n = atoi(getenv("BENCH")); u32 full[2]; for (int k = 0; k < 2; k++) full[k] = vk_eng_color_target_create(NULL, RSX_BE_FMT_R8G8B8A8, 1440, 1056, NULL, 0);
        for (int rep = 0; rep < 2; rep++) for (int m = 0; m < 2; m++) {
            s_zfree = m; unsigned long long t0 = 0;
            for (int i = -10; i < n; i++) {
                if (i == 0) { pvkDeviceWaitIdle(s_vk.device); t0 = ps3_qpc_us(); }
                for (int k = 0; k < 8; k++) { const float v[6][4] = { { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, 1, 0, 1 } }; const float pc[8] = { 0.5f };
                    vk_eng_bind_targets(NULL, &full[k & 1], 1, 0); vk_eng_bind_pipeline(NULL, P[0]); setup(1440, 1056); vk_eng_bind_ps_constants(NULL, pc, sizeof pc); vk_eng_draw(NULL, RSX_TOPOLOGY_TRIANGLES, v, 6, 16, NULL, 0); }
                vk_bt_submit(0, VK_NULL_HANDLE, VK_NULL_HANDLE);
            }
            pvkDeviceWaitIdle(s_vk.device);
            if (rep) printf("RACACIT_ZFREE=%d: %.3f ms for 8 full-size passes\n", m, (double)(ps3_qpc_us() - t0) / 1000.0 / n);
        }
        return 0;
    }
    { const char* e = getenv("RACACIT_ZFREE"); s_zfree = e && *e ? atoi(e) : 2; }
    for (u32 t = 0; t < NT; t++) { u32* px = calloc(SZ[t][0] * SZ[t][1], 4); T[t] = vk_eng_color_target_create(NULL, RSX_BE_FMT_R8G8B8A8, SZ[t][0], SZ[t][1], px, SZ[t][0] * 4u); free(px); }
    for (u32 t = 0; t < NT; t += 2) { Z[t] = vk_eng_depth_target_create(NULL, SZ[t][0], SZ[t][1]); vk_eng_clear_depth_stencil(NULL, Z[t], RSX_BE_CLEAR_DEPTH, 1.0f, 0); }
    for (u32 i = 0; i < MW * MH; i++) mz[0][i] = mz[2][i] = ms[i] = 1.0f;
    u32 keep[NT] = { 0 }, idle = ~0u, splits = 0, spared = 0, cuts = 0;
    real_begin = pvkCmdBeginRenderPass; pvkCmdBeginRenderPass = count_begin; n_pass = 0;
    u32 want = 0, key = ~0u, open = 0, okw = 0, okh = 0, sw = 0, sh = 0, bad = 0, checks = 0, needed = 0, restarts = 0, cur = 0;
    for (u32 i = 0; i < draws; i++) {
        if (!rnd(6)) cur = rnd(NT);
        const u32 t = cur, real = !(t & 1) && (i / 40) % 3 != 0, p = rnd(3) ? (rnd(3) ? 0 : 1) : 2, w = SZ[t][0], h = SZ[t][1];
        u32 x0 = rnd(w), x1 = rnd(w + 1), y0 = rnd(h), y1 = rnd(h + 1); if (x0 > x1) { const u32 k = x0; x0 = x1; x1 = k; } if (y0 > y1) { const u32 k = y0; y0 = y1; y1 = k; }
        const float z = (float)rnd(17) / 16.0f; const u8 c[4] = { (u8)rnd(256), (u8)rnd(256), (u8)rnd(256), (u8)rnd(256) };
        const u32 ep = (u32)s_bt.epoch, fresh = key == ~0u;
        quad(t, real ? Z[t] : 0, p, x0, y0, x1, y1, z, c);
        const int cut = (u32)s_bt.epoch != ep && !fresh;     /* the batch was full: handed to the GPU inside this draw, so a new pass */
        /* the model */
        int on = real;                                /* does the pass have the real depth target? */
        if (real && s_zfree > 1) {
            if (p) { if (open && idle == t && key == t * 2) { keep[t] = 5; idle = ~0u; splits++; } }
            else if (key != t * 2 + 1) { if (keep[t]) keep[t]--; else { on = 0; idle = t; spared++; } }
        }
        const int need = !on && p != 0; const u32 k = t * 2 + on;
        if (!on && (sw < w || sh < h)) { if (sw < w) sw = w; if (sh < h) sh = h; okw = sw; okh = sh; key = ~0u; for (u32 q = 0; q < MW * MH; q++) ms[q] = 1.0f; }
        if (cut && key != ~0u) { key = ~0u; cuts++; }
        if (key != k || (open && need)) {
            restarts += key == k; key = k; open = 0; want++;
            if (!on && p == 0) {
                if (s_zfree) { open = 1; okw = okh = 0; }
                else for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) ms[y * MW + x] = 1.0f;
            } else if (need && (w > okw || h > okh)) { okw = w; okh = h; needed++; for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) ms[y * MW + x] = 1.0f; }
        }
        float* D = on ? mz[t] : ms; u32 col; memcpy(&col, c, 4);
        for (u32 y = y0; y < y1; y++) for (u32 x = x0; x < x1; x++) { const u32 q = y * MW + x; if (p && !(z < D[q])) continue; mc[t][q] = col; if (p == 1) D[q] = z; }
        if (!rnd(30) || i + 1 == draws) {
            for (u32 a = (i + 1 == draws ? 0 : t); a < (i + 1 == draws ? NT : t + 1); a++) {
                static u8 px[MW * MH * 4]; const u32 aw = SZ[a][0], ah = SZ[a][1]; u32 wrong = 0;
                if (vk_eng_readback(NULL, T[a], 0, 0, aw, ah, px, aw * 4u)) { printf("read-back failed\n"); return 2; }
                for (u32 y = 0; y < ah; y++) for (u32 x = 0; x < aw; x++) wrong += memcmp(px + (y * aw + x) * 4, &mc[a][y * MW + x], 4) != 0;
                checks++; if (wrong) { if (bad++ < 5) printf("BAD draw %u target %u: %u pixels wrong\n", i, a, wrong); for (u32 y = 0; y < ah; y++) memcpy(&mc[a][y * MW], px + y * aw * 4, aw * 4); }
            }
            key = ~0u;
        }
    }
    printf("RACACIT_ZFREE=%d: %u draws, %u pictures checked, %u wrong; %llu passes left it undefined, %u had to clear it (%llu), %u passes started again for that; %u passes, %u expected; %u draws without their depth target, %u passes split for it (%llu); %u batches full\n", s_zfree, draws, checks, bad, s_zfree_n, needed, s_zfree_back, restarts, n_pass, want, spared, splits, s_zfree_split, cuts);
    rsx_vulkan_backend_shutdown();
    return bad || s_zfree_back != needed || n_pass != want || splits != s_zfree_split ? 1 : 0;
}
