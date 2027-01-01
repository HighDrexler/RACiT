/*
 * ps3recomp - NV4097 method dispatcher (Track B / LAYER 2)
 *
 * See rsx_dispatch.h for the design and the clean-room source list.
 *
 * Register/method facts used here (envytools rnndb nv30-40_3d + Mesa nv30
 * + psdevwiki; RPCS3 consulted as a read-only semantics oracle):
 *
 *   0x0194 DMA_COLOR0, 0x018C DMA_COLOR1, 0x01B4/0x01B8 DMA_COLOR2/3,
 *   0x0198 DMA_ZETA                DMA handle 0xFEED0000 = RSX local memory,
 *                                  0xFEED0001 = main (IO-mapped) memory
 *   0x0200 RT_HORIZ  x[0:15] w[16:31]      0x0204 RT_VERT y/h
 *   0x0208 RT_FORMAT color[0:4] depth[5:7] type[8:11] aa[12:15]
 *   0x020C/021C/0280/0284 COLOR0-3_PITCH   0x0210/0218/0288/028C COLOR0-3_OFFSET
 *   0x0214 ZETA_OFFSET   0x022C ZETA_PITCH   0x0220 RT_ENABLE
 *   0x0A00 VIEWPORT_HORIZ x/w   0x0A04 VIEWPORT_VERT y/h
 *   0x0A20..0x0A2C VIEWPORT_TRANSLATE[4]  0x0A30..0x0A3C VIEWPORT_SCALE[4]
 *   0x0B80..0x0BFC VP_UPLOAD_INST window (load ptr auto-advances per vec4)
 *   0x1680+i*4 VTXBUF_OFFSET[i]  bit31 = location, [0:30] = offset
 *   0x1840+i*4 TEX_SIZE1[i] (control3) pitch[0:19] depth[20:31]
 *   0x1A00+i*0x20 fragment texture unit i (16 units, 8 words each):
 *     +0x00 TEX_OFFSET   +0x04 TEX_FORMAT dma[0:1] (1 = local, 2 = main)
 *                          cube[2] border[3] dims[4:7] fmt[8:15] mips[16:19]
 *     +0x08 TEX_WRAP     +0x0C TEX_ENABLE (control0, enable = bit 31)
 *     +0x10 TEX_SWIZZLE (component remap)  +0x14 TEX_FILTER
 *     +0x18 TEX_NPOT_SIZE height[0:15] width[16:31]  +0x1C TEX_BORDER_COLOR
 *   0x1738 VERTEX_DATA_BASE_OFFSET  0x173C VB_ELEMENT_BASE
 *   0x1740+i*4 VTXFMT[i] type[0:3] size[4:7] stride[8:15] frequency[16:31]
 *   0x1808 VERTEX_BEGIN_END  arg = primitive, 0 = end
 *   0x1814 VB_VERTEX_BATCH   first[0:23] (count-1)[24:31]
 *   0x1818 INLINE_ARRAY     vertex data pushed through the FIFO itself
 *   0x181C IDXBUF_OFFSET     0x1820 IDXBUF_FORMAT location[0:3] type[4:11]
 *   0x1824 VB_INDEX_BATCH    first[0:23] (count-1)[24:31]
 *   0x1D8C CLEAR_DEPTH_VALUE  0x1D90 CLEAR_COLOR_VALUE (A8R8G8B8)
 *   0x1D94 CLEAR_BUFFERS     Z=0x01 S=0x02 R=0x10 G=0x20 B=0x40 A=0x80
 *   0x1E9C VP_UPLOAD_FROM_ID (transform program load pointer)
 *   0x1EFC VP_UPLOAD_CONST_ID (transform constant load pointer; NOT
 *          auto-advancing — every burst re-reads it)
 *   0x1F00..0x1F7C VP_UPLOAD_CONST window: word i -> slot load + i/4, lane i%4
 *   0xE944 gcm driver-queue flip (established empirically from this title)
 */

#include "rsx_dispatch.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "ps3emu/log_first.h"

#define M_DMA_COLOR1            0x018C
#define M_DMA_COLOR0            0x0194
#define M_DMA_ZETA              0x0198
#define M_DMA_COLOR2            0x01B4
#define M_DMA_COLOR3            0x01B8
#define M_RT_HORIZ              0x0200
#define M_RT_VERT               0x0204
#define M_RT_FORMAT             0x0208
#define M_COLOR0_PITCH          0x020C
#define M_COLOR0_OFFSET         0x0210
#define M_ZETA_OFFSET           0x0214
#define M_COLOR1_OFFSET         0x0218
#define M_COLOR1_PITCH          0x021C
#define M_RT_ENABLE             0x0220
#define M_ZETA_PITCH            0x022C
#define M_COLOR2_PITCH          0x0280
#define M_COLOR3_PITCH          0x0284
#define M_COLOR2_OFFSET         0x0288
#define M_COLOR3_OFFSET         0x028C
#define M_VIEWPORT_HORIZ        0x0A00
#define M_VIEWPORT_VERT         0x0A04
#define M_VIEWPORT_TRANSLATE    0x0A20
#define M_VIEWPORT_SCALE        0x0A30
#define M_VP_UPLOAD_INST        0x0B80
#define M_VTXBUF_OFFSET         0x1680
#define M_VERTEX_DATA_BASE      0x1738
#define M_VB_ELEMENT_BASE       0x173C
#define M_VTXFMT                0x1740
#define M_VERTEX_BEGIN_END      0x1808
#define M_VB_VERTEX_BATCH       0x1814
#define M_INLINE_ARRAY          0x1818
#define M_IDXBUF_OFFSET         0x181C
#define M_IDXBUF_FORMAT         0x1820
#define M_VB_INDEX_BATCH        0x1824
#define M_TEX_SIZE1             0x1840  /* + unit * 4  (control3)           */
#define M_TEX_OFFSET            0x1A00  /* + unit * 0x20 (8-word unit block) */
#define M_VERTEX_TEXTURE        0x0900  /* + unit * 0x20 (8-word unit block) */
#define M_FP_ACTIVE_PROGRAM     0x08E4  /* offset | dma-context [1:0]        */
#define M_FP_CONTROL            0x1D60
#define M_VP_START_FROM_ID      0x1EA0
#define M_VTX_ATTR_4F           0x1C00  /* + attr * 0x10, 4 float words      */
#define M_CLEAR_DEPTH_VALUE     0x1D8C
#define M_CLEAR_COLOR_VALUE     0x1D90
#define M_CLEAR_BUFFERS         0x1D94
#define M_VP_UPLOAD_FROM_ID     0x1E9C
#define M_VP_UPLOAD_CONST_ID    0x1EFC
#define M_VP_UPLOAD_CONST       0x1F00
#define M_GCM_FLIP_HEAD_0       0xE920
#define M_GCM_FLIP_HEAD_1       0xE924
#define M_GCM_DRIVER_FLIP       0xE944
/* Primitive restart: a sentinel index value that breaks a TRIANGLE_STRIP/
 * FAN mid-draw with no connecting triangle (RPCS3 oracle: gcm_enums.h
 * NV4097_SET_RESTART_INDEX_ENABLE/NV4097_SET_RESTART_INDEX; semantics in
 * rsx_methods.h restart_index_enabled()/restart_index() -- enabled only
 * when the enable bit is set AND, for 16-bit index buffers, the configured
 * value fits in 16 bits). */
#define M_RESTART_INDEX_ENABLE  0x1DAC
#define M_RESTART_INDEX         0x1DB0

/* Render state consumed directly by the replay harness's PSO builder
 * (rsx_dsp_reg reads straight out of the register file, so these already
 * took effect before being classified here; this fixes the coverage report
 * to match reality instead of showing them as TODO). Addresses from
 * tools/nv40_methods.py (envytools rnndb). */
#define M_ALPHA_FUNC_ENABLE     0x0304
#define M_ALPHA_FUNC_FUNC       0x0308
#define M_ALPHA_FUNC_REF        0x030C
#define M_BLEND_FUNC_ENABLE     0x0310
#define M_BLEND_FUNC_SRC        0x0314
#define M_BLEND_FUNC_DST        0x0318
#define M_COLOR_MASK            0x0324
#define M_MRT_COLOR_MASK        0x0370
#define M_DEPTH_FUNC            0x0A6C
#define M_DEPTH_WRITE_ENABLE    0x0A70
#define M_DEPTH_TEST_ENABLE     0x0A74
#define M_CULL_FACE             0x1830
#define M_FRONT_FACE            0x1834
#define M_CULL_FACE_ENABLE      0x183C
#define M_VTX_CACHE_INVALIDATE  0x1714
#define M_NV4097_NOP            0x0100
#define M_VP_ATTRIB_EN          0x1FF0
#define M_VP_RESULT_EN          0x1FF4

#define DMA_HANDLE_LOCAL        0xFEED0000u
#define DMA_HANDLE_MAIN         0xFEED0001u

static u32 dma_to_location(u32 handle)
{
    return handle == DMA_HANDLE_MAIN ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
}

static void mark_class(rsx_dispatch* rsx, u32 method, u32 count, u8 klass)
{
    for (u32 i = 0; i < count; i++)
        rsx->klass[(method >> 2) + i] = klass;
}

static void dsp_fx_init(void);   /* (below) */
void rsx_dispatch_init(rsx_dispatch* rsx, const rsx_dispatch_sink* sink)
{
    dsp_fx_init();
    memset(rsx, 0, sizeof(*rsx));
    if (sink)
        rsx->sink = *sink;

    /* s31 (scratch/s31_blue_emitter.md): the nv40 RESET DEFAULT for
     * COLOR_MASK is all-channels-on (RPCS3 rsx_methods.cpp:345,983 seeds
     * registers[NV4097_SET_COLOR_MASK]=0x1010101). Seeding it here makes a
     * raw register read trustworthy for every consumer: a game-written 0 is
     * a REAL "write no color channels" (the character shadow-mask
     * depth-prime pass), distinguishable from never-initialized. Without
     * the seed, consumers substituted mask=ALL for 0 and force-wrote the
     * depth-only pass's garbage FP output (the blue-character class). */
    rsx->regs[M_COLOR_MASK >> 2] = 0x01010101u;

    /* NV40 reset state is counter-clockwise front winding.  Leaving this
     * register zero made a live stream that relied on the hardware default
     * cull the exterior of orphanage meshes, while captured replay was correct
     * because its seeded register image already contained 0x901. */
    rsx->regs[M_FRONT_FACE >> 2] = 0x0901u;

    /* NV40 reset ZSTENCIL_CLEAR_VALUE (Z24S8: depth24<<8 | stencil8) is
     * 0xFFFFFF00 = depth 1.0, stencil 0 (RPCS3 rsx_methods.cpp reset image
     * as numbering oracle). Seeded so a raw register read is trustworthy for
     * clear consumers, mirroring COLOR_MASK/FRONT_FACE above. */
    rsx->regs[0x1D8C >> 2] = RSX_DSP_ZSTENCIL_CLEAR_RESET;

    /* NV40 reset ZMIN_MAX_CONTROL (0x1D78) is 1: clip at the near and far
     * planes, no depth clamp (RPCS3 rsx_methods.cpp; the GCM default of
     * cellGcmSetZMinMaxControl(TRUE, FALSE, FALSE)). Seeded so a raw 0 means
     * a title that turned clipping off. */
    rsx->regs[0x1D78 >> 2] = 0x00000001u;

    /* NV40 reset ALPHA_FUNC is ALWAYS (RPCS3 rsx_methods.cpp seeds
     * CELL_GCM_ALWAYS): a never-written register passes every pixel, and a
     * game-written 0 -- NEVER in the RSX's short encoding -- stays told
     * apart from it. */
    rsx->regs[M_ALPHA_FUNC_FUNC >> 2] = 0x0207u;

    /* Execution methods */
    mark_class(rsx, M_VERTEX_BEGIN_END,  1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_VB_VERTEX_BATCH,   1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_INLINE_ARRAY,      1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_VB_INDEX_BATCH,    1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_CLEAR_BUFFERS,     1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_VP_UPLOAD_INST,   32, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_VP_UPLOAD_CONST,  32, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_GCM_FLIP_HEAD_0,   1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_GCM_FLIP_HEAD_1,   1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_GCM_DRIVER_FLIP,   1, RSX_DSP_CLASS_EXEC);

    /* State the getters decode */
    mark_class(rsx, M_DMA_COLOR1,        1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_DMA_COLOR0,        2, RSX_DSP_CLASS_STATE); /* +ZETA */
    mark_class(rsx, M_DMA_COLOR2,        2, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_RT_HORIZ,         12, RSX_DSP_CLASS_STATE); /* 0x200..0x22C */
    mark_class(rsx, M_COLOR2_PITCH,      4, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VIEWPORT_HORIZ,    2, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VIEWPORT_TRANSLATE, 8, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VTXBUF_OFFSET,    16, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VERTEX_DATA_BASE,  2, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VTXFMT,           16, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_IDXBUF_OFFSET,     2, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_TEX_SIZE1,        16, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_TEX_OFFSET, RSX_DSP_NUM_TEXTURES * 8, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_CLEAR_DEPTH_VALUE, 2, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VP_UPLOAD_FROM_ID, 1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_RESTART_INDEX_ENABLE, 2, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VP_UPLOAD_CONST_ID, 1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_FP_ACTIVE_PROGRAM, 1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_FP_CONTROL,        1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VP_START_FROM_ID,  1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VTX_ATTR_4F,      64, RSX_DSP_CLASS_STATE);

    /* Alpha test / blend / color-mask / depth / cull: rsx_dsp_reg reads these
     * straight from the register file (replay_main.c's decode_render_state,
     * color-mask application), so they were already live; this only corrects
     * the coverage report. */
    mark_class(rsx, M_ALPHA_FUNC_ENABLE, 3, RSX_DSP_CLASS_STATE); /* ..FUNC_REF */
    mark_class(rsx, M_BLEND_FUNC_ENABLE, 5, RSX_DSP_CLASS_STATE); /* ..BLEND_EQUATION */
    mark_class(rsx, M_COLOR_MASK,        1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_MRT_COLOR_MASK,    1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_DEPTH_FUNC,        3, RSX_DSP_CLASS_STATE); /* ..TEST_ENABLE */
    mark_class(rsx, M_CULL_FACE,         1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_FRONT_FACE,        1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_CULL_FACE_ENABLE,  1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VP_ATTRIB_EN,      1, RSX_DSP_CLASS_STATE);
    mark_class(rsx, M_VP_RESULT_EN,      1, RSX_DSP_CLASS_STATE);

    /* Explicit no-ops: the vertex cache invalidate hint and the reserved
     * NOP method carry no state the replay harness needs (there is no CPU
     * vertex cache to invalidate; every draw re-fetches from guest memory
     * each time). Classifying them EXEC removes them from the TODO count
     * without pretending they do anything. */
    mark_class(rsx, M_VTX_CACHE_INVALIDATE, 1, RSX_DSP_CLASS_EXEC);
    mark_class(rsx, M_NV4097_NOP,           1, RSX_DSP_CLASS_EXEC);
}

void rsx_dispatch_seed_registers(rsx_dispatch* rsx, const u32* regs, u32 count)
{
    if (count > RSX_DSP_NUM_REGS)
        count = RSX_DSP_NUM_REGS;
    memcpy(rsx->regs, regs, count * sizeof(u32));
}

void rsx_dispatch_seed_transform_program(rsx_dispatch* rsx, const u32* words, u32 count)
{
    if (count > RSX_DSP_VP_WORDS)
        count = RSX_DSP_VP_WORDS;
    memcpy(rsx->vp, words, count * sizeof(u32));
}

void rsx_dispatch_seed_transform_constants(rsx_dispatch* rsx, const u32* words, u32 count)
{
    const u32 max_words = RSX_DSP_NUM_CONSTANTS * 4;
    if (count > max_words)
        count = max_words;
    memcpy(rsx->constants, words, count * sizeof(u32));
    rsx->const_dirty_lo = 0; rsx->const_dirty_hi = RSX_DSP_NUM_CONSTANTS;
}

/* Every NV4097_SET_VERTEX_DATA* variant writes the same constant ("current")
 * attribute register a disabled array feeds. Only the 4F form was decoded, so a
 * colour set with SetVertexData4ub read as the (0,0,0,1) default: Tornado
 * Outbreak's UI draws its vertex colour that way, alpha 0 failed the alpha test
 * on every glyph, and 58 draws a frame reached an all-black screen. Fold each
 * variant into the 4F slots rsx_dsp_vertex_default reads. Offsets and packing
 * from the SDK (gcm_implementation_sub.h; x is the LOW byte/half). */
static void vtx_const_set(rsx_dispatch* rsx, u32 attr, u32 c, float v)
{
    u32 w; memcpy(&w, &v, 4);
    const u32 idx = (M_VTX_ATTR_4F + attr * 0x10 + c * 4) >> 2;
    rsx->regs[idx] = w;
    /* Folded packed constants also have an explicit canonical value, even
     * when every component is zero. Immediate snapshots need that presence. */
    rsx->seen[idx]++;
}

static void vtx_const_fold(rsx_dispatch* rsx, u32 m, u32 arg)
{
    float f;
    u32 attr, word;
    if (m >= 0x1E40 && m < 0x1E80) {                  /* DATA1F: (x,0,0,1) */
        attr = (m - 0x1E40) >> 2; memcpy(&f, &arg, 4);
        vtx_const_set(rsx, attr, 0, f); vtx_const_set(rsx, attr, 1, 0.0f);
        vtx_const_set(rsx, attr, 2, 0.0f); vtx_const_set(rsx, attr, 3, 1.0f);
    } else if (m >= 0x1880 && m < 0x1900) {           /* DATA2F: (x,y,0,1) */
        attr = (m - 0x1880) >> 3; word = ((m - 0x1880) >> 2) & 1; memcpy(&f, &arg, 4);
        vtx_const_set(rsx, attr, word, f);
        if (word == 0) { vtx_const_set(rsx, attr, 2, 0.0f); vtx_const_set(rsx, attr, 3, 1.0f); }
    } else if (m >= 0x1500 && m < 0x1600) {           /* DATA3F: (x,y,z,1) */
        attr = (m - 0x1500) >> 4; word = ((m - 0x1500) >> 2) & 3; memcpy(&f, &arg, 4);
        if (word < 3) vtx_const_set(rsx, attr, word, f);
        if (word == 0) vtx_const_set(rsx, attr, 3, 1.0f);
    } else if (m >= 0x1900 && m < 0x1940) {           /* DATA2S: (x,y,0,1), unnormalised */
        attr = (m - 0x1900) >> 2;
        vtx_const_set(rsx, attr, 0, (float)(int16_t)(arg & 0xFFFF));
        vtx_const_set(rsx, attr, 1, (float)(int16_t)(arg >> 16));
        vtx_const_set(rsx, attr, 2, 0.0f); vtx_const_set(rsx, attr, 3, 1.0f);
    } else if (m >= 0x1940 && m < 0x1980) {           /* DATA4UB: normalised bytes */
        attr = (m - 0x1940) >> 2;
        for (u32 c = 0; c < 4; c++)
            vtx_const_set(rsx, attr, c, (float)((arg >> (8 * c)) & 0xFF) / 255.0f);
    } else if ((m >= 0x1980 && m < 0x1A00) ||         /* DATA4S: unnormalised */
               (m >= 0x0A80 && m < 0x0B00)) {         /* DATA_SCALED4S: normalised */
        const u32 base = m >= 0x1980 ? 0x1980u : 0x0A80u;
        const float k = m >= 0x1980 ? 1.0f : 1.0f / 32767.0f;
        attr = (m - base) >> 3; word = ((m - base) >> 2) & 1;
        vtx_const_set(rsx, attr, word * 2 + 0, (float)(int16_t)(arg & 0xFFFF) * k);
        vtx_const_set(rsx, attr, word * 2 + 1, (float)(int16_t)(arg >> 16) * k);
    }
}

/* Immediate-mode vertices. Between BEGIN_END(prim) and BEGIN_END(0) a title
 * may skip vertex arrays and INLINE_ARRAY entirely and set each vertex's
 * attributes through the SET_VERTEX_DATA* registers; writing the last word
 * of attribute 0 (the position) emits a vertex carrying the current value of
 * every attribute -- glBegin/glVertex. A Crack in Time draws its Bink movie
 * frames that way: one QUADS primitive per frame, positions and UVs in
 * DATA2S, three YUV plane textures. Without this the primitive arrived empty
 * and every movie played as a black screen.
 *
 * The vertices are packed as an INLINE_ARRAY stream (float4 per attribute
 * the vertex program reads, ascending index order, big-endian words) so the
 * sink draws them through the ordinary inline path; END swaps a matching
 * float4 VTXFMT declaration in for the draw and restores the title's after. */
static int imm_is_attr0_last_word(u32 m)
{
    return m == 0x1E40 /*1F*/ || m == 0x1884 /*2F*/ || m == 0x1508 /*3F*/ ||
           m == 0x1900 /*2S*/ || m == 0x1940 /*4UB*/ || m == 0x1984 /*4S*/ ||
           m == 0x0A84 /*SCALED4S*/ || m == 0x1C0C /*4F*/;
}

/* Room for `more` bytes past inline_len; 0 = past RSX_DSP_INLINE_MAX_BYTES
 * (or out of memory), and the stream is counted as dropped. */
static int inline_reserve(rsx_dispatch* rsx, u32 more)
{
    if (rsx->inline_overflow) return 0;
    const u64 need = (u64)rsx->inline_len + more;
    if (need <= rsx->inline_cap) return 1;
    if (need <= RSX_DSP_INLINE_MAX_BYTES) {
        u64 cap = rsx->inline_cap ? rsx->inline_cap : 65536u;
        while (cap < need) cap *= 2u;
        if (cap > RSX_DSP_INLINE_MAX_BYTES) cap = RSX_DSP_INLINE_MAX_BYTES;
        u8* grown = (u8*)realloc(rsx->inline_data, (size_t)cap);
        if (grown) { rsx->inline_data = grown; rsx->inline_cap = (u32)cap; return 1; }
    }
    rsx->inline_overflow = 1;
    rsx->inline_len = 0;
    rsx->inline_dropped++;
    { static int said;
      if (said++ < 4)
          fprintf(stderr, "[rsx-dispatch] inline vertex stream past %u bytes: dropped (%u so far)\n",
                  (unsigned)RSX_DSP_INLINE_MAX_BYTES, rsx->inline_dropped); }
    return 0;
}

static void imm_emit_vertex(rsx_dispatch* rsx)
{
    if (rsx->imm_vertices == 0) {
        u32 mask = rsx->regs[M_VP_ATTRIB_EN >> 2] & 0xFFFFu;
        mask |= 1u;                              /* position always       */
        u32 n = 0;
        for (u32 a = 0; a < 16; a++)
            if (mask & (1u << a)) { if (++n > 15) mask &= ~(1u << a); }  /* stride fits 8 bits */
        rsx->imm_attr_mask = mask;
        rsx->inline_len = 0;
        rsx->inline_overflow = 0;
    }
    u32 n = 0;
    for (u32 a = 0; a < 16; a++) if (rsx->imm_attr_mask & (1u << a)) n++;
    const u32 stride = n * 16u;
    if (!inline_reserve(rsx, stride)) return;
    u8* o = rsx->inline_data + rsx->inline_len;
    for (u32 a = 0; a < 16; a++) {
        if (!(rsx->imm_attr_mask & (1u << a))) continue;
        float v[4];
        rsx_dsp_vertex_default(rsx, a, v);
        for (u32 c = 0; c < 4; c++) {
            u32 w; memcpy(&w, &v[c], 4);
            o[0] = (u8)(w >> 24); o[1] = (u8)(w >> 16); o[2] = (u8)(w >> 8); o[3] = (u8)w;
            o += 4;
        }
    }
    rsx->inline_len += stride;
    rsx->imm_vertices++;
}

/* 0.2.0.20: the registers whose write does more than store-and-track, as a table --
 * one load a method where rsx_dispatch_method tested ten ranges for every word (the
 * render walker dispatches ~14.5 methods a draw, ~15 million a second on the Thor at
 * the galacton_ship spawn view, rsx_dispatch_method 6% of the thread). Everything
 * with a flag takes dsp_method_fx, the old body as it was. DSP_FX_FOLD marks only the
 * ranges where vtx_const_fold does something (it is a no-op for 0x1600..0x1880). */
enum { DSP_FX_TEX = 1, DSP_FX_VTEX = 2, DSP_FX_FOLD = 4, DSP_FX_IMM = 8, DSP_FX_VP = 16, DSP_FX_SWITCH = 32, DSP_FX_HINT = 64, DSP_FX_SEEN = 128 };
static u8 s_dsp_fx[RSX_DSP_NUM_REGS];
void (*rsx_dsp_fp_hint)(u32 reg);
static volatile int s_dsp_fx_ready;
/* RSX_DSP_WATCH=<hex method>: every write to that method (subchannel bits included),
 * value and whether it changed, RSX_DSP_WATCH_MAX lines. -1 = off. */
static long s_dsp_watch = -1, s_dsp_watch_max = 400, s_dsp_watch_n;
static void dsp_fx_range(u32 lo, u32 hi, u8 f)
{
    for (u32 m = lo; m < hi; m += 4u) s_dsp_fx[m >> 2] |= f;
}
static void dsp_fx_init(void)
{
    if (s_dsp_fx_ready) return;
    dsp_fx_range(M_TEX_OFFSET, M_TEX_OFFSET + RSX_DSP_NUM_TEXTURES * 0x20u, DSP_FX_TEX);
    dsp_fx_range(M_TEX_SIZE1, M_TEX_SIZE1 + RSX_DSP_NUM_TEXTURES * 4u, DSP_FX_TEX);
    dsp_fx_range(M_VERTEX_TEXTURE, M_VERTEX_TEXTURE + RSX_DSP_NUM_VERTEX_TEXTURES * 0x20u, DSP_FX_VTEX);
    dsp_fx_range(0x1500u, 0x1600u, DSP_FX_FOLD);   /* DATA3F */
    dsp_fx_range(0x1880u, 0x1A00u, DSP_FX_FOLD);   /* DATA2F, DATA2S, DATA4UB, DATA4S */
    dsp_fx_range(0x1E40u, 0x1E80u, DSP_FX_FOLD);   /* DATA1F */
    dsp_fx_range(0x0A80u, 0x0B00u, DSP_FX_FOLD);   /* DATA_SCALED4S */
    { static const u32 imm[] = { 0x1E40u, 0x1884u, 0x1508u, 0x1900u, 0x1940u, 0x1984u, 0x0A84u, 0x1C0Cu };   /* imm_is_attr0_last_word */
      for (u32 i = 0; i < sizeof imm / sizeof imm[0]; i++) s_dsp_fx[imm[i] >> 2] |= DSP_FX_IMM; }
    dsp_fx_range(M_VP_UPLOAD_INST, M_VP_UPLOAD_INST + 32u * 4u, DSP_FX_VP);
    dsp_fx_range(M_VP_UPLOAD_CONST, M_VP_UPLOAD_CONST + 32u * 4u, DSP_FX_VP);
    { static const u32 sw[] = { M_CLEAR_BUFFERS, M_VERTEX_BEGIN_END, M_INLINE_ARRAY, M_VB_VERTEX_BATCH,
                                M_VB_INDEX_BATCH, M_GCM_FLIP_HEAD_0, M_GCM_FLIP_HEAD_1, M_GCM_DRIVER_FLIP };
      for (u32 i = 0; i < sizeof sw / sizeof sw[0]; i++) s_dsp_fx[sw[i] >> 2] |= DSP_FX_SWITCH; }
    dsp_fx_range(0x1C00u, 0x1D00u, DSP_FX_SEEN);   /* VERTEX_DATA4F: the vertex fetch asks which were ever written */
    s_dsp_fx[M_FP_ACTIVE_PROGRAM >> 2] |= DSP_FX_HINT;   /* rsx_dsp_fp_hint (0.2.0.25) */
    { const char* e = getenv("RSX_DSP_WATCH"); s_dsp_watch = e ? (long)strtoul(e, 0, 16) : -1;
      const char* m = getenv("RSX_DSP_WATCH_MAX"); if (m) s_dsp_watch_max = atol(m); }
    s_dsp_fx_ready = 1;
}
static void dsp_watch_note(const rsx_dispatch* rsx, u32 method, u32 idx, u32 arg)
{
    if ((long)method == s_dsp_watch && s_dsp_watch_n < s_dsp_watch_max) {
        s_dsp_watch_n++;
        fprintf(stderr, "[rsx watch] method 0x%04X = 0x%08X%s%c", method, arg, rsx->regs[idx] != arg ? " (changed)" : "", 10);
    }
}
static void dsp_method_fx(rsx_dispatch* rsx, u32 method, u32 idx, u32 arg);

void rsx_dispatch_method(rsx_dispatch* rsx, u32 method, u32 arg)
{
    method &= 0xFFFFC;
    const u32 idx = method >> 2;
    /* regs[] covers methods 0..0xFFFC (subchannel bits included). A larger
     * value is not a method -- and indexing with it wrote past regs[] into
     * vp[] and constants[]: Tornado Outbreak's c[461] held two copies of a
     * "load constant 461" command header, i.e. FIFO words stored as shader
     * constants. Drop it, and say what it was. */
    if (idx >= RSX_DSP_NUM_REGS) {
        static int n = 0;
        if (PS3_LOG_FIRST(n, 8))
            fprintf(stderr, "[rsx-dispatch] method 0x%05X (arg 0x%08X) out of range -- dropped\n",
                    method, arg);
        return;
    }
    if (__builtin_expect(!s_dsp_fx_ready, 0)) dsp_fx_init();
    if (!rsx->no_seen) rsx->seen[idx]++;
    if (__builtin_expect(s_dsp_watch >= 0, 0)) dsp_watch_note(rsx, method, idx, arg);
    if (__builtin_expect(!s_dsp_fx[idx], 1)) { rsx->regs[idx] = arg; return; }
    dsp_method_fx(rsx, method, idx, arg);
}

/* A whole packet (rsx_dispatch.h). The per-word body of rsx_dispatch_method inline: the
 * methods are below 0x2000, so never out of range. */
void rsx_dispatch_methods(rsx_dispatch* rsx, u32 method, const u8* be, u32 count, int incrementing)
{
    if (__builtin_expect(!s_dsp_fx_ready, 0)) dsp_fx_init();
    const int counting = !rsx->no_seen, watching = s_dsp_watch >= 0;
    for (u32 i = 0; i < count; ) {
        const u32 m = incrementing ? ((method + i * 4u) & 0x1FFCu) : (method & 0x1FFCu);
        if (incrementing && m >= 0x1F00u && m < 0x1F80u) {      /* transform constants */
            const u32 first = (m - 0x1F00u) >> 2;
            u32 n = 32u - first;
            if (n > count - i) n = count - i;
            rsx_dispatch_const_words(rsx, first, be + (size_t)i * 4u, n);
            i += n;
            continue;
        }
        u32 w; memcpy(&w, be + (size_t)i * 4u, 4); w = __builtin_bswap32(w);
        const u32 idx = m >> 2;
        if (counting) rsx->seen[idx]++;
        if (__builtin_expect(watching, 0)) dsp_watch_note(rsx, m, idx, w);
        if (__builtin_expect(!s_dsp_fx[idx], 1)) rsx->regs[idx] = w;
        else dsp_method_fx(rsx, m, idx, w);
        i++;
    }
}

/* The rest of a register write, for the registers s_dsp_fx flags: the old body of
 * rsx_dispatch_method from here on, unchanged. */
static void dsp_method_fx(rsx_dispatch* rsx, u32 method, u32 idx, u32 arg)
{
    if (rsx->no_seen && (s_dsp_fx[idx] & DSP_FX_SEEN)) rsx->seen[idx]++;
    if (method == M_FP_ACTIVE_PROGRAM && rsx_dsp_fp_hint) rsx_dsp_fp_hint(arg);
    if (method >= M_TEX_OFFSET && method < M_TEX_OFFSET + RSX_DSP_NUM_TEXTURES * 0x20u) {
        if (rsx->regs[idx] != arg) { rsx->tex_gen[(method - M_TEX_OFFSET) >> 5]++; rsx->tex_gen_all++; }
    } else if (method >= M_TEX_SIZE1 && method < M_TEX_SIZE1 + RSX_DSP_NUM_TEXTURES * 4u) {
        if (rsx->regs[idx] != arg) { rsx->tex_gen[(method - M_TEX_SIZE1) >> 2]++; rsx->tex_gen_all++; }
    } else if (method >= M_VERTEX_TEXTURE && method < M_VERTEX_TEXTURE + RSX_DSP_NUM_VERTEX_TEXTURES * 0x20u) {
        if (rsx->regs[idx] != arg) rsx->vtex_gen++;
    }
    rsx->regs[idx] = arg;
    if ((method >= 0x1500 && method < 0x1A00) || (method >= 0x1E40 && method < 0x1E80) ||
        (method >= 0x0A80 && method < 0x0B00))
        vtx_const_fold(rsx, method, arg);
    /* RACiT's immediate-mode emulation (an inline stream built at END) only
     * for a sink without upstream's immediate_vertex hook: with both, every
     * immediate draw arrived as immediate AND inline geometry and the draw
     * engine rejected it as mixed -- A Crack in Time's post-process and
     * final composite quads, so a level never replaced the LOADING screen. */
    if (rsx->in_begin_end && !rsx->sink.immediate_vertex && imm_is_attr0_last_word(method))
        imm_emit_vertex(rsx);

    /* Completing a position emits a register-based vertex: the last word of
     * ATTR0 in any of its immediate encodings. Other attributes update the
     * current values copied with that position. Keep these writes as ordinary
     * constant state outside BEGIN/END.
     *
     * Only the float encodings used to count (DATA3F's Z, DATA4F's W).
     * Resistance's movie player sends its quad as DATA2S positions, so every
     * movie frame drew nothing and the cutscenes played on a black screen. */
    if (rsx->in_begin_end && rsx->sink.immediate_vertex &&
        (method == 0x1508 ||    /* DATA3F  Z            */
         method == 0x1C0C ||    /* DATA4F  W            */
         method == 0x1884 ||    /* DATA2F  Y            */
         method == 0x1E40 ||    /* DATA1F  X            */
         method == 0x1900 ||    /* DATA2S  (one word)   */
         method == 0x1940 ||    /* DATA4UB (one word)   */
         method == 0x1984 ||    /* DATA4S  second word  */
         method == 0x0A84))     /* SCALED4S second word */
        rsx->sink.immediate_vertex(rsx->sink.user, rsx);

    /* Transform program upload window: word goes to instruction slot
     * VP_UPLOAD_FROM_ID; the load pointer advances after every completed
     * vec4 (hardware auto-increment, confirmed against the RPCS3 oracle). */
    if (method >= M_VP_UPLOAD_INST && method < M_VP_UPLOAD_INST + 32 * 4) {
        const u32 lane = ((method - M_VP_UPLOAD_INST) >> 2) & 3;
        u32* load = &rsx->regs[M_VP_UPLOAD_FROM_ID >> 2];
        const u32 pos = *load * 4 + lane;
        if (pos < RSX_DSP_VP_WORDS && rsx->vp[pos] != arg) {
            rsx->vp[pos] = arg;
            rsx->vp_gen++;
        }
        if (lane == 3)
            (*load)++;
        return;
    }

    /* Transform constant upload window: word i of the burst writes
     * constants[VP_UPLOAD_CONST_ID + i/4][i%4]; the load pointer does NOT
     * advance. */
    if (method >= M_VP_UPLOAD_CONST && method < M_VP_UPLOAD_CONST + 32 * 4) {
        const u32 word = (method - M_VP_UPLOAD_CONST) >> 2;
        const u32 slot = rsx->regs[M_VP_UPLOAD_CONST_ID >> 2] + (word >> 2);
        if (slot < RSX_DSP_NUM_CONSTANTS) {
            rsx->constants[slot][word & 3] = arg;
            if (rsx->const_dirty_lo == rsx->const_dirty_hi) {
                rsx->const_dirty_lo = slot; rsx->const_dirty_hi = slot + 1u;
            } else {
                if (slot < rsx->const_dirty_lo) rsx->const_dirty_lo = slot;
                if (slot + 1u > rsx->const_dirty_hi) rsx->const_dirty_hi = slot + 1u;
            }
        }
        /* RSX_CONST_LOG=<lo>,<hi>: every transform-constant upload into that
         * slot range (first 400) -- what a shader's constants really were. */
        { static int lo = -2, hi = 0, n = 0;
          if (lo == -2) { const char* e = getenv("RSX_CONST_LOG"); lo = -1;
                          if (e) sscanf(e, "%d,%d", &lo, &hi); }
          if (lo >= 0 && (int)slot >= lo && (int)slot <= hi && n < 400) { n++;
              fprintf(stderr, "[const-load] c[%u].%c = 0x%08X (method 0x%04X id=%u)\n", slot,
                      "xyzw"[word & 3], arg, method, rsx->regs[M_VP_UPLOAD_CONST_ID >> 2]); } }
        return;
    }

    switch (method) {
    case M_CLEAR_BUFFERS:
        if (rsx->sink.clear)
            rsx->sink.clear(rsx->sink.user, rsx, arg);
        break;

    case M_VERTEX_BEGIN_END:
        if (arg) {
            rsx->in_begin_end = 1;
            rsx->current_primitive = arg;
            rsx->inline_len = 0;
            rsx->inline_overflow = 0;
            rsx->imm_vertices = 0;
            if (rsx->sink.begin)
                rsx->sink.begin(rsx->sink.user, rsx, arg);
        } else {
            rsx->in_begin_end = 0;
            /* Immediate-mode vertices: declare them as float4 attributes for
             * this one draw (see imm_emit_vertex). */
            u32 saved_fmt[16];
            const int imm = rsx->imm_vertices != 0;
            if (imm) {
                u32 n = 0;
                for (u32 a = 0; a < 16; a++) if (rsx->imm_attr_mask & (1u << a)) n++;
                for (u32 a = 0; a < 16; a++) {
                    saved_fmt[a] = rsx->regs[(M_VTXFMT >> 2) + a];
                    rsx->regs[(M_VTXFMT >> 2) + a] = (rsx->imm_attr_mask & (1u << a))
                        ? (2u /*F32*/ | (4u << 4) | ((n * 16u) << 8)) : 2u /* size 0: disabled */;
                }
                { static int said = 0;
                  if (!said) { said = 1;
                      fprintf(stderr, "[rsx-dispatch] immediate-mode primitive %u: %u vertices, attrs 0x%04X\n",
                              rsx->current_primitive, rsx->imm_vertices, rsx->imm_attr_mask); } }
            }
            /* Hand an inline stream over BEFORE end: the sink reads end as
             * "draw what you have", so a batch delivered after it would be
             * drawn one primitive late, or not at all. */
            if (rsx->inline_len && rsx->sink.inline_array)
                rsx->sink.inline_array(rsx->sink.user, rsx,
                                       rsx->inline_data, rsx->inline_len);
            rsx->inline_len = 0;
            if (rsx->sink.end)
                rsx->sink.end(rsx->sink.user, rsx);
            if (imm) {
                for (u32 a = 0; a < 16; a++) rsx->regs[(M_VTXFMT >> 2) + a] = saved_fmt[a];
                rsx->imm_vertices = 0;
            }
        }
        break;

    /* INLINE_ARRAY: the vertex stream travels IN the pushbuffer rather than
     * being fetched from a vertex array, so there is no (first, count) --
     * every word between BEGIN_END(prim) and BEGIN_END(0) is vertex data.
     * The layout is still the ordinary VTXFMT declaration: enabled
     * attributes packed in ascending index order, one vertex every stride
     * bytes. Store the words back in guest byte order so the consumer
     * decodes them with the same big-endian readers a vertex array uses;
     * the dispatcher never interprets them.
     *
     * A title that builds geometry this way (Guitar Hero III draws its
     * entire 2D layer as inline QUADS) previously issued draws that arrived
     * carrying no vertices at all: the backend saw BEGIN/END with nothing
     * between them and counted an empty group. */
    case M_INLINE_ARRAY:
        /* Past the cap the whole stream is dropped (inline_reserve). This
         * used to empty the buffer and go on filling it, so the draw got the
         * stream's tail alone: the time bomb's bubble lost a run of its
         * quads, a square hole wherever they fell on screen. */
        if (inline_reserve(rsx, 4u)) {
            rsx->inline_data[rsx->inline_len + 0] = (u8)(arg >> 24);
            rsx->inline_data[rsx->inline_len + 1] = (u8)(arg >> 16);
            rsx->inline_data[rsx->inline_len + 2] = (u8)(arg >> 8);
            rsx->inline_data[rsx->inline_len + 3] = (u8)arg;
            rsx->inline_len += 4;
        }
        break;

    case M_VB_VERTEX_BATCH:
        if (rsx->sink.draw_arrays)
            rsx->sink.draw_arrays(rsx->sink.user, rsx,
                                  arg & 0xFFFFFF, (arg >> 24) + 1);
        break;

    case M_VB_INDEX_BATCH:
        if (rsx->sink.draw_index_array)
            rsx->sink.draw_index_array(rsx->sink.user, rsx,
                                       arg & 0xFFFFFF, (arg >> 24) + 1);
        break;

    case M_GCM_FLIP_HEAD_0:
    case M_GCM_FLIP_HEAD_1:
    case M_GCM_DRIVER_FLIP:
        if (rsx->sink.flip)
            rsx->sink.flip(rsx->sink.user, rsx, arg);
        break;

    default:
        break;
    }
}

/* Words [first, first + n) of the transform-constant window, big-endian as
 * the FIFO holds them: rsx_dispatch_method for each of them, at once. The
 * window is most of what a frame sends (A Crack in Time's Axiom: ~90% of
 * ~380K words a frame), and a call or two per word was most of the RSX
 * thread outside the draws. */
void rsx_dispatch_const_words(rsx_dispatch* rsx, u32 first, const u8* be, u32 n)
{
    static int logging = -1;
    if (logging < 0) logging = getenv("RSX_CONST_LOG") ? 1 : 0;
    if (logging || first + n > 32u) {
        for (u32 w = 0; w < n; w++) {
            u32 v; memcpy(&v, be + w * 4u, 4);
            rsx_dispatch_method(rsx, M_VP_UPLOAD_CONST + (first + w) * 4u, __builtin_bswap32(v));
        }
        return;
    }
    const u32 ridx = (M_VP_UPLOAD_CONST >> 2) + first;
    u32* regs = &rsx->regs[ridx];
    for (u32 w = 0; w < n; w++) {
        u32 v; memcpy(&v, be + w * 4u, 4);
        regs[w] = __builtin_bswap32(v);
    }
    if (!rsx->no_seen) for (u32 w = 0; w < n; w++) rsx->seen[ridx + w]++;
    /* constants[] is one row-major array: word i of the burst lands at
     * constants[id][0] + first + i, as far as the file reaches. */
    const u32 id = rsx->regs[M_VP_UPLOAD_CONST_ID >> 2];
    const u64 start = (u64)id * 4u + first;
    if (start >= (u64)RSX_DSP_NUM_CONSTANTS * 4u) return;
    u32 cnt = n;
    if (start + cnt > (u64)RSX_DSP_NUM_CONSTANTS * 4u) cnt = (u32)((u64)RSX_DSP_NUM_CONSTANTS * 4u - start);
    memcpy(&rsx->constants[0][0] + start, regs, (size_t)cnt * 4u);
    const u32 slo = (u32)(start >> 2), shi = (u32)((start + cnt + 3u) >> 2);
    if (rsx->const_dirty_lo == rsx->const_dirty_hi) {
        rsx->const_dirty_lo = slo; rsx->const_dirty_hi = shi;
    } else {
        if (slo < rsx->const_dirty_lo) rsx->const_dirty_lo = slo;
        if (shi > rsx->const_dirty_hi) rsx->const_dirty_hi = shi;
    }
}

/* ---- getters ----------------------------------------------------------- */

u32 rsx_dsp_clear_color(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_CLEAR_COLOR_VALUE);
}

u32 rsx_dsp_clear_zstencil(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_CLEAR_DEPTH_VALUE);
}

void rsx_dsp_get_surface(const rsx_dispatch* rsx, rsx_dsp_surface* out)
{
    const u32 fmt = rsx_dsp_reg(rsx, M_RT_FORMAT);
    out->color_format = fmt & 0x1F;
    out->depth_format = (fmt >> 5) & 7;
    out->raster_type  = (fmt >> 8) & 0xF;

    const u32 h = rsx_dsp_reg(rsx, M_RT_HORIZ);
    const u32 v = rsx_dsp_reg(rsx, M_RT_VERT);
    out->clip_x = h & 0xFFFF;
    out->clip_w = h >> 16;
    out->clip_y = v & 0xFFFF;
    out->clip_h = v >> 16;
    /* Antialiased surfaces at their sample resolution (rsx_dispatch.h). A
     * texture that reads an AA surface's memory sees the sample grid: a
     * 320x180 SQUARE_ROTATED_4 target is a 640x360 image. */
    out->antialias = (fmt >> 12) & 0xF;
    out->aa_sx = (out->antialias >= 3 && out->antialias <= 5) ? 2u : 1u;
    out->aa_sy = (out->antialias == 4 || out->antialias == 5) ? 2u : 1u;
    out->clip_x *= out->aa_sx; out->clip_w *= out->aa_sx;
    out->clip_y *= out->aa_sy; out->clip_h *= out->aa_sy;

    out->color_offset[0] = rsx_dsp_reg(rsx, M_COLOR0_OFFSET);
    out->color_offset[1] = rsx_dsp_reg(rsx, M_COLOR1_OFFSET);
    out->color_offset[2] = rsx_dsp_reg(rsx, M_COLOR2_OFFSET);
    out->color_offset[3] = rsx_dsp_reg(rsx, M_COLOR3_OFFSET);
    out->color_pitch[0]  = rsx_dsp_reg(rsx, M_COLOR0_PITCH);
    out->color_pitch[1]  = rsx_dsp_reg(rsx, M_COLOR1_PITCH);
    out->color_pitch[2]  = rsx_dsp_reg(rsx, M_COLOR2_PITCH);
    out->color_pitch[3]  = rsx_dsp_reg(rsx, M_COLOR3_PITCH);
    out->color_location[0] = dma_to_location(rsx_dsp_reg(rsx, M_DMA_COLOR0));
    out->color_location[1] = dma_to_location(rsx_dsp_reg(rsx, M_DMA_COLOR1));
    out->color_location[2] = dma_to_location(rsx_dsp_reg(rsx, M_DMA_COLOR2));
    out->color_location[3] = dma_to_location(rsx_dsp_reg(rsx, M_DMA_COLOR3));
    out->color_target  = rsx_dsp_reg(rsx, M_RT_ENABLE);
    out->zeta_offset   = rsx_dsp_reg(rsx, M_ZETA_OFFSET);
    out->zeta_pitch    = rsx_dsp_reg(rsx, M_ZETA_PITCH);
    out->zeta_location = dma_to_location(rsx_dsp_reg(rsx, M_DMA_ZETA));
}

void rsx_dsp_get_viewport(const rsx_dispatch* rsx, rsx_dsp_viewport* out)
{
    const u32 h = rsx_dsp_reg(rsx, M_VIEWPORT_HORIZ);
    const u32 v = rsx_dsp_reg(rsx, M_VIEWPORT_VERT);
    out->x = h & 0xFFFF;
    out->w = h >> 16;
    out->y = v & 0xFFFF;
    out->h = v >> 16;
    for (u32 i = 0; i < 4; i++) {
        const u32 t = rsx_dsp_reg(rsx, M_VIEWPORT_TRANSLATE + i * 4);
        const u32 s = rsx_dsp_reg(rsx, M_VIEWPORT_SCALE + i * 4);
        memcpy(&out->translate[i], &t, 4);
        memcpy(&out->scale[i], &s, 4);
    }
}

void rsx_dsp_get_vertex_attr(const rsx_dispatch* rsx, u32 index, rsx_dsp_vertex_attr* out)
{
    memset(out, 0, sizeof(*out));
    if (index >= RSX_DSP_NUM_VERTEX_ATTR)
        return;
    const u32 fmt = rsx_dsp_reg(rsx, M_VTXFMT + index * 4);
    const u32 off = rsx_dsp_reg(rsx, M_VTXBUF_OFFSET + index * 4);
    out->type      = fmt & 7;
    out->size      = (fmt >> 4) & 0xF;
    out->stride    = (fmt >> 8) & 0xFF;
    out->frequency = fmt >> 16;
    out->offset    = off & 0x7FFFFFFF;
    out->location  = off >> 31;
}

void rsx_dsp_get_texture(const rsx_dispatch* rsx, u32 unit, rsx_dsp_texture* out)
{
    memset(out, 0, sizeof(*out));
    if (unit >= RSX_DSP_NUM_TEXTURES)
        return;
    const u32 base = M_TEX_OFFSET + unit * 0x20;
    const u32 fmt  = rsx_dsp_reg(rsx, base + 0x04);
    /* The offset is 31 bits; bit 31 is not part of it (RPCS3 masks it with 0x7FFFFFFF for fragment and vertex
     * textures). Taken whole, a main-memory texture bound at 0x82A22900 missed the IO lookup. The location comes from
     * the format word alone. */
    out->offset    = rsx_dsp_reg(rsx, base) & 0x7FFFFFFFu;
    out->location  = (fmt & 3) == 2 ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    out->cubemap   = (fmt >> 2) & 1;
    out->dimension = (fmt >> 4) & 0xF;
    out->format    = (fmt >> 8) & 0xFF;
    out->mipmaps   = fmt >> 16;
    out->wrap      = rsx_dsp_reg(rsx, base + 0x08);
    out->control0  = rsx_dsp_reg(rsx, base + 0x0C);
    out->enabled   = out->control0 >> 31;
    out->remap     = rsx_dsp_reg(rsx, base + 0x10);
    out->filter    = rsx_dsp_reg(rsx, base + 0x14);
    const u32 rect = rsx_dsp_reg(rsx, base + 0x18);
    out->width     = rect >> 16;
    out->height    = rect & 0xFFFF;
    out->border_color = rsx_dsp_reg(rsx, base + 0x1C);
    const u32 sz1  = rsx_dsp_reg(rsx, M_TEX_SIZE1 + unit * 4);
    out->pitch     = sz1 & 0xFFFFF;
    out->depth     = sz1 >> 20;
}

void rsx_dsp_get_vertex_texture(const rsx_dispatch* rsx, u32 unit,
                                rsx_dsp_vertex_texture* out)
{
    memset(out, 0, sizeof(*out));
    if (unit >= RSX_DSP_NUM_VERTEX_TEXTURES)
        return;
    const u32 base = M_VERTEX_TEXTURE + unit * 0x20;
    const u32 fmt  = rsx_dsp_reg(rsx, base + 0x04);
    out->offset    = rsx_dsp_reg(rsx, base + 0x00) & 0x7FFFFFFFu;   /* 31-bit offset, as above */
    out->location  = (fmt & 3) == 2 ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    out->cubemap   = (fmt >> 2) & 1;
    out->dimension = (fmt >> 4) & 0xF;
    out->format    = (fmt >> 8) & 0xFF;
    out->mipmaps   = fmt >> 16;
    out->wrap      = rsx_dsp_reg(rsx, base + 0x08);
    out->control0  = rsx_dsp_reg(rsx, base + 0x0C);
    out->enabled   = out->control0 >> 31;
    const u32 ctl3 = rsx_dsp_reg(rsx, base + 0x10);
    out->pitch     = ctl3 & 0xFFFFF;
    out->depth     = ctl3 >> 20;
    out->filter    = rsx_dsp_reg(rsx, base + 0x14);
    const u32 rect = rsx_dsp_reg(rsx, base + 0x18);
    out->width     = rect >> 16;
    out->height    = rect & 0xFFFF;
    out->border_color = rsx_dsp_reg(rsx, base + 0x1C);
}

u32 rsx_dsp_vertex_data_base_offset(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_VERTEX_DATA_BASE);
}

u32 rsx_dsp_vertex_data_base_index(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_VB_ELEMENT_BASE);
}

u32 rsx_dsp_fragment_program(const rsx_dispatch* rsx, u32* location)
{
    const u32 v = rsx_dsp_reg(rsx, M_FP_ACTIVE_PROGRAM);
    if (location)
        *location = (v & 3) == 2 ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    /* The address is 31 bits; bit 31 is not part of the offset (RPCS3 decodes NV4097_SET_SHADER_PROGRAM as bits
     * 0-30, as it masks the texture offsets above). A Crack in Time binds ~700 fragment programs a second from a
     * main-memory ring with it set (0x81F0C102 = IO 0x01F0C100): taken whole, the IO lookup missed, the local-memory
     * fallback wrapped into an all-zero guest region, and those draws got the engine's built-in program. */
    return v & 0x7FFFFFFCu;
}

u32 rsx_dsp_shader_control(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_FP_CONTROL);
}

u32 rsx_dsp_vp_start(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_VP_START_FROM_ID);
}

int rsx_dsp_restart_index_enabled(const rsx_dispatch* rsx, int index_is_u32)
{
    if (!rsx_dsp_reg(rsx, M_RESTART_INDEX_ENABLE))
        return 0;
    /* RPCS3 oracle (rsx_methods.h restart_index_enabled()): a 16-bit index
     * buffer disables restart entirely if the configured sentinel doesn't
     * fit in 16 bits, rather than truncating it. */
    if (!index_is_u32 && rsx_dsp_reg(rsx, M_RESTART_INDEX) > 0xFFFFu)
        return 0;
    return 1;
}

u32 rsx_dsp_restart_index(const rsx_dispatch* rsx)
{
    return rsx_dsp_reg(rsx, M_RESTART_INDEX);
}

void rsx_dsp_vertex_default(const rsx_dispatch* rsx, u32 index, float out[4])
{
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (index >= RSX_DSP_NUM_VERTEX_ATTR)
        return;
    u32 w[4];
    u32 any = 0;
    for (u32 i = 0; i < 4; i++) {
        w[i] = rsx_dsp_reg(rsx, M_VTX_ATTR_4F + index * 0x10 + i * 4);
        any |= w[i];
    }
    if (!any)
        return;   /* never written: hardware default (0,0,0,1) */
    memcpy(out, w, 16);
}

void rsx_dsp_get_index_array(const rsx_dispatch* rsx, rsx_dsp_index_array* out)
{
    out->offset   = rsx_dsp_reg(rsx, M_IDXBUF_OFFSET);
    const u32 fmt = rsx_dsp_reg(rsx, M_IDXBUF_FORMAT);
    out->location = fmt & 0xF;               /* location index directly     */
    out->is_u32   = ((fmt >> 4) & 0xFF) == 0; /* type 0 = u32, 1 = u16      */
}
