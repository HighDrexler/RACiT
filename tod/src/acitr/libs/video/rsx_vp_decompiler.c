/*
 * ps3recomp - RSX Vertex Program (NV40 ISA) -> HLSL decompiler
 *
 * See rsx_vp_decompiler.h. The 4-word instruction encoding (D0..D3 fields,
 * source operand layout, opcode numbers) follows the public NV40 vertex
 * program layout as documented in the NV_vertex_program3 extension spec and
 * the envytools rnndb; RPCS3 was consulted as a READ-ONLY semantics oracle
 * for the field positions and the dest-write rules (no code copied).
 *
 * Field facts used (verified against the oracle 2026-07-03):
 *   D0: mask_w/z/y/x pairs [2:9] are the CC swizzle, cond [10:12],
 *       cond_test_enable [13], dst_tmp [15:20], src0/1/2_abs [21:23],
 *       addr_reg_sel [24], saturate [26], vec_result [30]
 *   D1: src0h [0:7], input_src [8:11], const_src [12:21],
 *       vec_opcode [22:26], sca_opcode [27:31]
 *   D2: src2h [0:5], src1 [6:22], src0l [23:31]
 *   D3: end [0], index_const [1], dst [2:6], sca_dst_tmp [7:12],
 *       vec_writemask w/z/y/x [13:16], sca_writemask w/z/y/x [17:20],
 *       src2l [21:31]
 *   SRC (17 bits): reg_type [0:1] (1 = temp, 2 = input, 3 = constant),
 *       tmp_src [2:7], swz w/z/y/x [8:15] (2 bits each), neg [16]
 *   Dest rules: the VEC result goes to output o[D3.dst] when D0.vec_result
 *       (dst 0x1F = none) AND to temp r[D0.dst_tmp] (0x3F = none); the SCA
 *       result goes to o[D3.dst] when !D0.vec_result, else to
 *       r[D3.sca_dst_tmp]. The SCA unit reads SRC2.
 *   VEC ADD reads src0 + src2 (not src1).
 *   Output register map: o0 = HPOS, o1 = COL0, o2 = COL1, o3/o4 = back-face
 *       colors, o5.x = FOG, o6 = point size / TEX9, o7..o14 = TEX0..7,
 *       o15 = TEX8. Unwritten outputs default to (0,0,0,1).
 */
#include "rsx_vp_decompiler.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static int s_vp_ieee = -1;   /* RACACIT_VP_IEEE (rsx_vp_decompile's multiply and output forms) */
#include "rsx_shader_scalar.h"

/* ---- little-endian word read (RPCS3-capture native order) --------------- */
static u32 rd_le(const u8* p)
{ return (u32)p[0] | ((u32)p[1]<<8) | ((u32)p[2]<<16) | ((u32)p[3]<<24); }

/* ---- opcode names ------------------------------------------------------ */
const char* rsx_vp_vec_name(u32 op)
{
    static const char* n[] = {"NOP","MOV","MUL","ADD","MAD","DP3","DPH","DP4",
        "DST","MIN","MAX","SLT","SGE","ARL","FRC","FLR","SEQ","SFL","SGT","SLE",
        "SNE","STR","SSG","?","?","TXL"};
    return op < 26 ? n[op] : "?";
}
const char* rsx_vp_sca_name(u32 op)
{
    static const char* n[] = {"NOP","MOV","RCP","RCC","RSQ","EXP","LOG","LIT",
        "BRA","BRI","CAL","CLI","RET","LG2","EX2","SIN","COS","BRB","CLB","PSH","POP"};
    return op < 21 ? n[op] : "?";
}

u32 rsx_vp_program_size_instrs(const u8* ucode, u32 max_bytes)
{
    if (!ucode) return 0;
    u32 off = 0, instrs = 0;
    while (off + 16 <= max_bytes) {
        u32 d3 = rd_le(ucode + off + 12);
        instrs++;
        off += 16;
        if (d3 & 1u) return instrs;   /* D3.end */
    }
    return 0;
}

/* ---- output appender --------------------------------------------------- */
typedef struct { char* p; u32 cap; u32 len; int overflow; } Out;
/* Exact (Dot2) dot products in every program, or only where they reach the
 * position. Apple: the slice by default (RSX_VP_EXACT_DOTS=1 keeps every dot
 * exact). Elsewhere: every dot exact, the shader text unchanged, unless
 * RSX_VP_EXACT_DOTS=0 turns the slice on. */
/* Android: no exact dot and no `precise` by default -- the vertex programs as every
 * Android build up to v113-android.50 wrote them. Measured on the Thor (Adreno 740,
 * Great Clock e, 13.0k draws a frame, v121-android.53): plain 43.5 fps with 2 ms of GPU
 * waits a frame; exact only where a dot reaches the position 36.3 fps with 13 ms. Slower
 * phone GPUs lose more. RSX_VP_EXACT_DOTS=0 turns the position slice on (the far-distance
 * depth fighting public PR #29 fixed), =1 makes every dot exact. */
static int vp_plain_dots(void)
{
#if defined(__ANDROID__)
    static int v = -1;
    if (v < 0) { const char* e = getenv("RSX_VP_EXACT_DOTS"); v = !(e && (*e == '0' || *e == '1')); }
    return v;
#else
    return 0;
#endif
}

static int vp_all_exact_dots(void)
{
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("RSX_VP_EXACT_DOTS");
#if defined(__APPLE__) || defined(__ANDROID__)
        /* Android: a phone GPU, and every dot exact made each DP3/DP4 ~10x the ALU; the slice
         * keeps the position (what the z-fighting was) exact. v113-android.52. */
        v = e && *e == '1';
#else
        v = !(e && *e == '0');
#endif
    }
    return v;
}

/* Apple: no `precise` (SPIR-V NoContraction) in the vertex programs.
 * SPIRV-Cross, inside MoltenVK, implements it by calling an optnone helper
 * (spvFAdd/spvFSub/spvFMul) for every add, subtract and multiply -- a median
 * of 260 calls per vertex program in A Crack in Time -- and those calls were
 * most of the GPU's frame. The exact dots (vp_dot3/vp_dot4) stay exact
 * without it on Apple GPUs: the product error is an explicit fma (mad), and
 * Metal's compiler neither fused p + a*b nor reordered the TwoSum terms in
 * any math mode (checked on 1M cases where fusing would change the sum,
 * fast, relaxed and safe). RSX_VP_PRECISE=1 keeps `precise`. */
static int vp_keep_precise(void)
{
#if defined(__APPLE__)
    static int k = -1;
    if (k < 0) { const char* e = getenv("RSX_VP_PRECISE"); k = e && *e == '1'; }
    return k;
#else
    return !vp_plain_dots();
#endif
}

static void emit(Out* o, const char* s)
{
    if (!vp_keep_precise() && strstr(s, "precise ")) {
        for (const char* q = s; *q; ) {
            if (!strncmp(q, "precise ", 8)) { q += 8; continue; }
            if (o->len + 2 > o->cap) { o->overflow = 1; return; }
            o->p[o->len++] = *q++;
        }
        o->p[o->len] = '\0';
        return;
    }
    u32 n = (u32)strlen(s);
    if (o->len + n + 1 > o->cap) { o->overflow = 1; return; }
    memcpy(o->p + o->len, s, n); o->len += n; o->p[o->len] = '\0';
}

/* ---- source operand ---------------------------------------------------- */
static const char SWZ[4] = {'x','y','z','w'};

/* Build the HLSL expression for one 17-bit source field.
 * reg_type: 1 = temp r[], 2 = input v[], 3 = constant vp_c[]. */
static void emit_src(u32 src, int is_abs, u32 input_src, u32 const_src,
                     int index_const, u32 addr_sel, u32 addr_swz,
                     char* buf, u32 bufsz)
{
    u32 reg_type = src & 3;
    u32 tmp_src  = (src >> 2) & 0x3F;
    u32 sw = (src >> 8) & 3, sz = (src >> 10) & 3;
    u32 sy = (src >> 12) & 3, sx = (src >> 14) & 3;
    int neg = (src >> 16) & 1;

    char base[64];
    switch (reg_type) {
    case 2:  snprintf(base, sizeof(base), "v[%u]", input_src & 15); break;
    case 3:
        if (index_const)
            snprintf(base, sizeof(base), "vp_c[(%uu + a%u.%c) & 511u]",
                     const_src, addr_sel & 1, SWZ[addr_swz & 3]);
        else
            snprintf(base, sizeof(base), "vp_c[%u]", const_src & 511);
        break;
    default: snprintf(base, sizeof(base), "r[%u]", tmp_src & 31); break;
    }

    char swz[8];
    swz[0]='.'; swz[1]=SWZ[sx]; swz[2]=SWZ[sy]; swz[3]=SWZ[sz]; swz[4]=SWZ[sw]; swz[5]='\0';

    const char* pre = neg ? "-" : "";
    if (is_abs) snprintf(buf, bufsz, "%sabs(%s)%s", pre, base, swz);
    else        snprintf(buf, bufsz, "%s(%s)%s", pre, base, swz);
}

/* writemask string from 4 bits (x,y,z,w order) -> "xyzw" subset */
static void mask_str(int mx,int my,int mz,int mw, char* m)
{
    int i=0;
    if (mx) m[i++]='x';
    if (my) m[i++]='y';
    if (mz) m[i++]='z';
    if (mw) m[i++]='w';
    m[i]='\0';
}

/* Emit "    dst.mask = _v.mask;" (skips when mask empty). */
static void emit_store(Out* b, const char* dst_fmt, u32 idx, const char* m)
{
    if (!m[0]) return;
    char line[96];
    char dst[32];
    snprintf(dst, sizeof(dst), dst_fmt, idx);
    snprintf(line, sizeof(line), "        %s.%s = _v.%s;\n", dst, m, m);
    emit(b, line);
}

/* ---- flow control -------------------------------------------------------- */
/* The transform program memory holds 544 slots (RSX_DSP_VP_INSTR), not 512:
 * a branch target or block leader past slot 511 must still open a block.
 * RACiT keeps a larger bound (1024): a 532-instruction program in A Crack in
 * Time lost its block openers at 512, and the bound only sizes tables. */
#define RSX_VP_MAX_INSTR 1024

static u32 s_vp_branch_base = 0;   /* VP slot the program being decompiled starts at */
void rsx_vp_set_branch_base(u32 start_slot) { s_vp_branch_base = start_slot; }

static u32 s_vp_branch_bits = 0;   /* SET_TRANSFORM_BRANCH_BITS, tested by BRB/CLB */
void rsx_vp_set_branch_bits(u32 bits) { s_vp_branch_bits = bits; }

int rsx_vp_last_loops = 0;
u8 rsx_vp_raw_code[16];

/* 0.2.0.29: the decode of a raw input (rsx_vp_raw_code), as rsx_vertex_compact.c converts it. Unsigned
 * integer inputs of the component size, read in memory order: a 32-bit word arrives byte-swapped, a 16-bit
 * one too. unorm8, snorm16 and cmp32 divide through rsx_qdiv: the CPU's quotient bit for bit, not a GPU division. */
static void vp_raw_expr(char* out, size_t n, u32 attr, u8 code)
{
    static const char comp[4] = { 'x', 'y', 'z', 'w' };
    const u32 type = code & 15u, size = code >> 4;
    char c[4][64];
    for (u32 i = 0; i < 4u; i++) {
        if (i >= size) { snprintf(c[i], sizeof c[i], i == 3u ? "1.0" : "0.0"); continue; }
        switch (type) {
        case 2: snprintf(c[i], sizeof c[i], "asfloat(rsx_bs32(input.a%u.%c))", attr, comp[i]); break;   /* FLOAT */
        case 3: snprintf(c[i], sizeof c[i], "rsx_h2f(rsx_bs16(input.a%u.%c))", attr, comp[i]); break;   /* HALF */
        case 4: snprintf(c[i], sizeof c[i], "rsx_u8f(input.a%u.%c)", attr, comp[i]); break;              /* UNORM8 */
        case 5: snprintf(c[i], sizeof c[i], "rsx_s16f(input.a%u.%c)", attr, comp[i]); break;             /* SINT16 */
        case 7: snprintf(c[i], sizeof c[i], "(float)input.a%u.%c", attr, comp[i]); break;               /* UINT8 */
        case 1: snprintf(c[i], sizeof c[i], "rsx_sn16(input.a%u.%c)", attr, comp[i]); break;            /* SNORM16 */
        default: snprintf(c[i], sizeof c[i], i == 3u ? "1.0" : "0.0"); break;
        }
    }
    if (type == 6u) { snprintf(out, n, "    v[%u]=rsx_cmp(input.a%u.x);\n", attr, attr); return; }   /* CMP32: x, y, z, 1 */
    snprintf(out, n, "    v[%u]=float4(%s, %s, %s, %s);\n", attr, c[0], c[1], c[2], c[3]);
}

/* v121-android.63: the most rounds the block state machine of a program that CAN loop gets (a
 * reachable backward branch or call). It was 16384 for every branching program. A Crack in Time's only
 * such programs are the 544-slot uber programs with their two light loops on (branch bits 15/16): a
 * round per light, a handful of rounds in all. The Thor's GPU hangs in the Agorian Arena fights (kgsl
 * "GPU hang detected", 0.35-0.55 s frozen frames, 5 in the owner's 2026-11-17 fight, 2 in the .58 one)
 * leave those loops as the only unbounded work in any recorded shader (no fragment program loops; FP
 * LOOP/REP are capped at 255 by their encoding). A loop that never meets its exit -- loop constants
 * that are not what the program expects -- now stops after this many rounds instead of 16384 per vertex.
 * Programs whose loops are unreachable keep their old text (the 16384 bound, never reached: one round),
 * so their shader-cache entries stay valid. RACACIT_VP_ROUNDS=<n> sets it; 16384 = the old text. */
static int vp_loop_rounds(void)
{
    static int r = -1;
    if (r < 0) {
        const char* e = getenv("RACACIT_VP_ROUNDS");
        r = (e && *e) ? atoi(e) : 256;
        if (r < 8) r = 8;
        if (r > 16384) r = 16384;
    }
    return r;
}

int rsx_vp_uses_branch_bits(const u8* ucode, u32 max_bytes)
{
    if (!ucode) return 0;
    for (u32 off = 0; off + 16 <= max_bytes; off += 16) {
        const u32 sca_op = (rd_le(ucode + off + 4) >> 27) & 0x1Fu;
        if (sca_op == 0x11 || sca_op == 0x12) return 1;   /* BRB, CLB */
        if (rd_le(ucode + off + 12) & 1u) break;          /* D3.end */
    }
    return 0;
}

/* BRA BRI CAL CLI RET BRB CLB (scalar opcodes). */
static int vp_is_flow(u32 sca_op)
{
    return sca_op == 0x08 || sca_op == 0x09 || sca_op == 0x0A || sca_op == 0x0B ||
           sca_op == 0x0C || sca_op == 0x11 || sca_op == 0x12;
}

/* Branch target (NV40 layout, RPCS3 as oracle): D0[23] << 9 | D2[0:5] << 3 |
 * D3[29:31], an absolute VP slot; made relative to the program start. */
static u32 vp_branch_target(u32 d0, u32 d2, u32 d3)
{
    const u32 t = (((d0 >> 23) & 1u) << 9) | ((d2 & 0x3Fu) << 3) | ((d3 >> 29) & 7u);
    return t >= s_vp_branch_base ? t - s_vp_branch_base : t;
}

/* Condition-code state for one instruction (D0). The NV40 VP has two CC
 * registers; a write under cond-test lands only in the components whose
 * CC component (through the D0 CC swizzle) compares true against zero.
 * cond: 0 = never, 1 LT, 2 EQ, 3 LE, 4 GT, 5 NE, 6 GE, 7 = always. */
typedef struct { int test; u32 cond, sel; char swz[4]; } CondCtx;

/* Emit the store, predicated per component when a cond test is active. */
static void emit_store_cc(Out* b, const char* dst_fmt, u32 idx, const char* m, const CondCtx* cc)
{
    if (!cc->test) { emit_store(b, dst_fmt, idx, m); return; }
    if (cc->cond == 0) return;                      /* FL: never writes */
    static const char* cmp[8] = { 0, "<", "==", "<=", ">", "!=", ">=", 0 };
    char dst[32];
    snprintf(dst, sizeof(dst), dst_fmt, idx);
    for (const char* c = m; *c; c++) {
        const int ci = (*c == 'x') ? 0 : (*c == 'y') ? 1 : (*c == 'z') ? 2 : 3;
        char line[160];
        snprintf(line, sizeof(line), "        if (cc[%u].%c %s 0.0) %s.%c = _v.%c;\n",
                 cc->sel, cc->swz[ci], cmp[cc->cond], dst, *c, *c);
        emit(b, line);
    }
}

static u32 vec_source_use(u32 op, int* exact)
{
    switch (op) {
    case 0x00: return 0;       /* NOP */
    case 0x01: return 1u;      /* src0 */
    case 0x02: return 3u;      /* src0, src1 */
    case 0x03: return 5u;      /* src0, src2 */
    case 0x04: return 7u;      /* src0, src1, src2 */
    case 0x05: case 0x06: case 0x07: case 0x08:
    case 0x09: case 0x0A: case 0x0B: case 0x0C:
    case 0x10: case 0x12: case 0x13: case 0x14:
        return 3u;             /* src0, src1 */
    case 0x0D: case 0x0E: case 0x0F: case 0x16: case 0x19:
        return 1u;             /* src0 */
    case 0x11: case 0x15:
        return 0;              /* source-independent constants */
    default:
        *exact = 0;
        return 0;
    }
}

static u32 sca_source_use(u32 op, int* exact)
{
    switch (op) {
    case 0x00:
        return 0;
    case 0x01: case 0x02: case 0x03: case 0x04:
    case 0x05: case 0x06: case 0x07:
    case 0x0D: case 0x0E: case 0x0F: case 0x10:
        return 4u;             /* scalar ALU reads src2 */
    default:
        /* Flow control and currently unsupported scalar opcodes make a
         * narrowed data-flow result unsafe. */
        *exact = 0;
        return 0;
    }
}

int rsx_vp_analyze_inputs(const u8* ucode, u32 max_bytes,
                          rsx_vp_input_analysis* analysis)
{
    if (!ucode || !analysis) return -1;
    analysis->input_mask = 0;
    analysis->exact = 1;
    u32 off = 0;
    int instrs = 0;
    int ended = 0;
    while (off + 16 <= max_bytes) {
        const u32 d1 = rd_le(ucode + off + 4);
        const u32 d2 = rd_le(ucode + off + 8);
        const u32 d3 = rd_le(ucode + off + 12);
        off += 16;
        instrs++;

        const u32 vec_op = (d1 >> 22) & 0x1F;
        const u32 sca_op = (d1 >> 27) & 0x1F;
        const u32 input_src = (d1 >> 8) & 0xF;
        const u32 src0 = ((d2 >> 23) & 0x1FF) | ((d1 & 0xFF) << 9);
        const u32 src1 = (d2 >> 6) & 0x1FFFF;
        const u32 src2 = ((d3 >> 21) & 0x7FF) | ((d2 & 0x3F) << 11);
        const u32 sources[3] = {src0, src1, src2};
        const int vec_writes = ((d3 >> 13) & 0xFu) != 0;
        const int sca_writes = ((d3 >> 17) & 0xFu) != 0;
        u32 use = 0;
        if (vec_writes && vec_op)
            use |= vec_source_use(vec_op, &analysis->exact);
        if (sca_writes && sca_op)
            use |= sca_source_use(sca_op, &analysis->exact);
        for (u32 source = 0; source < 3; source++)
            if ((use & (1u << source)) && (sources[source] & 3u) == 2u)
                analysis->input_mask |= 1u << input_src;

        if (d3 & 1u) {
            ended = 1;
            break;
        }
    }
    if (!ended) {
        analysis->input_mask = 0xFFFFu;
        analysis->exact = 0;
        return -1;
    }
    if (!analysis->exact)
        analysis->input_mask = 0xFFFFu;
    return instrs;
}

static int rsx_vp_decompile_impl(
    const u8* ucode, u32 max_bytes, u32 vtex_mask, int compact_inputs,
    u32 input_mask, char* out, u32 out_size);

int rsx_vp_decompile(const u8* ucode, u32 max_bytes, char* out, u32 out_size)
{
    return rsx_vp_decompile_ex(ucode, max_bytes, 0u, out, out_size);
}

int rsx_vp_decompile_ex(const u8* ucode, u32 max_bytes, u32 vtex_mask,
                        char* out, u32 out_size)
{
    return rsx_vp_decompile_impl(
        ucode, max_bytes, vtex_mask, 0, 0xFFFFu, out, out_size);
}

int rsx_vp_decompile_compact_ex(
    const u8* ucode, u32 max_bytes, u32 vtex_mask, u32 input_mask,
    char* out, u32 out_size)
{
    rsx_vp_input_analysis analysis;
    if (rsx_vp_analyze_inputs(ucode, max_bytes, &analysis) < 0 ||
        !analysis.exact ||
        (analysis.input_mask & ~(input_mask & 0xFFFFu)) != 0)
        input_mask = 0xFFFFu;
    else
        input_mask = analysis.input_mask;
    return rsx_vp_decompile_impl(
        ucode, max_bytes, vtex_mask, 1, input_mask, out, out_size);
}

static int rsx_vp_decompile_impl(
    const u8* ucode, u32 max_bytes, u32 vtex_mask, int compact_inputs,
    u32 input_mask, char* out, u32 out_size)
{
    rsx_vp_last_loops = 0;
    if (!ucode || !out || out_size < 256) return -1;

    /* Body is built first, preamble/epilogue wrap it. */
    static char body[192 * 1024];
    Out b = { body, sizeof(body), 0, 0 };
    body[0] = '\0';

    int n_cond_skipped = 0, n_flow_skipped = 0;

    /* Flow control (BRI/CAL/CLI/RET...). It carries no write mask, so it was
     * dropped and every block ran straight through: a lit shader that
     * branches around its lighting when lighting is off (@20 -> 134 on
     * cc.y == 0 in Tornado Outbreak's UI/particle shader) zeroed its colour
     * and summed no lights -- black text, black smoke, black leaves.
     *
     * A branching program is emitted as a block state machine: leaders are
     * the entry, every branch target and the instruction after every branch;
     * each block is "if (_pc == N) { ... _pc = next-or-target; }" inside a
     * bounded loop, with a small call stack for CAL/RET. Branch-free programs
     * are emitted exactly as before. Targets are VP slot addresses; the slot
     * the program starts at comes from rsx_vp_set_branch_base(). */
    static u8 leader[RSX_VP_MAX_INSTR + 1];
    memset(leader, 0, sizeof leader);
    int has_flow = 0;
    /* v121-android.59: a branch that can be taken backward, or a call/return, needs the _pc loop;
     * without either, the blocks (emitted in ascending order) run in one pass. */
    int flow_back = 0, flow_call = 0;
    /* v113-android.52: the program's length. A branch to it or past it -- "skip to the end", or the
     * fall-through of a flow op that is the last instruction -- named no block, so the state machine
     * below found nothing to run and spun all 16384 rounds for every vertex. On the Thor that was a
     * GPU hang the driver had to recover (kgsl "GPU hang detected", 0.3-1 s frozen frames; 9 in the
     * owner's 2026-11-16 session). Such a destination now ends the program (_pc = -1). */
    int prog_len = RSX_VP_MAX_INSTR;
    {
        u32 o2 = 0; int k = 0;
        while (o2 + 16 <= max_bytes && k < RSX_VP_MAX_INSTR) {
            const u32 e0 = rd_le(ucode + o2), e1 = rd_le(ucode + o2 + 4);
            const u32 e2 = rd_le(ucode + o2 + 8), e3 = rd_le(ucode + o2 + 12);
            const u32 so = (e1 >> 27) & 0x1F;
            if (vp_is_flow(so)) {
                has_flow = 1;
                const u32 t = vp_branch_target(e0, e2, e3);
                if (t < RSX_VP_MAX_INSTR) leader[t] = 1;
                leader[k + 1] = 1;
            }
            k++; o2 += 16;
            if (e3 & 1u) break;
        }
        leader[0] = 1;
        prog_len = k;
    }
    /* v121-android.59: which instructions can run, following only branches that can be taken
     * (cond 0 never, a BRB/CLB whose branch bit disagrees never; cond 7 with the bit agreeing
     * always). A Crack in Time's 544-slot uber programs loop only in paths their branch bits
     * switch off; without a reachable backward branch or call they run in one pass. */
    static u8 reach[RSX_VP_MAX_INSTR + 1];
    memset(reach, 0, sizeof reach);
    if (has_flow) {
        static int stack[RSX_VP_MAX_INSTR + 1];
        int sp = 0;
        stack[sp++] = 0; reach[0] = 1;
        while (sp > 0) {
            const int i = stack[--sp];
            if (i < 0 || i >= prog_len) continue;
            const u8* p = ucode + (u32)i * 16u;
            const u32 e0 = rd_le(p), e1 = rd_le(p + 4), e2 = rd_le(p + 8), e3 = rd_le(p + 12);
            const u32 so = (e1 >> 27) & 0x1F;
            int succ[2], ns = 0;
            if (vp_is_flow(so)) {
                const u32 cnd = (e0 >> 10) & 7;
                int can = cnd != 0, must = cnd == 7;
                if (so == 0x11 || so == 0x12) {
                    const u32 bi_ = (e3 >> 23) & 31u, want_ = (e3 >> 28) & 1u;
                    /* RPCS3's rule, as the translation below (Windows v130): the branch bit alone
                     * decides, the condition code is ignored. */
                    can = must = ((s_vp_branch_bits >> bi_) & 1u) == want_;
                }
                const int t = (int)vp_branch_target(e0, e2, e3);
                if (can) {
                    if (so == 0x0A || so == 0x0B || so == 0x0C || so == 0x12) flow_call = 1;
                    else if (t <= i) flow_back = 1;
                    if (t < prog_len) succ[ns++] = t;
                }
                if (!must && !(e3 & 1u)) succ[ns++] = i + 1;
                if (so == 0x0C && can) { /* RET: the caller's next instruction; the loop handles it */ }
            } else if (!(e3 & 1u)) succ[ns++] = i + 1;
            for (int s = 0; s < ns; s++)
                if (succ[s] < prog_len && !reach[succ[s]]) { reach[succ[s]] = 1; stack[sp++] = succ[s]; }
        }
    }
    rsx_vp_last_loops = has_flow && (flow_back || flow_call);
    /* Which DP3/DPH/DP4 need the exact (Dot2) form. The exactness is there
     * for the position: depth z-fought where world coordinates are large (see
     * vp_dot4). A dot that never reaches o[0] -- lighting, texture
     * coordinates, colours -- gets the plain sum of the same products (0*x
     * rule kept), about a tenth of the work. A backward slice from the writes
     * to o[0] over the temps; programs with flow control or condition codes
     * keep the exact form everywhere. On by default on Apple only (measured
     * there); elsewhere RSX_VP_EXACT_DOTS=0 turns it on -- off, the shader
     * text is exactly what it was, so no shader cache is invalidated.
     * RSX_VP_EXACT_DOTS=1 keeps the exact form everywhere on Apple too. */
    static u8 exact_dot[RSX_VP_MAX_INSTR + 1];
    memset(exact_dot, 1, sizeof exact_dot);
    {
        const int all_exact = vp_all_exact_dots();
        u32 rd[RSX_VP_MAX_INSTR][2], vt[RSX_VP_MAX_INSTR], st[RSX_VP_MAX_INSTR];
        u8 vpos[RSX_VP_MAX_INSTR], spos[RSX_VP_MAX_INSTR], vfull[RSX_VP_MAX_INSTR], sfull[RSX_VP_MAX_INSTR];
        int n = 0, simple = !has_flow && !all_exact, sees_pos = 0;
        u32 o2 = 0;
        while (simple && o2 + 16 <= max_bytes && n < RSX_VP_MAX_INSTR) {
            const u32 e0 = rd_le(ucode + o2), e1 = rd_le(ucode + o2 + 4);
            const u32 e2 = rd_le(ucode + o2 + 8), e3 = rd_le(ucode + o2 + 12);
            o2 += 16;
            if (((e0 >> 13) & 1) || ((e0 >> 14) & 1)) { simple = 0; break; }   /* CC test / update */
            const u32 vop = (e1 >> 22) & 0x1F, sop = (e1 >> 27) & 0x1F;
            const int vm = (e3 >> 13) & 0xF, sm = (e3 >> 17) & 0xF;
            const u32 sr0 = ((e2 >> 23) & 0x1FF) | ((e1 & 0xFF) << 9), sr1 = (e2 >> 6) & 0x1FFFF;
            const u32 sr2 = ((e3 >> 21) & 0x7FF) | ((e2 & 0x3F) << 11);
            const u32 dout = (e3 >> 2) & 0x1F, dtmp = (e0 >> 15) & 0x3F, stmp = (e3 >> 7) & 0x3F;
            const int vres = (e0 >> 30) & 1;
            #define TMPBIT(sr) ((((sr) & 3u) <= 1u) ? (1u << (((sr) >> 2) & 31u)) : 0u)
            const int von = vm && vop != 0, son = sm && sop != 0;
            rd[n][0] = von ? (TMPBIT(sr0) | TMPBIT(sr1) | TMPBIT(sr2)) : 0u;
            rd[n][1] = son ? TMPBIT(sr2) : 0u;
            #undef TMPBIT
            vt[n] = (von && dtmp != 0x3F) ? (dtmp & 31u) : 32u;
            st[n] = (son && stmp != 0x3F) ? (stmp & 31u) : 32u;
            vpos[n] = von && vres && dout != 0x1F && (dout & 15u) == 0;
            spos[n] = son && !vres && dout != 0x1F && (dout & 15u) == 0;
            vfull[n] = vm == 0xF; sfull[n] = sm == 0xF;
            sees_pos |= vpos[n] | spos[n];
            n++;
            if (e3 & 1u) break;
        }
        if (vp_plain_dots()) memset(exact_dot, 0, sizeof exact_dot);
        if (!vp_plain_dots() && simple && sees_pos) {
            u32 need = 0;
            for (int i = n - 1; i >= 0; i--) {
                const int vneed = vpos[i] || (vt[i] < 32u && ((need >> vt[i]) & 1u));
                const int sneed = spos[i] || (st[i] < 32u && ((need >> st[i]) & 1u));
                exact_dot[i] = (u8)vneed;
                if (vt[i] < 32u && vfull[i]) need &= ~(1u << vt[i]);
                if (st[i] < 32u && sfull[i] && st[i] != vt[i]) need &= ~(1u << st[i]);
                if (vneed) need |= rd[i][0];
                if (sneed) need |= rd[i][1];
            }
        }
    }
    int block_open = 0;
    /* RSX_VP_SINGLE_PASS: the reachability pass below (one pass, dead blocks cut). Off in .61-.65
     * (GPU-neutral in Space Sector 3, no fight); ON again by default from v121-android.66 (0.1.0): in
     * the Fongoid battle (out/thor_ab_20261108 run.sh) the looping form gave 4-7 kgsl "GPU hang
     * detected" a minute -- the combat full stalls, 0.35-0.55 s each, the owner's Agorian Arena
     * fights had 9-13 -- and this form 0 (h65_single). RACACIT_GPU_EXP=1 (3 vertices a draw) also
     * gave 0 and EXP=2 (no pixels) 7: vertex work, the 544-slot uber programs' block loop.
     * RSX_VP_SINGLE_PASS=0 = the looping form for every branching program. */
    static int single_env = -1;
    if (single_env < 0) { const char* e = getenv("RSX_VP_SINGLE_PASS"); single_env = !(e && *e == '0'); }
    const int single = has_flow && single_env && !flow_back && !flow_call;
    /* A block nothing can reach is cut from the text (dead_from: where it began); not with
     * calls, whose returns the reachability walk does not follow. */
    long dead_from = -1;

    u32 off = 0; int instrs = 0;
    while (off + 16 <= max_bytes) {
        u32 d0 = rd_le(ucode+off+0), d1 = rd_le(ucode+off+4);
        u32 d2 = rd_le(ucode+off+8), d3 = rd_le(ucode+off+12);
        if (has_flow && instrs < RSX_VP_MAX_INSTR && leader[instrs]) {
            char line[64];
            if (block_open) {
                snprintf(line, sizeof line, "        _pc = %d;\n    }\n", instrs);
                emit(&b, line);
            }
            if (dead_from >= 0) { b.len = (u32)dead_from; b.p[b.len] = '\0'; dead_from = -1; }
            if (single_env && !flow_call && !reach[instrs]) dead_from = (long)b.len;
            snprintf(line, sizeof line, "    if (_pc == %d) {\n", instrs);
            emit(&b, line);
            block_open = 1;
        }
        off += 16; instrs++;

        u32 vec_op = (d1 >> 22) & 0x1F;
        u32 sca_op = (d1 >> 27) & 0x1F;
        u32 input_src = (d1 >> 8) & 0xF;
        u32 const_src = (d1 >> 12) & 0x3FF;
        int index_const = (d3 >> 1) & 1;

        /* assemble the three 17-bit source fields */
        u32 src0 = ((d2 >> 23) & 0x1FF) | ((d1 & 0xFF) << 9);
        u32 src1 = (d2 >> 6) & 0x1FFFF;
        u32 src2 = ((d3 >> 21) & 0x7FF) | ((d2 & 0x3F) << 11);
        int a0 = (d0 >> 21) & 1, a1 = (d0 >> 22) & 1, a2 = (d0 >> 23) & 1;
        u32 addr_sel = (d0 >> 24) & 1;
        u32 addr_swz = d0 & 3;
        int saturate = (d0 >> 26) & 1;
        int cond_test = (d0 >> 13) & 1;
        u32 cond = (d0 >> 10) & 7;

        char A[96], B[96], C[96];
        emit_src(src0, a0, input_src, const_src, index_const, addr_sel, addr_swz, A, sizeof(A));
        emit_src(src1, a1, input_src, const_src, index_const, addr_sel, addr_swz, B, sizeof(B));
        emit_src(src2, a2, input_src, const_src, index_const, addr_sel, addr_swz, C, sizeof(C));

        u32 dst_tmp     = (d0 >> 15) & 0x3F;
        u32 dst_out     = (d3 >> 2) & 0x1F;
        u32 sca_dst_tmp = (d3 >> 7) & 0x3F;
        int vec_result  = (d0 >> 30) & 1;

        int vmx=(d3>>16)&1, vmy=(d3>>15)&1, vmz=(d3>>14)&1, vmw=(d3>>13)&1;
        int smx=(d3>>20)&1, smy=(d3>>19)&1, smz=(d3>>18)&1, smw=(d3>>17)&1;

        /* Condition codes (D0: CC swizzle [2:9], cond [10:12], test [13],
         * update-enable [14] and [29], CC register select [25]). They were
         * not modeled: every predicated write ran unconditionally and every
         * CC-only write was dropped. Tornado Outbreak's UI shader replaces
         * the vertex colour with a material constant under a CC test, so its
         * text took that constant's alpha of 0 and the alpha test discarded
         * every glyph. */
        CondCtx cc = { cond_test && cond != 7, cond, (d0 >> 25) & 1, {0} };
        cc.swz[0] = SWZ[(d0 >> 8) & 3]; cc.swz[1] = SWZ[(d0 >> 6) & 3];
        cc.swz[2] = SWZ[(d0 >> 4) & 3]; cc.swz[3] = SWZ[(d0 >> 2) & 3];
        const int cc_update = ((d0 >> 14) & 1) && ((d0 >> 29) & 1);
        if (cc.test) n_cond_skipped++;

        /* ---- vector ALU ---- */
        if ((vmx|vmy|vmz|vmw) && vec_op != 0x00) {
            char rhs[512];
            int handled = 1;
            switch (vec_op) {
            case 0x01: snprintf(rhs,sizeof rhs,"%s",A); break;                 /* MOV */
            case 0x02: snprintf(rhs,sizeof rhs,"vp_mul((%s),(%s))",A,B); break;  /* MUL */
            case 0x03: snprintf(rhs,sizeof rhs,"(%s)+(%s)",A,C); break;        /* ADD: src0 + src2 */
            case 0x04: snprintf(rhs,sizeof rhs,"vp_mul((%s),(%s))+(%s)",A,B,C); break; /* MAD */
            case 0x05: snprintf(rhs,sizeof rhs,"%s((%s),(%s))",exact_dot[instrs-1]?"vp_dot3":"vp_dot3f",A,B); break; /* DP3 */
            case 0x06: snprintf(rhs,sizeof rhs,"%s(float4((%s).xyz,1.0),(%s))",exact_dot[instrs-1]?"vp_dot4":"vp_dot4f",A,B); break; /* DPH: dot3 + b.w */
            case 0x07: snprintf(rhs,sizeof rhs,"%s((%s),(%s))",exact_dot[instrs-1]?"vp_dot4":"vp_dot4f",A,B); break; /* DP4 */
            case 0x08: snprintf(rhs,sizeof rhs,"float4(1,(%s).y*(%s).y,(%s).z,(%s).w)",A,B,A,B); break; /* DST */
            case 0x09: snprintf(rhs,sizeof rhs,"min((%s),(%s))",A,B); break;   /* MIN */
            case 0x0A: snprintf(rhs,sizeof rhs,"max((%s),(%s))",A,B); break;   /* MAX */
            case 0x0B: snprintf(rhs,sizeof rhs,"(float4)((%s)<(%s))",A,B); break;  /* SLT */
            case 0x0C: snprintf(rhs,sizeof rhs,"(float4)((%s)>=(%s))",A,B); break; /* SGE */
            case 0x0E: snprintf(rhs,sizeof rhs,"frac(%s)",A); break;           /* FRC */
            case 0x0F: snprintf(rhs,sizeof rhs,"floor(%s)",A); break;          /* FLR */
            case 0x10: snprintf(rhs,sizeof rhs,"(float4)((%s)==(%s))",A,B); break; /* SEQ */
            case 0x11: snprintf(rhs,sizeof rhs,"(float4)0"); break;            /* SFL */
            case 0x12: snprintf(rhs,sizeof rhs,"(float4)((%s)>(%s))",A,B); break;  /* SGT */
            case 0x13: snprintf(rhs,sizeof rhs,"(float4)((%s)<=(%s))",A,B); break; /* SLE */
            case 0x14: snprintf(rhs,sizeof rhs,"(float4)((%s)!=(%s))",A,B); break; /* SNE */
            case 0x15: snprintf(rhs,sizeof rhs,"float4(1,1,1,1)"); break;      /* STR */
            case 0x16: snprintf(rhs,sizeof rhs,"sign(%s)",A); break;           /* SSG */
            case 0x19: {
                const u32 tex_unit = (d2 >> 8) & 3u;
                if ((vtex_mask >> tex_unit) & 1u)
                    snprintf(rhs, sizeof rhs,
                        "rsx_vtex%u.SampleLevel(rsx_vsamp%u, (%s).xy, 0.0)",
                        tex_unit, tex_unit, A);
                else
                    snprintf(rhs, sizeof rhs, "float4(0,0,0,0)");
                break;
            }
            case 0x0D: /* ARL: address register load, rounds down */
                if (vmx|vmy|vmz|vmw) {
                    char m[6]; mask_str(vmx,vmy,vmz,vmw,m);
                    char line[256];
                    snprintf(line,sizeof line,
                        "    { int4 _a = (int4)floor(%s); a%u.%s = _a.%s; }\n",
                        A, addr_sel, m, m);
                    emit(&b, line);
                }
                handled = 0;
                break;
            default:
                n_flow_skipped++;
                emit(&b, "    /* TODO: unhandled VP vec op */\n");
                handled = 0;
                break;
            }

            if (handled) {
                char m[6]; mask_str(vmx,vmy,vmz,vmw,m);
                char line[600];
                snprintf(line,sizeof line,"    { precise float4 _v = (float4)(%s);%s\n",
                         rhs, saturate ? " _v = saturate(_v);" : "");
                emit(&b, line);
                if (vec_result && dst_out != 0x1F)
                    emit_store_cc(&b, "o[%u]", dst_out & 15, m, &cc);
                if (dst_tmp != 0x3F)
                    emit_store_cc(&b, "r[%u]", dst_tmp & 31, m, &cc);
                if (cc_update)
                    emit_store_cc(&b, "cc[%u]", cc.sel, m, &cc);
                emit(&b, "    }\n");
            }
        }

        /* Flow control has no write mask, so the ALU path below skips it
         * silently. Mark it, with the decoded target, so a dump shows where a
         * program branches. */
        char flow_term[256] = "";
        if (vp_is_flow(sca_op)) {
            const u32 tgt = vp_branch_target(d0, d2, d3);
            char line[160];
            snprintf(line, sizeof line, "    /* FLOW %s @%d -> %u cond=%u test=%d swz=%c%c%c%c */\n",
                     rsx_vp_sca_name(sca_op), instrs - 1, tgt, cond, cond_test,
                     SWZ[(d0 >> 8) & 3], SWZ[(d0 >> 6) & 3], SWZ[(d0 >> 4) & 3], SWZ[(d0 >> 2) & 3]);
            emit(&b, line);
            /* The condition applies whether or not cond_test is set: every
             * branch in these programs has test=0 with a real cond. */
            static const char* cmp[8] = { 0, "<", "==", "<=", ">", "!=", ">=", 0 };
            char c[48];
            if (cond == 7)      snprintf(c, sizeof c, "true");
            else if (cond == 0) snprintf(c, sizeof c, "false");
            else snprintf(c, sizeof c, "(cc[%u].%c %s 0.0)", (d0 >> 25) & 1,
                          SWZ[(d0 >> 8) & 3], cmp[cond]);
            /* A destination at or past the end ends the program (see prog_len). */
            const int next = instrs < prog_len ? instrs : -1;
            const int tgt_i = (int)tgt < prog_len ? (int)tgt : -1;
            if (tgt_i < 0 || next < 0) {
                static int said;
                if (said < 8 && tgt_i < 0) {
                    said++;
                    fprintf(stderr, "[rsx vp] %s @%d branches to %u, past the program's end (%d): ends it there\n",
                            rsx_vp_sca_name(sca_op), instrs - 1, tgt, prog_len);
                }
            }
            if (sca_op == 0x09 || sca_op == 0x08)          /* BRI, BRA */
                snprintf(flow_term, sizeof flow_term, "        _pc = %s ? %d : %d;\n", c, tgt_i, next);
            else if (sca_op == 0x0A || sca_op == 0x0B)     /* CAL, CLI */
                snprintf(flow_term, sizeof flow_term,
                         "        if (%s) { _cs[_csp] = %d; _csp = min(_csp + 1, 7); _pc = %d; } else _pc = %d;\n",
                         c, next, tgt_i, next);
            else if (sca_op == 0x0C)                       /* RET */
                snprintf(flow_term, sizeof flow_term,
                         "        if (%s) { if (_csp > 0) { _csp--; _pc = _cs[_csp]; } else _pc = -1; } else _pc = %d;\n",
                         c, next);
            else {                                         /* BRB, CLB */
                /* A boolean branch tests bit D3[23:27] of the transform
                 * branch bits against D3[28] and ignores the CC condition
                 * (RPCS3's GetOptionalBranchCond). The bits are baked in:
                 * the caller keys the program on them. */
                const u32 bit = (s_vp_branch_bits >> ((d3 >> 23) & 0x1Fu)) & 1u;
                const int taken = bit == ((d3 >> 28) & 1u);
                if (!taken)
                    snprintf(flow_term, sizeof flow_term, "        _pc = %d;\n", next);
                else if (sca_op == 0x11)   /* Android: a target past the end is -1 (ends the program) */
                    snprintf(flow_term, sizeof flow_term, "        _pc = %d;\n", tgt_i);
                else
                    snprintf(flow_term, sizeof flow_term,
                             "        _cs[_csp] = %d; _csp = min(_csp + 1, 7); _pc = %d;\n", next, tgt_i);
            }
        }
        /* ---- scalar ALU (reads SRC2) ---- */
        if ((smx|smy|smz|smw) && sca_op != 0x00) {
            char rhs[256];
            switch (sca_op) {
            case 0x01: snprintf(rhs,sizeof rhs,"%s",C); break;                /* MOV */
            case 0x02: snprintf(rhs,sizeof rhs,"(1.0/(%s).x)",C); break;      /* RCP */
            case 0x03: snprintf(rhs,sizeof rhs,"clamp(1.0/(%s).x, 5.42101e-20, 1.884467e19)",C); break; /* RCC */
            case 0x04: snprintf(rhs,sizeof rhs,"rsqrt(max(abs((%s).x), 1e-10))",C); break; /* RSQ */
            case 0x05: snprintf(rhs,sizeof rhs,"exp2((%s).x)",C); break;      /* EXP */
            case 0x06: snprintf(rhs,sizeof rhs,"log2(max(abs((%s).x), 1e-10))",C); break; /* LOG */
            case 0x0D: snprintf(rhs,sizeof rhs,"log2(max(abs((%s).x), 1e-10))",C); break; /* LG2 */
            case 0x0E: snprintf(rhs,sizeof rhs,"exp2((%s).x)",C); break;      /* EX2 */
            case 0x0F: snprintf(rhs,sizeof rhs,"sin((%s).x)",C); break;       /* SIN */
            case 0x10: snprintf(rhs,sizeof rhs,"cos((%s).x)",C); break;       /* COS */
            case 0x07: /* LIT: (1, max(s.x,0), s.x>0 ? 2^(s.w*log2(max(s.y,eps))) : 0, 1) */
                snprintf(rhs,sizeof rhs,
                    "float4(1.0, max((%s).x, 0.0), ((%s).x > 0.0) ? "
                    "exp2(clamp((%s).w, -127.996, 127.996) * log2(max((%s).y, 1e-10))) : 0.0, 1.0)",
                    C, C, C, C);
                break;
            default:
                n_flow_skipped++;
                emit(&b, "    /* TODO: VP flow-control op skipped */\n");
                rhs[0]='\0';
                break;
            }
            if (rhs[0]) {
                char m[6]; mask_str(smx,smy,smz,smw,m);
                char line[600];
                snprintf(line,sizeof line,"    { precise float4 _v = (float4)(%s);%s\n",
                         rhs, saturate ? " _v = saturate(_v);" : "");
                emit(&b, line);
                /* SCA writes the output register when the VEC unit does not
                 * own it; otherwise it targets its own temp. */
                if (!vec_result && dst_out != 0x1F)
                    emit_store_cc(&b, "o[%u]", dst_out & 15, m, &cc);
                if (sca_dst_tmp != 0x3F)
                    emit_store_cc(&b, "r[%u]", sca_dst_tmp & 31, m, &cc);
                emit(&b, "    }\n");
            }
        }

        if (has_flow && flow_term[0]) {
            emit(&b, flow_term);
            emit(&b, "    }\n");
            block_open = 0;
        }
        if (d3 & 1u) break; /* end */
    }
    if (block_open) emit(&b, "        _pc = -1;\n    }\n");
    if (dead_from >= 0 && !b.overflow) { b.len = (u32)dead_from; b.p[b.len] = '\0'; }

    if (b.overflow) return -1;

    /* ---- assemble full shader ---- */
    Out o = { out, out_size, 0, 0 };
    if (!compact_inputs) {
        emit(&o,
            /* All 16 RSX vertex attributes arrive as float4 (the harness
             * fetches and converts them on the CPU). */
            "struct VSInput {\n"
            "    float4 a0:ATTR0;  float4 a1:ATTR1;  float4 a2:ATTR2;  float4 a3:ATTR3;\n"
            "    float4 a4:ATTR4;  float4 a5:ATTR5;  float4 a6:ATTR6;  float4 a7:ATTR7;\n"
            "    float4 a8:ATTR8;  float4 a9:ATTR9;  float4 a10:ATTR10; float4 a11:ATTR11;\n"
            "    float4 a12:ATTR12; float4 a13:ATTR13; float4 a14:ATTR14; float4 a15:ATTR15;\n"
            "};\n");
    } else {
        emit(&o, "struct VSInput {\n");
        if (!(input_mask & 0xFFFFu))
            emit(&o, "    uint vertex_id:SV_VertexID;\n");
        for (u32 attr = 0; attr < 16; attr++) {
            if (!(input_mask & (1u << attr))) continue;
            char declaration[64];
            snprintf(declaration, sizeof(declaration),
                     rsx_vp_raw_code[attr] ? "    uint4 a%u:ATTR%u;\n" : "    float4 a%u:ATTR%u;\n", attr, attr);
            emit(&o, declaration);
        }
        emit(&o, "};\n");
    }
    emit(&o,
        "struct VSOutput {\n"
        "    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
        "    float4 fog:FOG;\n"
        "    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
        "    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
        "    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n"
        "};\n"
        /* b0: 512 vec4 transform constants + the RSX viewport transform,
         * pre-mapped by the harness to D3D clip space:
         *   ndc.xyz = clip.xyz * vp_posscale.xyz + clip.w * vp_posoffset.xyz */
        "cbuffer VPConst : register(b0) {\n"
        "    float4 vp_c[512];\n"
        "    float4 vp_posscale;\n"
        "    float4 vp_posoffset;\n"
        "};\n"
        /* NV vertex programs multiply by the legacy rule: 0 times anything,
         * INF and NaN included, is 0. IEEE gives NaN, and one RCP of a zero
         * distance then poisons a whole lighting sum -- Tornado Outbreak's UI
         * text came out NaN, which the FP's NaN guard turned into black. */
        /* Scalar logic per component: glslang's HLSL front end (the Metal
         * path) does not take || on vectors. */
        );
    /* RACACIT_VP_IEEE=1 (v113-android.38, a GPU experiment): plain IEEE multiplies, without the
     * legacy zero rule above -- the compares and selects per vector multiply saved. The text
     * (the shader cache key) is unchanged unless it is set. */
    /* RACACIT_VP_IEEE=2: the IEEE product with a NaN lane made 0 -- the legacy rule's result for
     * 0 x INF (the case it exists for), one integer test per lane instead of two float compares;
     * it differs only for a NaN input times a non-zero (legacy: NaN, here 0). */
    /* RACACIT_VP_IEEE=3, the default since v113-android.39: 1's plain multiplies, and a NaN lane of
     * every output but the position made 0 at the end (vp_nz) -- a dozen tests a vertex, where 2
     * made one a multiply. Thor, Fongoid battle, GPU ms a second: legacy 762, 2: 671-706, 1: 600,
     * the render thread's GPU waits 9.7 -> 2.8 ms a frame with 1, the pictures the same.
     * RACACIT_VP_IEEE=0: the legacy rule as before (and the shader text the caches hold). */
    { if (s_vp_ieee < 0) { const char* e = getenv("RACACIT_VP_IEEE");
                           s_vp_ieee = e && *e >= '0' && *e <= '3' ? *e - '0' : 3; }
      /* vp_mul1 is one product under the same rule, `precise`: the exact dot products below
       * (public PR #29) need each rounded product itself, never fused into a later add. */
      switch (s_vp_ieee) {
      case 1: case 3:
          emit(&o, "float4 vp_mul(float4 a, float4 b) { return a * b; }\n"
                   "float vp_mul1(float a, float b) { precise float p = a * b; return p; }\n");
          if (s_vp_ieee == 3)
              emit(&o, "float4 vp_nz(float4 v) { return ((asuint(v) & 0x7FFFFFFFu) > 0x7F800000u) ? (float4)0 : v; }\n");
          break;
      case 2:
          emit(&o, "float4 vp_mul(float4 a, float4 b) { float4 m = a * b;"
                   " return ((asuint(m) & 0x7FFFFFFFu) > 0x7F800000u) ? (float4)0 : m; }\n"
                   "float vp_mul1(float a, float b) { precise float p = a * b;"
                   " return ((asuint(p) & 0x7FFFFFFFu) > 0x7F800000u) ? 0.0 : p; }\n");
          break;
      default:
          emit(&o,
            "float vp_mul1(float a, float b) { precise float p = a * b; return (a == 0.0 || b == 0.0) ? 0.0 : p; }\n"
            "float4 vp_mul(float4 a, float4 b) { return float4(vp_mul1(a.x, b.x), vp_mul1(a.y, b.y),"
            " vp_mul1(a.z, b.z), vp_mul1(a.w, b.w)); }\n");
          break;
      } }
    emit(&o,
        /* a*b - p exactly, for p = the rounded product (0 under the 0*x rule):
         * Dekker's product from Veltkamp halves. Only multiplies and adds,
         * which Vulkan requires correctly rounded -- an FMA (mad) need not be
         * fused there, and an unfused one would make the error term wrong. */
#ifdef __APPLE__
        /* HLSL mad becomes SPIR-V Fma and then Metal fma(), which Metal
         * defines as correctly rounded, so the exact product error is one
         * instruction instead of the Veltkamp split below. Same result; the
         * split more than halved forest frame rates through MoltenVK. */
        "float vp_mul_err(float a, float b, float p) {\n"
        "    precise float e = mad(a, b, -p);\n"
        "    return (a == 0.0 || b == 0.0) ? 0.0 : e; }\n"
#else
        "float vp_mul_err(float a, float b, float p) {\n"
        "    precise float ca = 4097.0 * a; precise float ah = ca - (ca - a); precise float al = a - ah;\n"
        "    precise float cb = 4097.0 * b; precise float bh = cb - (cb - b); precise float bl = b - bh;\n"
        "    precise float e = ((ah * bh - p) + ah * bl + al * bh) + al * bl;\n"
        "    return (a == 0.0 || b == 0.0) ? 0.0 : e; }\n"
#endif
        /* (p, s) += a*b: p the running rounded sum, s the running error */
        "void vp_dot_step(inout float p, inout float s, float a, float b) {\n"
        "    precise float h = vp_mul1(a, b); precise float r = vp_mul_err(a, b, h);\n"
        "    precise float t = p + h; precise float z = t - p;\n"
        "    precise float q = (p - (t - z)) + (h - z);\n"
        "    p = t; precise float s2 = s + (q + r); s = s2; }\n"

        "float vp_dot3(float4 a, float4 b) {\n"
        "    precise float p = vp_mul1(a.x, b.x); precise float s = vp_mul_err(a.x, b.x, p);\n"
        "    vp_dot_step(p, s, a.y, b.y); vp_dot_step(p, s, a.z, b.z);\n"
        "    precise float d = p + s;\n"
        "    float4 m = vp_mul(a, b); precise float plain = m.x + m.y + m.z;\n"
        "    return isfinite(d) ? d : plain; }\n"
        "float vp_dot4(float4 a, float4 b) {\n"
        "    precise float p = vp_mul1(a.x, b.x); precise float s = vp_mul_err(a.x, b.x, p);\n"
        "    vp_dot_step(p, s, a.y, b.y); vp_dot_step(p, s, a.z, b.z); vp_dot_step(p, s, a.w, b.w);\n"
        "    precise float d = p + s;\n"
        "    float4 m = vp_mul(a, b); precise float plain = m.x + m.y + m.z + m.w;\n"
        "    return isfinite(d) ? d : plain; }\n");
    /* The plain forms, for dots that never reach the position (only when
     * the exact form is not kept everywhere: see vp_all_exact_dots). */
    if (!vp_all_exact_dots())
        emit(&o,
        "float vp_dot3f(float4 a, float4 b) { float4 m = vp_mul(a, b); return m.x + m.y + m.z; }\n"
        "float vp_dot4f(float4 a, float4 b) { float4 m = vp_mul(a, b); return m.x + m.y + m.z + m.w; }\n");

    for (u32 vtu = 0; vtu < 4; vtu++) {
        if (!((vtex_mask >> vtu) & 1u)) continue;
        char decl[128];
        snprintf(decl, sizeof(decl),
            "Texture2D rsx_vtex%u : register(t%u);\n"
            "SamplerState rsx_vsamp%u : register(s%u);\n",
            vtu, 16u + vtu, vtu, vtu);
        emit(&o, decl);
    }

    {   /* 0.2.0.29: the raw inputs' decoders, only when there are any (the text is unchanged otherwise) */
        int any = 0, u8in = 0;
        for (u32 a = 0; a < 16u; a++)
            if (compact_inputs && (input_mask & (1u << a)) && rsx_vp_raw_code[a]) { any = 1; u8in |= (rsx_vp_raw_code[a] & 15u) == 4u; }
        if (any) {
            emit(&o,
                "uint rsx_bs32(uint x) { return (x >> 24) | ((x >> 8) & 0xFF00u) | ((x << 8) & 0xFF0000u) | (x << 24); }\n"
                "uint rsx_bs16(uint x) { return ((x >> 8) & 0xFFu) | ((x & 0xFFu) << 8); }\n"
                "float rsx_h2f(uint h) { uint em = h & 0x7FFFu;\n"
                "    uint r = (em >= 0x7C00u) ? (0x7F800000u | ((em & 0x3FFu) << 13)) : ((em << 13) + (112u << 23));\n"
                "    r = (em < 0x400u) ? 0u : r; return asfloat(((h & 0x8000u) << 16) | r); }\n"
                "float rsx_s16f(uint x) { return (float)(asint(rsx_bs16(x) << 16) >> 16); }\n"
                /* 0.2.0.30: a / (2^P - 1) correctly rounded -- what the CPU's float division gives -- from integer
                 * operations: the quotient's bits are a's repeated every P places (a < 2^P), so the significand and
                 * the next bit are read off a window of that pattern; the tail is never all zeros (no tie). The one
                 * numerator past the pattern (a = 2^P: -32768, -1024, -512) is a constant. */
                "float rsx_qdiv(uint a, uint P) { if (a == 0u) return 0.0;\n"
                "    uint L = (asuint((float)a) >> 23) - 126u; uint w = 0u;\n"
                "    [unroll] for (uint k = 0u; k < 4u; k++) { int s = 25 - (int)L - (int)(P * k);\n"
                "        if (s >= 0) w |= a << (uint)s; else if (s > -32) w |= a >> (uint)(-s); }\n"
                "    uint m = (w >> 1) + (w & 1u); int E = (int)L - 1 - (int)P;\n"
                "    if (m >= 0x1000000u) { m >>= 1; E += 1; }\n"
                "    return asfloat(((uint)(E + 127) << 23) | (m & 0x7FFFFFu)); }\n"
                "float rsx_sdiv(int v, uint P, uint K) { uint a = (uint)abs(v);\n"
                "    float q = (a == (1u << P)) ? asfloat(K) : rsx_qdiv(a, P); return v < 0 ? -q : q; }\n"
                "float rsx_sn16(uint x) { return rsx_sdiv(asint(rsx_bs16(x) << 16) >> 16, 15u, 0x3F800100u); }\n"
                "float4 rsx_cmp(uint raw) { uint w = rsx_bs32(raw);\n"
                "    return float4(rsx_sdiv(asint(w << 21) >> 21, 10u, 0x3F802008u), rsx_sdiv(asint(w << 10) >> 21, 10u, 0x3F802008u),\n"
                "                  rsx_sdiv(asint(w) >> 22, 9u, 0x3F804020u), 1.0); }\n");
            /* 0.2.0.31: unorm8 is the exact quotient by 255 = 2^8 - 1 (rsx_qdiv). The 0.2.0.29 table, a constant
             * array, was built into per-vertex private memory by the Thor's driver: 256 stores a vertex. */
            if (u8in) emit(&o, "float rsx_u8f(uint x) { return rsx_qdiv(x & 255u, 8u); }\n");
        }
    }
    emit(&o, "VSOutput main(VSInput input) {\n");
    if (!compact_inputs) {
        emit(&o,
            "    float4 v[16];\n"
            "    v[0]=input.a0;  v[1]=input.a1;  v[2]=input.a2;  v[3]=input.a3;\n"
            "    v[4]=input.a4;  v[5]=input.a5;  v[6]=input.a6;  v[7]=input.a7;\n"
            "    v[8]=input.a8;  v[9]=input.a9;  v[10]=input.a10; v[11]=input.a11;\n"
            "    v[12]=input.a12; v[13]=input.a13; v[14]=input.a14; v[15]=input.a15;\n");
    } else {
        emit(&o,
            "    float4 v[16];\n"
            "    [unroll] for (int _k=0;_k<16;_k++) v[_k]=float4(0,0,0,1);\n");
        for (u32 attr = 0; attr < 16; attr++) {
            if (!(input_mask & (1u << attr))) continue;
            char assignment[400];
            if (rsx_vp_raw_code[attr]) vp_raw_expr(assignment, sizeof assignment, attr, rsx_vp_raw_code[attr]);
            else snprintf(assignment, sizeof(assignment),
                          "    v[%u]=input.a%u;\n", attr, attr);
            emit(&o, assignment);
        }
    }
    emit(&o,
        "    precise float4 r[32]; precise float4 o[16];\n"
        "    [unroll] for (int _i=0;_i<32;_i++) r[_i]=(float4)0;\n"
        "    [unroll] for (int _j=0;_j<16;_j++) o[_j]=float4(0,0,0,1);\n"
        "    int4 a0 = (int4)0; int4 a1 = (int4)0;\n"
        "    float4 cc[2]; cc[0] = (float4)0; cc[1] = (float4)0;\n");

    if (single)
        emit(&o, "    int _pc = 0;\n"
                 "    {\n");
    else if (has_flow) {
        char loop_line[96];
        snprintf(loop_line, sizeof loop_line, "    [loop] for (int _it = 0; _it < %d && _pc >= 0; _it++) {\n",
                 (flow_back || flow_call) ? vp_loop_rounds() : 16384);
        emit(&o, "    int _pc = 0; int _cs[8]; int _csp = 0;\n");
        emit(&o, loop_line);
    }
    emit(&o, body);
    if (has_flow) emit(&o, "    }\n");

    /* Output register map (see header comment): o0 = HPOS through the RSX
     * viewport transform, o1/o2 = colors, o5.x = fog, o7..o14 = TEX0..7,
     * o15 = TEX8, o6 = TEX9 (RPCS3's reg_table: TEX9 shares the point-size
     * register). */
    emit(&o,
        "    VSOutput Out;\n"
        "    float4 _p = o[0];\n"
        "    precise float4 _hpos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
        "    Out.pos = _hpos;\n");
    /* RSX_VP_Z_DEBUG=1: every vertex at mid depth -- separates "the geometry
     * is off the target" from "its depth is out of range" (a diagnostic). */
    if (getenv("RSX_VP_Z_DEBUG")) emit(&o, "    Out.pos.z = Out.pos.w * 0.5;\n");
    if (s_vp_ieee == 3)
        emit(&o,
            "    Out.col0 = vp_nz(o[1]); Out.col1 = vp_nz(o[2]); Out.fog = vp_nz(o[5].xxxx);\n"
            "    Out.t0=vp_nz(o[7]);  Out.t1=vp_nz(o[8]);  Out.t2=vp_nz(o[9]);  Out.t3=vp_nz(o[10]);\n"
            "    Out.t4=vp_nz(o[11]); Out.t5=vp_nz(o[12]); Out.t6=vp_nz(o[13]); Out.t7=vp_nz(o[14]);\n"
            "    return Out;\n"
            "}\n");
    else
    emit(&o,
        "    Out.col0 = o[1]; Out.col1 = o[2]; Out.fog = o[5].xxxx;\n"
        "    Out.t0=o[7];  Out.t1=o[8];  Out.t2=o[9];  Out.t3=o[10];\n"
        "    Out.t4=o[11]; Out.t5=o[12]; Out.t6=o[13]; Out.t7=o[14];\n"
        "    Out.t8=o[15]; Out.t9=o[6];\n"
        "    return Out;\n"
        "}\n");

    (void)n_cond_skipped;
    (void)n_flow_skipped;
    if (o.overflow) return -1;
    { static const char* const ro[2] = { "(float4)0", "float4(0,0,0,1)" };
      static const char* const vi[1] = { "float4(0,0,0,1)" };
      /* Both forms of the declaration: `precise` (public PR #29) and the plain one
       * (vp_keep_precise off). A miss is silent and leaves 48 vec4 registers a vertex
       * to the phone's compiler -- see rsx_shader_scalar.h. */
      if (!rsx_scalarize_regs_q(out, out_size,
              "    precise float4 r[32]; precise float4 o[16];\n"
              "    [unroll] for (int _i=0;_i<32;_i++) r[_i]=(float4)0;\n"
              "    [unroll] for (int _j=0;_j<16;_j++) o[_j]=float4(0,0,0,1);\n", "ro", ro, "precise "))
      rsx_scalarize_regs(out, out_size,
          "    float4 r[32]; float4 o[16];\n"
          "    [unroll] for (int _i=0;_i<32;_i++) r[_i]=(float4)0;\n"
          "    [unroll] for (int _j=0;_j<16;_j++) o[_j]=float4(0,0,0,1);\n", "ro", ro);
      if (!rsx_scalarize_regs(out, out_size,
              "    float4 v[16];\n"
              "    [unroll] for (int _k=0;_k<16;_k++) v[_k]=float4(0,0,0,1);\n", "v", vi))
          rsx_scalarize_regs(out, out_size, "    float4 v[16];\n", "v", vi); }
    return instrs;
}

/* See rsx_vp_decompiler.h. The distances go after the last declared output,
 * so the user varyings keep their locations. */
int rsx_vp_apply_user_clip(char* hlsl, size_t cap, u32 ops)
{
    if (!ops) return 0;
    if (!hlsl) return -1;
    static const char decl_at[] = "    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n";
    static const char ret_at[] = "    return Out;\n";
    char* d = strstr(hlsl, decl_at);
    char* r = NULL;
    for (char* q = strstr(hlsl, ret_at); q; q = strstr(q + 1, ret_at)) r = q;
    if (!d || !r || r < d) return -1;
    const int hi = (ops >> 8) != 0;   /* planes 4/5 */
    char decl[128], body[512];
    snprintf(decl, sizeof decl, "    float4 clipd0:SV_ClipDistance0;%s\n",
             hi ? " float2 clipd1:SV_ClipDistance1;" : "");
    static const char* comp[6] = { "o[5].y", "o[5].z", "o[5].w", "o[6].y", "o[6].z", "o[6].w" };
    char lane[6][48];
    for (u32 p = 0; p < 6; p++) {
        const u32 op = (ops >> (p * 2u)) & 3u;
        if (op == 2u)      snprintf(lane[p], sizeof lane[p], "%s", comp[p]);
        else if (op == 1u) snprintf(lane[p], sizeof lane[p], "-(%s)", comp[p]);
        else               snprintf(lane[p], sizeof lane[p], "0.5");
    }
    int n = snprintf(body, sizeof body, "    Out.clipd0 = float4(%s, %s, %s, %s);\n",
                     lane[0], lane[1], lane[2], lane[3]);
    if (hi) snprintf(body + n, sizeof body - (size_t)n, "    Out.clipd1 = float2(%s, %s);\n", lane[4], lane[5]);
    const size_t len = strlen(hlsl), dl = strlen(decl), bl = strlen(body);
    if (len + dl + bl + 1 > cap) return -1;
    const size_t doff = (size_t)(d - hlsl) + sizeof decl_at - 1, roff = (size_t)(r - hlsl);
    /* The body first (it is further on), then the declaration. */
    memmove(hlsl + roff + bl, hlsl + roff, len - roff + 1);
    memcpy(hlsl + roff, body, bl);
    memmove(hlsl + doff + dl, hlsl + doff, len + bl - doff + 1);
    memcpy(hlsl + doff, decl, dl);
    return 0;
}
