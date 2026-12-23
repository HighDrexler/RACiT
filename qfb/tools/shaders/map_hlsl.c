/* map_hlsl.c - offline check of the RSX translators (2026-12-15): every record of a pipeline map -> HLSL files, made from
 * the EBOOT.elf on disk by the current rsx_vp/fp_decompiler.c. Mirrors rsx_pipemap.inc map_regen except the alpha-test
 * pass and saturate-alpha (so ~1 in 5 fragment texts differ from the game's). Developer only: the output is translated
 * game shaders, never shipped. Build (C:\msvc env):
 *   clang-cl /O2 -w /I ps3recomp\libs\video /I ps3recomp\include tools\shaders\map_hlsl.c
 *            ps3recomp\libs\video\rsx_fp_decompiler.c ps3recomp\libs\video\rsx_vp_decompiler.c /Fe:map_hlsl.exe
 *   map_hlsl MAP.bin EBOOT.elf OUTDIR      (RSX_FP_REGS48=1 / RSX_VP_MUL_SCALAR=1 = the old text, for A/B)
 * Time the results with out\qfb\shaderlab\fxc_time.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "rsx_fp_decompiler.h"
#include "rsx_vp_decompiler.h"

static uint8_t* rd(const char* p, size_t* n)
{
    FILE* f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = (uint8_t*)malloc(*n); if (fread(b, 1, *n, f) != *n) { free(b); b = NULL; } fclose(f); return b;
}
static uint64_t be(const uint8_t* p, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = (v << 8) | p[i]; return v; }
static uint8_t* g_elf; static size_t g_elfn;
static const uint8_t* va2p(uint32_t va, uint32_t n)
{
    const uint64_t phoff = be(g_elf + 0x20, 8); const int phes = (int)be(g_elf + 0x36, 2), phn = (int)be(g_elf + 0x38, 2);
    for (int i = 0; i < phn; i++) {
        const uint8_t* ph = g_elf + phoff + (size_t)i * phes;
        if (be(ph, 4) != 1) continue;
        const uint64_t off = be(ph + 8, 8), v = be(ph + 16, 8), fsz = be(ph + 32, 8);
        if (va >= v && va + n <= v + fsz) return g_elf + off + (va - v);
    }
    return NULL;
}
typedef struct { uint64_t key, vp_fnv, fp_struct, vs_text, ps_text;
    uint32_t vp_addr, vp_instrs, fp_addr, fp_size, fp_ctrl, cube_mask, vtex_mask, vp_bb;
    uint32_t shadow_mask, unnorm_mask, texop_mask, ssr_cfg, ssr_axis; float ssr_minup;
    uint32_t stride, rt_fmt, rt_count, pad;
    uint8_t shadow_funcs[16]; uint32_t unnorm_dim[16][2]; uint32_t texel_ops[16]; } head;

int main(int argc, char** argv)
{
    if (argc < 4) return 2;
    size_t mn; uint8_t* m = rd(argv[1], &mn); g_elf = rd(argv[2], &g_elfn);
    if (!m || !g_elf) { fprintf(stderr, "read failed\n"); return 1; }
    const uint32_t sz_rec = *(uint32_t*)(m + 8), sz_rs = *(uint32_t*)(m + 12);
    static char vsb[1 << 20], psb[1 << 20]; int nv = 0, nf = 0, bad = 0;
    for (size_t off = 32; off + sz_rec <= mn; off += sz_rec) {
        head r; memcpy(&r, m + off, sizeof r);
        const uint32_t layout_mask = *(uint32_t*)(m + off + 320 + sz_rs);
        const uint32_t vb = r.vp_instrs * 16u;
        const uint8_t* vg = va2p(r.vp_addr, vb); const uint8_t* fg = va2p(r.fp_addr, r.fp_size);
        if (!vg || !fg) { bad++; continue; }
        uint8_t* vh = (uint8_t*)malloc(vb);
        for (uint32_t i = 0; i < vb; i += 4) { uint32_t w = (uint32_t)be(vg + i, 4); memcpy(vh + i, &w, 4); }
        rsx_vp_set_branch_bits(r.vp_bb);
        int vi = rsx_vp_decompile_compact_ex(vh, vb, r.vtex_mask, layout_mask, vsb, sizeof vsb);
        rsx_vp_set_branch_bits(0); free(vh);
        rsx_fp_set_shadow_units(r.shadow_mask, r.shadow_funcs);
        rsx_fp_set_unnorm_units(r.unnorm_mask, (const u32 (*)[2])r.unnorm_dim);
        rsx_fp_set_texel_ops(r.texop_mask ? r.texel_ops : NULL);
        rsx_fp_set_wpos_flip(1);
        rsx_fp_set_ssr((int)((r.ssr_cfg >> 8) & 0xFFu), (int)(r.ssr_cfg & 0xFFu));
        u32 nc = 0;
        int fi = rsx_fp_decompile_buffered_ex(fg, r.fp_size, r.fp_ctrl, r.cube_mask, psb, sizeof psb, &nc);
        rsx_fp_set_ssr(-1, -1); rsx_fp_set_shadow_units(0, NULL); rsx_fp_set_unnorm_units(0, NULL); rsx_fp_set_texel_ops(NULL); rsx_fp_set_wpos_flip(0);
        if (vi <= 0 || fi <= 0) { bad++; continue; }
        char p[600];
        snprintf(p, sizeof p, "%s/vp_%08x_%x.hlsl", argv[3], r.vp_addr, r.vp_bb ^ (layout_mask << 12) ^ r.vtex_mask);
        FILE* f = fopen(p, "wb"); if (f) { fputs(vsb, f); fclose(f); nv++; }
        snprintf(p, sizeof p, "%s/fp_%016llx.hlsl", argv[3], (unsigned long long)r.key);
        f = fopen(p, "wb"); if (f) { fputs(psb, f); fclose(f); nf++; }
    }
    printf("records ok: vp files %d fp files %d, failed %d\n", nv, nf, bad);
    return 0;
}
