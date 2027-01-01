/*
 * ps3recomp - platform-neutral RSX draw engine (see rsx_draw_engine.h)
 *
 * The orchestration carried across from libs/video/rsx_live_draw.c, the
 * NV4097 -> D3D12 engine a title has shipped on. Line numbers in the comments
 * below are that file's, so the two can be read side by side; the file itself
 * is vendored and stays exactly as it is.
 *
 * What is deliberately left out, because it is not renderer behaviour a title
 * needs: the shader disk cache, movie mode and its compositor, the a010
 * probe, and every YZ_PERF_PROFILE block.
 */
#include "rsx_draw_engine.h"
#include "rsx_writewatch.h"

#include "rsx_fp_decompiler.h"
#include "rsx_primitives.h"
#include "rsx_restart_cuts.h"
#include "rsx_tiling.h"
#include "rsx_vertex_formats.h"
#include "rsx_vp_decompiler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ps3emu/log_first.h"
#if defined(__AVX2__)
#include <immintrin.h>
#endif

/* Guest memory and the RSX offset resolvers, declared the way every backend
 * that reads guest data declares them (rsx_vertex_fetch.h). */
extern u8* vm_base;
u32 cellGcmResolveLocated(int local, u32 offset);
/* cellGcmSys.c: the display buffers registered before the engine came up. */
void cellGcm_replay_display_buffers_to_engine(void);
/* Non-zero only when the offset's page is in the IO table, so a caller can
 * tell IO-mapped main memory from "assume VRAM". */
u32 cellGcmResolveIO(u32 offset);
/* The guest VM's OOB guard: the size a host backed, or 0 for "the whole 32-bit
 * space is backed and no check is needed" (runtime/memory/vm.h). */
extern u32 ppu_vm_size;

/* ------------------------------------------------------------------------- */

/* A Crack in Time carves its shadow maps (depth-only passes, 32x32 up to
 * 1024x1024) out of one pool, and Zolar Forest alone used ~190 distinct
 * (address, size) targets and 60+ zeta addresses: 128 and 64 overflowed,
 * which churned targets every frame and left later shadow maps with no depth
 * buffer at all (a dark box around Ratchet). */
/* Room for what a level churns through between two uses of a target: at
 * 512/256 A Crack in Time filled the lists within minutes (per-object 16x16
 * targets, the shadow pool, haze copies) and a target retired from them that
 * the game still sampled came back as raw VRAM: neon noise over scenery and
 * Ratchet. */
#define ENG_MAX_SURFACES   1024
/* Past ENG_MAX_SURFACES a full list gives up a target whose pixels are safe
 * (eng_surface_victim). Without the write watch a main-memory target's only
 * copy is on the GPU and can't be given up, so when every target is like that
 * the list grows into this spare room instead of losing one. */
#define ENG_SURFACE_SPARE  (ENG_MAX_SURFACES / 4)
#define ENG_SURFACE_SLOTS  (ENG_MAX_SURFACES + ENG_SURFACE_SPARE)
#define ENG_MAX_ZDEPTHS    512
#define ENG_ADDR_BUCKETS   2048u     /* power of two: the address index below */
#define ENG_MAX_TEXTURES   RSX_DRAW_ENGINE_TEXTURE_CACHE
#define ENG_TEX_INDEX      65536u    /* power of two, >= 4x ENG_MAX_TEXTURES; entries are u16 slot + 1 */
#define ENG_MAX_VTEXTURES  64
#define ENG_MAX_PIPELINES  8192
#define ENG_PIPELINE_INDEX 16384u        /* open-addressed key index, 2x the table */
#define ENG_VP_MEMO        8
#define ENG_MAX_BATCHES    256
#define ENG_PIPE_INDEX     16384     /* power of two, > 1.5x pipelines */
#define ENG_VERT_STRIDE    (RSX_DSP_NUM_VERTEX_ATTR * 16u)
#define ENG_INVALID        0xFFFFFFFFu
/* Guest textures larger than this are a misdecoded register, not an image;
 * rsx_live_draw.c rejects the same 4096 bound (2033). */
#define ENG_MAX_TEX_DIM    4096u
/* A 3D texture's slices stacked into one 2D image (eng_tex3d_ok) may be
   taller: A Crack in Time's water ripples are 24x18x512 = 24x9216. Refused
   at 4096, the unit had no image and every rippling cell of a shallow pool
   read zeros (-1 once decoded signed): a hard-edged box round Ratchet's
   feet (GitHub #213). Set only around that lookup. */
#define ENG_MAX_STACKED_H  16384u
static u32 s_eng_max_h = ENG_MAX_TEX_DIM;
/* A surface declaration beyond this is a guest pointer read as clip
 * dimensions. rsx_live_draw.c's surface-guard (2625) preserves the existing
 * target rather than destroying a live one. */
#define ENG_MAX_SURFACE_DIM 8192u

/* Cycle counters for the RSX_ENG_STATS breakdown. Off, they read 0: about a
 * dozen rdtsc per draw was measurable at 6000 draws a frame. */
static int s_eng_prof = -1;
/* Per guest frame: what the render thread did, for the frame-drop report
 * (rsx_draw_engine_frame_mark). */
static struct { u32 draws, tex_ups, pipes, surfs, snaps, zcreates; u64 tex_cyc, pipe_cyc, sink_cyc, create_cyc, snap_cyc; } s_hf;
/* v121-android.63 [vp-loop]: per guest frame, the draws whose vertex program can loop (rsx_vp_last_loops
 * when its pipeline was made) and the constants A Crack in Time's uber program loops on: c[80].y/.z = the
 * light loops' last index / end, c[398].x = their step, c[399].y = their start. Kept for the last 4 frames;
 * a [hitch] with 100 ms or more of GPU waits prints them, since the frame that hung the GPU was handed
 * over a frame or two before the one that waited for it. A draw whose loops would run long (step <= 0
 * with work to do, an end past 64, or a non-finite value) is named once per program and value. */
typedef struct { u32 frame, draws, odd; float min_step, max_y, max_z, min_start, max_rounds; } eng_loop_frame;
static eng_loop_frame s_lpf[4];
static int s_cur_pipe_loops;   /* eng_pipeline_get: the pipeline it returned can loop */
/* A raw cycle counter: the TSC on x86-64, the virtual counter on ARM64 (its
 * rate differs; every user converts through a measured rate). */
static inline u64 eng_cycles(void)
{
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
    return __builtin_ia32_rdtsc();
#elif defined(__aarch64__)
    u64 v; __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v)); return v;
#else
    return 0;
#endif
}
static inline u64 eng_rdtsc(void)
{
    if (__builtin_expect(s_eng_prof <= 0, 1)) {
        if (s_eng_prof < 0) s_eng_prof = getenv("RSX_ENG_STATS") ? 1 : 0;
        if (!s_eng_prof) return 0;
    }
    return eng_cycles();
}
/* RSX_HITCH=<ms>: a [hitch] line for every frame at least that long (rsx_draw_engine_frame_mark);
 * RSX_HITCH=off for none. v113-android.37: on by default on Android at 50 ms, so every owner
 * log says what its hitches were (a line costs nothing until a frame is that slow). */
static long eng_hitch_ms(void)
{
    static long ms = -2;
    if (ms == -2) {
        const char* e = getenv("RSX_HITCH");
        if (e && *e) ms = (*e == 'o' || *e == 'O' || *e == '-') ? -1 : atol(e);
        else {
#if defined(__ANDROID__)
            ms = 50;
#else
            ms = -1;
#endif
        }
    }
    return ms;
}
/* The frame-drop report's timers. The rare events (texture uploads, new pipelines and targets,
 * snapshots) are timed whenever [hitch] is on; the two a draw (the sink's time) only when asked
 * for (RSX_HITCH set, or RSX_ENG_STATS): at ~10,000 draws a frame that is over a million counter
 * reads a second on the render thread. It used to turn on all the stage counters above too, a
 * few dozen rdtsc a draw for numbers it never printed. */
static int s_eng_hf = -1, s_eng_hf_draw = -1;
static inline u64 eng_hf_tsc(void)
{
    if (__builtin_expect(s_eng_hf <= 0, 1)) {
        if (s_eng_hf < 0) s_eng_hf = (getenv("RSX_ENG_STATS") || eng_hitch_ms() >= 0) ? 1 : 0;
        if (!s_eng_hf) return 0;
    }
    return eng_cycles();
}
static inline u64 eng_hf_draw_tsc(void)
{
    if (__builtin_expect(s_eng_hf_draw <= 0, 1)) {
        if (s_eng_hf_draw < 0) s_eng_hf_draw = (getenv("RSX_ENG_STATS") || (getenv("RSX_HITCH") && eng_hitch_ms() >= 0)) ? 1 : 0;
        if (!s_eng_hf_draw) return 0;
    }
    return eng_cycles();
}
/* Defined with the memory budgets below. */
extern float g_rsx_res_scale;
float rsx_depth_target_scale(u32 w, u32 h);
int rsx_depth_target_is_map(u32 w, u32 h);
#define ENG_VP_CB_BYTES    ((RSX_DSP_NUM_CONSTANTS + 2) * 16u)
/* g.vp_cb changed since it was last handed to the backend / which buffer the
 * backend holds now (the depth-as-colour pass binds its own). */
static int s_vp_cb_changed = 1;
static const void* s_vp_cb_bound;
/* The bytes of g.vp_cb written since the last bind (lo >= hi: none), for a
 * backend that takes only what changed (bind_vs_constants_delta). */
static u32 s_vp_dlo = 0, s_vp_dhi = 0xFFFFFFFFu;
static inline void eng_vp_dirty(u32 lo, u32 hi)
{
    if (s_vp_dlo >= s_vp_dhi) { s_vp_dlo = lo; s_vp_dhi = hi; return; }
    if (lo < s_vp_dlo) s_vp_dlo = lo;
    if (hi > s_vp_dhi) s_vp_dhi = hi;
}
#define ENG_FP_MAX_BYTES   0x10000u

#define M_ALPHA_TEST_ENABLE   0x0304
#define M_ALPHA_FUNC          0x0308
#define M_ALPHA_REF           0x030C
#define M_BLEND_ENABLE        0x0310
#define M_BLEND_SFACTOR       0x0314
#define M_BLEND_DFACTOR       0x0318
#define M_BLEND_COLOR         0x031C
#define M_BLEND_EQUATION      0x0320
#define M_COLOR_MASK          0x0324
#define M_STENCIL_TEST_ENABLE 0x0328
#define M_STENCIL_MASK        0x032C
#define M_STENCIL_FUNC        0x0330
#define M_STENCIL_FUNC_REF    0x0334
#define M_STENCIL_FUNC_MASK   0x0338
#define M_STENCIL_OP_FAIL     0x033C
#define M_STENCIL_OP_ZFAIL    0x0340
#define M_STENCIL_OP_ZPASS    0x0344
#define M_TWO_SIDED_STENCIL   0x0348
#define M_BACK_STENCIL_FUNC   0x0350
#define M_BACK_STENCIL_OP_FAIL  0x035C
#define M_BACK_STENCIL_OP_ZFAIL 0x0360
#define M_BACK_STENCIL_OP_ZPASS 0x0364
#define M_DEPTH_BOUNDS_ENABLE 0x0380
#define M_DEPTH_BOUNDS_MIN    0x0384
#define M_DEPTH_BOUNDS_MAX    0x0388
#define M_SCISSOR_HORIZONTAL  0x08C0
#define M_SCISSOR_VERTICAL    0x08C4
#define M_DEPTH_FUNC          0x0A6C
#define M_DEPTH_WRITE         0x0A70
#define M_DEPTH_TEST_ENABLE   0x0A74
#define M_ZSTENCIL_CLEAR      0x1D8C
#define M_POLY_OFFSET_POINT   0x0A60
#define M_POLY_OFFSET_LINE    0x0A64
#define M_POLY_OFFSET_FILL    0x0A68
#define M_POLY_OFFSET_FACTOR  0x0A78
#define M_POLY_OFFSET_BIAS    0x0A7C
#define M_ZMIN_MAX_CONTROL    0x1D78

/* ---- module state -------------------------------------------------------- */

typedef struct {
    u32 location, offset;
    u32 w, h;
    u32 pitch;              /* guest bytes per row, from SET_SURFACE_PITCH */
    u32 aa_grid;            /* samples per pixel, aa_sx | aa_sy << 8          */
    rsx_be_format fmt;
    u32 handle;
    u32 feedback;          /* last immutable own-target copy, engine-owned */
    u64 color_serial;       /* g.write_serial of the last colour write, or 0 */
    int guest_dirty;        /* rendered since guest memory last got a copy   */
    int color_written;     /* a draw with colour writes has targeted it */
    u32 draws_since_present, last_clip;   /* RSX_ENG_PRESENT_LOG */
    u64 last_write, last_use;             /* g.surf_serial at the last draw into / bind of it */
    u64 synced_serial;                    /* last_write when guest memory last got its pixels */
    u32 rsx_fmt, raster;                  /* SURFACE_FORMAT colour field and type when last bound */
    u32 ww_epoch;                         /* rsx_ww epoch of the last draw into it */
    u32 mem_epoch;                        /* Android: rsx_ww epoch its memory was armed in at its
                                           * first draw (eng_surface_arm), 0 = not armed */
    u64 mem_fp;                           /* Android: its guest bytes when the GPU last drew into it
                                           * (eng_surface_fp), while mem_fp_ok */
    u32 mem_fp_frame;                     /* g.frames + 1 when that was last taken (0 = never) */
    u8  mem_fp_ok;
    u32 mem_fp_pitch;                     /* the row pitch mem_fp was taken at */
    u32 ww_check_frame;                   /* g.frames + 1 when ww_stale was last computed */
    u8  ww_stale;                         /* the game wrote its memory after that draw */
    u32 own_snap, own_snap_of;            /* the copy a draw reading this target samples, and of which handle */
    u64 own_snap_at;                      /* last_write when that copy was current */
    u32 copy_h;                           /* a copy target (made by a blit): rows [0, copy_h) hold
                                           * what the GPU copied; 0 = a drawn target, all rows */
    u8  srgb_written;                     /* its last draw ran with the sRGB write (eng_pipeline_get) */
    u32 edge_w, edge_h;                   /* eng_copy_target_edges: the texture size its edges */
    u64 edge_serial;                      /* were last spread for, and last_write then */
    u8  smp_x, smp_y;                     /* ToD: guest samples per host pixel across / down when last
                                           * drawn into (eng_aa_samples); 0 = 1 */
} eng_surface;

typedef struct {
    u32 location, offset;
    u32 w, h;
    u32 handle;
    u32 snapshot;          /* sampleable copy, or 0                        */
    u32 snap_w, snap_h;    /* the region that copy holds                    */
    int cleared;
    int had_write;
    int snapshot_valid;
    u32 zview;             /* the target itself as a texture (0.5.8), or 0 */
    int zview_valid;       /* asked for since the last write                */
    u64 depth_serial;      /* g.write_serial of the last depth write or clear */
    int guest_dirty;       /* written since guest memory last got a copy     */
    u32 zfmt, pitch;       /* SURFACE_FORMAT depth field and zeta pitch then */
    u32 conv;              /* depth_as_color of the depth at conv_serial, or 0 */
    u32 conv_w, conv_h, conv_fmt;
    u64 conv_serial;
    u32 ext_w, ext_h;      /* the largest clip it was bound with: past it,
                            * nothing was drawn or cleared (eng_clear_rect) */
    u32 dbz_copy;          /* float copy for the emulated depth-bounds test */
    u32 dbz_w, dbz_h;
    u64 dbz_serial;        /* depth_serial that copy holds                 */
    u32 as_color;          /* its D24S8 bytes as an ARGB8 target, or 0      */
    u32 used_w, used_h;    /* the area the last pass using it rendered (upstream: the clip the last write went through) */
    u32 as_color_w, as_color_h;
    int as_color_valid;
    u32 as_color_spare, spare_w, spare_h;   /* the one for the other size it is used at */
    u64 last_use;          /* g.surf_serial at the last bind: LRU eviction */
    u64 last_write;        /* g.surf_serial at the last depth-writing draw  */
    u32 ww_epoch;          /* rsx_ww epoch of the last depth write or clear */
    u32 ww_check_frame;    /* g.frames + 1 when ww_stale was last computed */
    u8  ww_stale;          /* the game wrote its memory after that */
    u32 big_frame;         /* g.frames + 1 when a pass last needed more than its shadow passes */
    u32 sh_w, sh_h;        /* the largest shadow-map pass at its address (eng_zdepth_get_alloc) */
    u32 bpp;               /* the zeta's bytes a pixel: 2 (Z16) or 4 (Z24S8); 0 = not drawn yet */
} eng_zdepth;

typedef struct {
    u32 location, offset, format, width, height, pitch, remap, cubemap;
    u32 handle;
    u32 levels;            /* the mip count it was created with */
    u32 span;              /* its byte span at `levels` (eng_texture_span) */
    u32 ww_epoch;          /* rsx_ww epoch its content was last checked in (0 = never) */
    u64 content_hash;
    u64 sparse_hash;            /* eng_texture_sparse_hash, the per-frame check */
    u32 last_full_frame;        /* g.frames of the last full content hash */
    u32 last_hash_frame;
    u64 last_use_serial;
    u32 depth;                  /* slices of a 3D texture, else 1 */
    int rewritten;              /* guest bytes rewritten by the engine itself */

    u32 last_use_frame;    /* g.frames at the last lookup: never evicted while in use */
    u32 fails;             /* creates that failed in a row: the retry waits 30 << fails frames */
} eng_texture;

typedef struct {
    u64 key;
    u32 handle;
    u8 fixed;
    u8 loops;               /* Android: [vp-loop] (v121-android.63) */
    u16 tex_used;           /* units the pixel program samples */
    u64 fp_hash;            /* eng_fp_debug_hash of the guest fragment program */
    u32 used;               /* RACiT: g.frames at the last lookup */
    u32 wpos_x;             /* RACiT: rsx_fp_wpos_tex_scan's bits (units whose coordinate is WPOS.x) */
} eng_pipeline;

typedef struct { u32 first, count; } eng_batch;

/* A vertex program's identity hash, remembered with the exact bytes it was
 * computed from: the transform program changes only on upload, but every
 * draw re-derives the pipeline key from it. */
typedef struct {
    const u8* uc;
    u32 bytes;
    u64 seed, hash;
    u8 copy[RSX_DSP_VP_INSTR * 16u];
} eng_vp_memo;

typedef struct {
    u32 location, offset, pitch, width, height;
    int valid;
} eng_display_buffer;

static struct {
    const rsx_draw_backend* be;
    int ready;
    int default_on;
    u32 width, height;

    rsx_dispatch rsx;

    eng_surface surfaces[ENG_SURFACE_SLOTS];
    u32 n_surfaces;
    eng_zdepth zdepths[ENG_MAX_ZDEPTHS];
    u32 n_zdepths;
    /* (location, offset) -> slots, as chains of slot + 1 (0 ends one). Every
     * draw asks "which target / depth buffer is at this address" once per
     * texture unit, and scanning both lists for it was most of the draw's
     * cost once they held a few hundred entries. Rebuilt when addr_dirty. */
    u16 surf_head[ENG_ADDR_BUCKETS], surf_next[ENG_SURFACE_SLOTS];
    u16 z_head[ENG_ADDR_BUCKETS], z_next[ENG_MAX_ZDEPTHS];
    int addr_dirty;
    /* Bumped whenever what a texture unit resolves to could change other
     * than through its own registers: a target or depth buffer appears,
     * is first drawn into, or a cached texture is replaced or evicted. */
    u32 bind_epoch;
    eng_texture textures[ENG_MAX_TEXTURES];
    u32 n_textures;
    u16 tex_index[ENG_TEX_INDEX];        /* identity -> textures[] + 1 */
    eng_pipeline pipelines[ENG_MAX_PIPELINES];
    u32 pipe_index[ENG_PIPE_INDEX];      /* key -> pipelines[] + 1 */
    u32 vp_cache_gen, vp_cache_start, vp_cache_instrs;
    u64 vp_cache_hash;
    int vp_uses_bbits;         /* the program has BRB/CLB: key on TRANSFORM_BRANCH_BITS */
    u32 n_pipelines;
    u16 pipeline_index[ENG_PIPELINE_INDEX];   /* pipelines[] slot + 1, 0 = empty */
    eng_vp_memo vp_memo[ENG_VP_MEMO];
    u32 vp_memo_next;
    eng_display_buffer display_buffers[8];

    u32 frames;
    u64 texture_use_serial;
    u32 guest_draws;
    u32 last_guest_draws;
    u32 last_present_surface;
    u64 surf_serial;
    u32 last_flip_buffer;
    u64 write_serial;       /* orders colour and depth writes to one address */

    /* staging: decoded texture levels, the constant blocks, the index list */
    u8* tex_staging;
    u32 tex_staging_cap;
    u8* vp_cb;
    u8* fp_cb;
    u32 fp_cb_cap;
    u32* indices;
    u32 index_cap;

    rsx_fp_constant_block fp_constants;
} g;

/* RACACIT_BLOOM (rsx_host_ui.c, live from the menu): 0 off, 1 low, 2 medium,
 * 3 high, the game's own glow. */
int g_racacit_bloom = 1;   /* 1 on, 0 off; written by the host UI thread, read per draw: relaxed atomics, a lone value */

/* RACACIT_MSAA (rsx_host_ui.c, live from the menu): 1 draws a 2x antialiased
 * pass at its sample grid, as the PS3 holds it (eng_aa_grid), 0 at its pixel
 * size. Written by the host UI thread with relaxed atomics, a lone value; the
 * walker latches it into s_msaa_on between frames (eng_present), so a frame
 * never mixes the two. */
int g_racacit_msaa = 0;
static int s_msaa_on;

/* The decompilers' HLSL. The VP decompiler builds bodies up to 192 KB. */
static char s_vs_hlsl[256 * 1024];
static char s_ps_hlsl[256 * 1024];

/* The draw accumulator: one BEGIN_END group's batches, references and cuts. */
static struct {
    /* Grown as needed: a group may carry any number of DRAW_ARRAYS /
     * DRAW_INDEX_ARRAY ranges (each at most 256 vertices). They were capped
     * at 256 ranges, and whatever came after was dropped without a word. */
    eng_batch* arr;
    u32 n_arr, cap_arr;
    eng_batch* idx;
    u32 n_idx, cap_idx;
    u32 n_packets;

    rsx_vertex_ref* refs;
    u32 n_refs, cap_refs, n_source_refs;
    int refs_remapped;
    rsx_vertex_remap ref_remap;

    u32* cuts;
    u32 n_cuts, cap_cuts;

    u8* verts;
    u64 verts_cap;
    u32 n_verts;

    /* Canonical ATTR0..15 float4 snapshots for register-based vertices.
     * Bounded separately from compact GPU staging; never fetch stale arrays. */
    float (*immediate)[RSX_DSP_NUM_VERTEX_ATTR][4];
    u32 n_immediate, cap_immediate;

    rsx_vertex_layout_plan layout;
    rsx_vertex_fetch_plan fetch_plan;
    int fetch_ok;

    /* 0.2.0.29: raw_want (set by the caller around one build) lets dc_fetch copy the guest bytes
     * instead of converting (eng_raw_build); raw says it did, with the slots' codes, strides and
     * offsets into verts. */
    int raw_want, raw;
    u8  raw_code[RSX_DSP_NUM_VERTEX_ATTR];
    u16 raw_stride[RSX_DSP_NUM_VERTEX_ATTR];
    u32 raw_off[RSX_DSP_NUM_VERTEX_ATTR];

    /* INLINE_ARRAY stream for this group, when the vertices came down the
     * FIFO rather than from a vertex array. */
    const u8* inl;
    u32 inl_bytes;
    u32 inline_dropped_at_begin;
} dc;

/* ---- guest memory -------------------------------------------------------- */

/* rsx_dsp_* locations are RSX_LOCATION_LOCAL = 0 / _MAIN = 1;
 * cellGcmResolveLocated's argument is the opposite sense (1 = local), and
 * getting that backwards resolves every VRAM object through the IO table. */
static rsx_vertex_guest_ptr_fn s_guest_reader;
static void* s_guest_user;

void rsx_draw_engine_set_guest_memory(rsx_vertex_guest_ptr_fn reader, void* user)
{
    s_guest_reader = reader;
    s_guest_user = user;
}

static const u8* eng_guest_ptr(void* user, u32 location, u32 offset,
                               u32 min_bytes)
{
    (void)user;
    if (!min_bytes || min_bytes > (256u << 20)) return NULL;
    if (s_guest_reader) return s_guest_reader(s_guest_user, location, offset, min_bytes);
    if (!vm_base) return NULL;
    const u32 ea = cellGcmResolveLocated(location == RSX_LOCATION_LOCAL, offset);
    if (!ea) return NULL;
    if (ppu_vm_size && (u64)ea + min_bytes > ppu_vm_size) return NULL;
    return vm_base + ea;
}

/* Guest memory as the engine reaches it, for the tiled range copies (rsx_tiling.h). */
static u8* eng_tiled_ptr(void* user, u32 location, u32 offset, u32 len)
{
    return (u8*)eng_guest_ptr(user, location, offset, len);
}

static const rsx_tiled_mem s_eng_mem = { eng_tiled_ptr, NULL, NULL };

/* Whether [offset, offset + len) touches a tile bound over main memory. */
static int eng_tiled(u32 location, u32 offset, u32 len)
{
    rsx_tile t;
    return rsx_tiling_find(location, offset, len, &t);
}

static u8* s_detiled;
static u32 s_detiled_cap;

/* Guest bytes as the RSX reads them: through the tiling where a tile bound
 * over main memory covers them, as they lie elsewhere. The result lasts
 * until the next call. */
static const u8* eng_guest_linear(u32 location, u32 offset, u32 len)
{
    const u8* raw = eng_guest_ptr(NULL, location, offset, len);
    if (!raw || !eng_tiled(location, offset, len)) return raw;
    if (s_detiled_cap < len) {
        u8* n = (u8*)realloc(s_detiled, len);
        if (!n) return NULL;
        s_detiled = n;
        s_detiled_cap = len;
    }
    rsx_tiled_read(&s_eng_mem, location, offset, s_detiled, len);
    return s_detiled;
}

/* Detiled copies the vertex, index and program fetches of one draw read
 * (eng_fetch_ptr). The fetch plan keeps pointers into them for the whole
 * draw, so a chunk never moves; all are reused from the next draw on. */
#define ENG_ARENA_CHUNK (1u << 20)
typedef struct eng_arena_chunk {
    struct eng_arena_chunk* next;
    u32 cap, used;
    u8 data[];
} eng_arena_chunk;
static eng_arena_chunk* s_arena;

static u8* eng_arena_alloc(u32 bytes)
{
    bytes = (bytes + 15u) & ~15u;
    for (eng_arena_chunk* c = s_arena; c; c = c->next)
        if (c->cap - c->used >= bytes) {
            u8* p = c->data + c->used;
            c->used += bytes;
            return p;
        }
    const u32 cap = bytes > ENG_ARENA_CHUNK ? bytes : ENG_ARENA_CHUNK;
    eng_arena_chunk* c = (eng_arena_chunk*)malloc(sizeof(*c) + cap);
    if (!c) return NULL;
    c->next = s_arena;
    c->cap = cap;
    c->used = bytes;
    s_arena = c;
    return c->data;
}

static void eng_arena_reset(void)
{
    for (eng_arena_chunk* c = s_arena; c; c = c->next) c->used = 0;
}

/* [offset, offset + len) read through the tiling into the arena; what
 * guest memory does not back reads as zero. */
static const u8* eng_fetch_detiled(u32 location, u32 offset, u32 len)
{
    if ((u64)offset + len > 0x100000000ull) len = (u32)(0x100000000ull - offset);
    u8* p = len ? eng_arena_alloc(len) : NULL;
    if (p) rsx_tiled_read(&s_eng_mem, location, offset, p, len);
    return p;
}

/* eng_guest_ptr for the vertex, index and program fetches: a range that
 * touches a tiled main-memory region comes back detiled, valid until the
 * next draw. */
static const u8* eng_fetch_ptr(void* user, u32 location, u32 offset, u32 min_bytes)
{
    const u8* raw = eng_guest_ptr(user, location, offset, min_bytes);
    if (!raw || !eng_tiled(location, offset, min_bytes)) return raw;
    return eng_fetch_detiled(location, offset, min_bytes);
}

/* FNV-1a over 8-byte words (then the tail bytewise): an in-process cache
 * key, so it only has to be stable within a run, and per draw it hashes a
 * vertex program of up to 544 x 16 bytes -- bytewise that was a third of
 * the engine's time per draw. */
static u64 eng_fnv1a(const void* data, u32 n, u64 hash)
{
    const u8* p = (const u8*)data;
    u32 i = 0;
    for (; i + 8 <= n; i += 8) { u64 w; memcpy(&w, p + i, 8); hash ^= w; hash *= 1099511628211ull; }
    /* A 4-byte tail (most callers hash one u32 field) as one step, not four:
     * the render-state key alone was ~120 dependent multiplies a draw. */
    for (; i + 4 <= n; i += 4) { u32 w; memcpy(&w, p + i, 4); hash ^= w; hash *= 1099511628211ull; }
    for (; i < n; i++) { hash ^= p[i]; hash *= 1099511628211ull; }
    return hash;
}

/* eng_fnv1a(uc, bytes, seed) for a vertex program, reused while the bytes
 * are unchanged. A byte compare is far cheaper than the byte-serial hash. */
static u64 eng_vp_hash(const u8* uc, u32 bytes, u64 seed)
{
    if (bytes > sizeof g.vp_memo[0].copy) return eng_fnv1a(uc, bytes, seed);
    for (u32 i = 0; i < ENG_VP_MEMO; i++) {
        eng_vp_memo* m = &g.vp_memo[i];
        if (m->uc == uc && m->bytes == bytes && m->seed == seed &&
            !memcmp(m->copy, uc, bytes))
            return m->hash;
    }
    eng_vp_memo* m = &g.vp_memo[g.vp_memo_next++ % ENG_VP_MEMO];
    m->uc = uc;
    m->bytes = bytes;
    m->seed = seed;
    memcpy(m->copy, uc, bytes);
    m->hash = eng_fnv1a(uc, bytes, seed);
    return m->hash;
}

static u32 eng_pipeline_slot(u64 key)
{
    return (u32)((key ^ (key >> 29)) * 0x9E3779B97F4A7C15ull >> 40) & (ENG_PIPELINE_INDEX - 1u);
}
/* xxh64-style 4-lane hash: validating a cached draw hashes its raw guest
 * bytes on every use, so this has to run at memory speed. */
static inline u64 eng_rotl(u64 x, int r) { return (x << r) | (x >> (64 - r)); }
static u64 eng_hash_bytes(const void* data, size_t n, u64 seed)
{
    const u64 P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full;
    const u8* p = (const u8*)data;
    u64 a = seed + P1 + P2, b = seed + P2, c = seed, d = seed - P1;
    while (n >= 32) {
        u64 w[4]; memcpy(w, p, 32);
        a = eng_rotl(a + w[0] * P2, 31) * P1;
        b = eng_rotl(b + w[1] * P2, 31) * P1;
        c = eng_rotl(c + w[2] * P2, 31) * P1;
        d = eng_rotl(d + w[3] * P2, 31) * P1;
        p += 32; n -= 32;
    }
    u64 h = eng_rotl(a, 1) + eng_rotl(b, 7) + eng_rotl(c, 12) + eng_rotl(d, 18) + n;
    while (n >= 8) { u64 w; memcpy(&w, p, 8); h = eng_rotl(h ^ (eng_rotl(w * P2, 31) * P1), 27) * P1; p += 8; n -= 8; }
    while (n) { h = eng_rotl(h ^ (*p * P1), 11) * P2; p++; n--; }
    h ^= h >> 33; h *= P2; h ^= h >> 29;
    return h;
}

/* 0.2.0.20: the geometry checks' hashing (eng_hash_long, 6.9% of the walker in the 0.2.0.17 profile at
 * the galacton_ship spawn view, ~80 MB a second) waits on its loads: nearly all its samples sit on the
 * instructions after them. The ranges are short (index runs ~800 bytes, a kept entry's check ~6 KB in
 * a few ranges), written by the title on other cores each frame, so each one starts cold and the
 * hardware prefetcher only catches up partway in. Asking for the first lines of every range at once,
 * and for lines 512 bytes ahead while hashing, overlaps those misses. A prefetch changes no result.
 * RACACIT_HASH_PREFETCH=0: off. */
static int s_hpf = -1;
static inline int eng_hpf_on(void)
{
    if (__builtin_expect(s_hpf < 0, 0)) { const char* e = getenv("RACACIT_HASH_PREFETCH"); s_hpf = !(e && *e == '0'); }
    return s_hpf;
}
/* The first lines of a range about to be read (up to 512 bytes). */
static inline void eng_pf_head(const void* data, size_t n)
{
    const char* const p = (const char*)data;
    const size_t k = n < 512u ? n : 512u;
    for (size_t o = 0; o < k; o += 64u) __builtin_prefetch(p + o, 0, 3);
}

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
/* Content hash for long runs (geometry and texture validation hash their raw
 * guest bytes, megabytes a frame in a city): an XXH3-style accumulator --
 * per 64-byte stripe, (data ^ key) lo*hi 32x32->64 products plus the data
 * with its 64-bit halves swapped, eight 64-bit lanes in four SSE2 registers,
 * scrambled every 1 KB -- about three times the scalar loop's speed. Only
 * ever compared with itself within a run. */
static const u64 s_eng_secret[24] = {
    0xBE4BA423396CFEB8ull, 0x1CAD21F72C81017Cull, 0xDB979083E96DD4DEull, 0x1F67B3B7A4A44072ull,
    0x78E5C0CC4EE679CBull, 0x2172FFCC7DD05A82ull, 0x8E2443F7744608B8ull, 0x4C263A81E69035E0ull,
    0xCB00C391BB52283Cull, 0xA32E531B8B65D088ull, 0x4EF90DA297486471ull, 0xD8ACDEA946EF1938ull,
    0x3F349CE33F76FAA8ull, 0x1D4F0BC7C7BBDCF9ull, 0x3159B4CD4BE0518Aull, 0x647378D9C97E9FC8ull,
    0xC3EBD33483ACC5EAull, 0xEB6313FAFFA081C5ull, 0x49DAF0B751DD0D17ull, 0x9E68D429265516D3ull,
    0xFCA1477D58BE162Bull, 0xCE31D07AD1B8F88Full, 0x280416958F3ACB45ull, 0x7E404BBBCAFBD7AFull };
static u64 eng_hash_long(const void* data, size_t n, u64 seed)
{
    const u8* p = (const u8*)data;
    __m128i acc[4];
    acc[0] = _mm_set_epi64x((long long)0x9E3779B185EBCA87ull, (long long)(seed ^ 0xC2B2AE3D27D4EB4Full));
    acc[1] = _mm_set_epi64x((long long)0x165667B19E3779F9ull, (long long)(seed + 0x27D4EB2F165667C5ull));
    acc[2] = _mm_set_epi64x((long long)0x85EBCA77C2B2AE63ull, (long long)(seed - 0x85EBCA77C2B2AE63ull));
    acc[3] = _mm_set_epi64x((long long)0x27D4EB2F165667C5ull, (long long)(seed ^ 0x9E3779B97F4A7C15ull));
    const __m128i prime = _mm_set1_epi32((int)0x9E3779B1u);
    const size_t stripes = n / 64u;
    const int pf = eng_hpf_on();
    if (pf) eng_pf_head(p + 64, n > 64u ? n - 64u : 0u);
    for (size_t st = 0; st < stripes; st++) {
        const u8* q = p + st * 64u;
        if (pf && st * 64u + 512u < n) __builtin_prefetch(q + 512, 0, 3);
        const u8* k = (const u8*)s_eng_secret + (st & 15u) * 8u;
        for (int i = 0; i < 4; i++) {
            const __m128i d = _mm_loadu_si128((const __m128i*)(q + i * 16));
            const __m128i dk = _mm_xor_si128(d, _mm_loadu_si128((const __m128i*)(k + i * 16)));
            const __m128i prod = _mm_mul_epu32(dk, _mm_shuffle_epi32(dk, _MM_SHUFFLE(0, 3, 0, 1)));
            acc[i] = _mm_add_epi64(acc[i], _mm_add_epi64(prod, _mm_shuffle_epi32(d, _MM_SHUFFLE(1, 0, 3, 2))));
        }
        if ((st & 15u) == 15u)
            for (int i = 0; i < 4; i++) {
                __m128i a = _mm_xor_si128(acc[i], _mm_srli_epi64(acc[i], 47));
                a = _mm_xor_si128(a, _mm_loadu_si128((const __m128i*)((const u8*)s_eng_secret + 128 + i * 16)));
                const __m128i lo = _mm_mul_epu32(a, prime);
                const __m128i hi = _mm_mul_epu32(_mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 1, 1)), prime);
                acc[i] = _mm_add_epi64(lo, _mm_slli_epi64(hi, 32));
            }
    }
    u64 lanes[8];
    for (int i = 0; i < 4; i++) _mm_storeu_si128((__m128i*)(lanes + i * 2), acc[i]);
    u64 h = eng_hash_bytes(p + stripes * 64u, n - stripes * 64u, seed ^ (u64)n);
    for (int i = 0; i < 8; i++) h = eng_rotl(h ^ (lanes[i] * 0xC2B2AE3D27D4EB4Full), 27) * 0x9E3779B185EBCA87ull;
    h ^= h >> 33; h *= 0xC2B2AE3D27D4EB4Full; h ^= h >> 29;
    return h;
}
#elif defined(__aarch64__)
#include <arm_neon.h>
/* The same accumulator in NEON (Android/arm64), lane for lane the SSE2 one:
 * vmull_u32 of the narrowed low and high halves is _mm_mul_epu32's lo*hi
 * product, vextq_u64 the 64-bit half swap. Without it arm64 took the scalar
 * loop -- three times slower on megabytes a frame. */
static const u64 s_eng_secret[24] = {
    0xBE4BA423396CFEB8ull, 0x1CAD21F72C81017Cull, 0xDB979083E96DD4DEull, 0x1F67B3B7A4A44072ull,
    0x78E5C0CC4EE679CBull, 0x2172FFCC7DD05A82ull, 0x8E2443F7744608B8ull, 0x4C263A81E69035E0ull,
    0xCB00C391BB52283Cull, 0xA32E531B8B65D088ull, 0x4EF90DA297486471ull, 0xD8ACDEA946EF1938ull,
    0x3F349CE33F76FAA8ull, 0x1D4F0BC7C7BBDCF9ull, 0x3159B4CD4BE0518Aull, 0x647378D9C97E9FC8ull,
    0xC3EBD33483ACC5EAull, 0xEB6313FAFFA081C5ull, 0x49DAF0B751DD0D17ull, 0x9E68D429265516D3ull,
    0xFCA1477D58BE162Bull, 0xCE31D07AD1B8F88Full, 0x280416958F3ACB45ull, 0x7E404BBBCAFBD7AFull };
static u64 eng_hash_long(const void* data, size_t n, u64 seed)
{
    const u8* p = (const u8*)data;
    uint64x2_t acc[4];
    acc[0] = vcombine_u64(vcreate_u64(seed ^ 0xC2B2AE3D27D4EB4Full), vcreate_u64(0x9E3779B185EBCA87ull));
    acc[1] = vcombine_u64(vcreate_u64(seed + 0x27D4EB2F165667C5ull), vcreate_u64(0x165667B19E3779F9ull));
    acc[2] = vcombine_u64(vcreate_u64(seed - 0x85EBCA77C2B2AE63ull), vcreate_u64(0x85EBCA77C2B2AE63ull));
    acc[3] = vcombine_u64(vcreate_u64(seed ^ 0x9E3779B97F4A7C15ull), vcreate_u64(0x27D4EB2F165667C5ull));
    const uint32x2_t prime = vdup_n_u32(0x9E3779B1u);
    const size_t stripes = n / 64u;
    const int pf = eng_hpf_on();
    if (pf) eng_pf_head(p + 64, n > 64u ? n - 64u : 0u);
    for (size_t st = 0; st < stripes; st++) {
        const u8* q = p + st * 64u;
        if (pf && st * 64u + 512u < n) __builtin_prefetch(q + 512, 0, 3);
        const u8* k = (const u8*)s_eng_secret + (st & 15u) * 8u;
        for (int i = 0; i < 4; i++) {
            const uint64x2_t d = vreinterpretq_u64_u8(vld1q_u8(q + i * 16));
            const uint64x2_t dk = veorq_u64(d, vreinterpretq_u64_u8(vld1q_u8(k + i * 16)));
            const uint64x2_t prod = vmull_u32(vmovn_u64(dk), vshrn_n_u64(dk, 32));
            acc[i] = vaddq_u64(acc[i], vaddq_u64(prod, vextq_u64(d, d, 1)));
        }
        if ((st & 15u) == 15u)
            for (int i = 0; i < 4; i++) {
                uint64x2_t a = veorq_u64(acc[i], vshrq_n_u64(acc[i], 47));
                a = veorq_u64(a, vreinterpretq_u64_u8(vld1q_u8((const u8*)s_eng_secret + 128 + i * 16)));
                const uint64x2_t lo = vmull_u32(vmovn_u64(a), prime);
                const uint64x2_t hi = vmull_u32(vshrn_n_u64(a, 32), prime);
                acc[i] = vaddq_u64(lo, vshlq_n_u64(hi, 32));
            }
    }
    u64 lanes[8];
    for (int i = 0; i < 4; i++) vst1q_u64(lanes + i * 2, acc[i]);
    u64 h = eng_hash_bytes(p + stripes * 64u, n - stripes * 64u, seed ^ (u64)n);
    for (int i = 0; i < 8; i++) h = eng_rotl(h ^ (lanes[i] * 0xC2B2AE3D27D4EB4Full), 27) * 0x9E3779B185EBCA87ull;
    h ^= h >> 33; h *= 0xC2B2AE3D27D4EB4Full; h ^= h >> 29;
    return h;
}
#else
#define eng_hash_long eng_hash_bytes
#endif

/* ---- render state -------------------------------------------------------- */

/* PS3RECOMP_ENG_DEPTH_CLAMP=0: always clip at the near and far planes, as
 * before SET_ZMIN_MAX_CONTROL was honoured. */
static int eng_depth_clamp_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("PS3RECOMP_ENG_DEPTH_CLAMP");
        on = !(e && *e && atoi(e) == 0);
    }
    return on;
}

/* RACiT: the engine draws an antialiased pass at its sample grid itself
 * (eng_aa_grid: 4x always, 2x with RACACIT_MSAA), with its scissor, viewport
 * and WPOS scaled to match. Upstream's rsx_dsp_get_surface now reports an
 * antialiased surface's clip in samples already (f752e40f); undone here so
 * the two do not compound. */
static void eng_get_surface(const rsx_dispatch* rsx, rsx_dsp_surface* sf)
{
    rsx_dsp_get_surface(rsx, sf);
    if (sf->aa_sx > 1u) { sf->clip_x /= sf->aa_sx; sf->clip_w /= sf->aa_sx; }
    if (sf->aa_sy > 1u) { sf->clip_y /= sf->aa_sy; sf->clip_h /= sf->aa_sy; }
    sf->aa_sx = sf->aa_sy = 1u;
}

void rsx_draw_engine_decode_render_state(const rsx_dispatch* rsx,
                                         rsx_be_render_state* rs)
{
    memset(rs, 0, sizeof(*rs));
    rs->alpha_test_enable = rsx_dsp_reg(rsx, M_ALPHA_TEST_ENABLE) & 1;
    rs->alpha_func   = rsx_dsp_reg(rsx, M_ALPHA_FUNC);
    /* The RSX takes a compare in either encoding: 0..7 is 0x200..0x207
     * (RPCS3 to_comparison_function accepts both). A Crack in Time draws its
     * teleport and pad-shimmer refraction quads with the test on and func 0,
     * NEVER: the console discards every pixel. Read as "not a compare" (so
     * ALWAYS), each quad landed opaque -- blending is off -- as a hard-edged
     * block of displaced scene. */
    if (rs->alpha_func < 8u) rs->alpha_func |= 0x0200u;
    rs->alpha_ref_raw = rsx_dsp_reg(rsx, M_ALPHA_REF);
    rsx_dsp_surface sf;
    eng_get_surface(rsx, &sf);
    rs->alpha_ref_format = sf.color_format;
    rs->rt_fp16 = sf.color_format == RSX_SURFACE_FMT_F_W16Z16Y16X16;
    rs->blend_enable = rsx_dsp_reg(rsx, M_BLEND_ENABLE) & 1;
    const u32 sfac = rsx_dsp_reg(rsx, M_BLEND_SFACTOR);
    const u32 dfac = rsx_dsp_reg(rsx, M_BLEND_DFACTOR);
    const u32 eq   = rsx_dsp_reg(rsx, M_BLEND_EQUATION);
    rs->sf_rgb = sfac & 0xFFFF; rs->sf_a = sfac >> 16;
    rs->df_rgb = dfac & 0xFFFF; rs->df_a = dfac >> 16;
    rs->eq_rgb = eq & 0xFFFF;   rs->eq_a = eq >> 16;
    rs->depth_test  = rsx_dsp_reg(rsx, M_DEPTH_TEST_ENABLE) & 1;
    rs->depth_write = rsx_dsp_reg(rsx, M_DEPTH_WRITE) & 1;
    rs->depth_func  = rsx_dsp_reg(rsx, M_DEPTH_FUNC);
    rs->cull_enable = rsx_dsp_reg(rsx, 0x183C) & 1;
    rs->cull_face   = rsx_dsp_reg(rsx, 0x1830);
    rs->front_face  = rsx_dsp_reg(rsx, 0x1834);
    /* The RAW register: a game-written 0 is a real "write no colour channel"
     * (a depth-prime pass), and rsx_dispatch_init seeds the nv40 reset value
     * so never-written reads as all-on. */
    rs->color_mask  = rsx_dsp_reg(rsx, M_COLOR_MASK);
    rs->color_mask_mrt = rsx_dsp_reg(rsx, 0x0370) & 0xFFF0u;
    rs->blend_mrt      = rsx_dsp_reg(rsx, 0x036C) & 0xEu;
    rs->stencil_enable    = rsx_dsp_reg(rsx, M_STENCIL_TEST_ENABLE) & 1;
    rs->stencil_two_sided = rsx_dsp_reg(rsx, M_TWO_SIDED_STENCIL) & 1;
    rs->s_func       = rsx_dsp_reg(rsx, M_STENCIL_FUNC);
    rs->s_func_mask  = rsx_dsp_reg(rsx, M_STENCIL_FUNC_MASK) & 0xFF;
    rs->s_write_mask = rsx_dsp_reg(rsx, M_STENCIL_MASK) & 0xFF;
    rs->s_fail       = rsx_dsp_reg(rsx, M_STENCIL_OP_FAIL);
    rs->s_zfail      = rsx_dsp_reg(rsx, M_STENCIL_OP_ZFAIL);
    rs->s_zpass      = rsx_dsp_reg(rsx, M_STENCIL_OP_ZPASS);
    rs->bs_func      = rsx_dsp_reg(rsx, M_BACK_STENCIL_FUNC);
    rs->bs_fail      = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_FAIL);
    rs->bs_zfail     = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_ZFAIL);
    rs->bs_zpass     = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_ZPASS);
    rs->depth_bounds_test = rsx_dsp_reg(rsx, M_DEPTH_BOUNDS_ENABLE) & 1;
    /* SET_ZMIN_MAX_CONTROL (cellGcmSetZMinMaxControl): bits 0-3 clip at the
     * near and far planes, 4-7 clamp the depth, 8-11 clip ignoring W; reset
     * value 1 (rsx_dispatch_init). As RPCS3's Vulkan renderer: clamp when the
     * clamp is on or near/far clipping is off. Shadow-map passes draw their
     * casters this way ("pancaking"): a caster between the light and the
     * cascade's near plane lands on depth 0 instead of being cut away, so
     * clipped, the shadows of tall objects vanish from the near cascade. */
    {
        const u32 z = rsx_dsp_reg(rsx, M_ZMIN_MAX_CONTROL);
        rs->depth_clamp = eng_depth_clamp_on() && ((z & 0xF0u) != 0 || (z & 0x0Fu) == 0);
    }
    rs->poly_offset_fill = rsx_dsp_reg(rsx, 0x0A68) & 1;          /* POLY_OFFSET_FILL_ENABLE */
    { const u32 sfac = rsx_dsp_reg(rsx, 0x0A78), bias = rsx_dsp_reg(rsx, 0x0A7C);
      memcpy(&rs->poly_scale, &sfac, 4); memcpy(&rs->poly_bias, &bias, 4); }
    if (!rs->poly_offset_fill || !(rs->poly_scale == rs->poly_scale) || !(rs->poly_bias == rs->poly_bias))
        rs->poly_scale = rs->poly_bias = 0.0f;
    /* What a disabled stage would use is not state: A Crack in Time leaves
     * junk in the blend factor registers while blending is off (0x40/0xFFFF/
     * 0x4D/0x1F...), and every new junk value made a new pipeline -- 8192 in
     * five minutes of Zolar Forest, the table full and draws dropped, a
     * driver compile (a hitch) per pipeline and memory growing all along.
     * Each field reads as the reset value its disabled stage implies. */
    if (!rs->blend_enable) {
        rs->sf_rgb = rs->sf_a = 0x0001u; rs->df_rgb = rs->df_a = 0x0000u;   /* ONE, ZERO */
        rs->eq_rgb = rs->eq_a = 0x8006u;                                    /* FUNC_ADD */
    }
    if (!rs->alpha_test_enable) rs->alpha_func = 0x0207u;                  /* ALWAYS */
    if (!rs->depth_test) { rs->depth_func = 0x0207u; rs->depth_write = 0; }  /* GL: no test, no write */
    if (!rs->cull_enable) rs->cull_face = 0x0405u;                          /* BACK; front_face stays: two-sided stencil reads it */
    if (!rs->stencil_enable) {
        rs->stencil_two_sided = 0;
        rs->s_func = 0x0207u; rs->s_func_mask = rs->s_write_mask = 0xFFu;
        rs->s_fail = rs->s_zfail = rs->s_zpass = 0x1E00u;                    /* KEEP */
    }
    if (!rs->stencil_two_sided) { rs->bs_func = 0; rs->bs_fail = rs->bs_zfail = rs->bs_zpass = 0; }
}

u64 rsx_draw_engine_hash_render_state(const rsx_be_render_state* rs, u64 hash)
{
#define ENG_HASH_FIELD(name) hash = eng_fnv1a(&rs->name, sizeof(rs->name), hash)
    /* The alpha REFERENCE is deliberately absent: it lives in the fragment
     * constant block, so a title animating a fade must not compile a new
     * pipeline per frame. Enable and compare mode still select a variant.
     * Every field is listed by name so struct padding can never be identity
     * (rsx_live_draw.c:3151-3185). */
    ENG_HASH_FIELD(alpha_test_enable);
    ENG_HASH_FIELD(alpha_func);
    ENG_HASH_FIELD(blend_enable);
    ENG_HASH_FIELD(sf_rgb);
    ENG_HASH_FIELD(df_rgb);
    ENG_HASH_FIELD(sf_a);
    ENG_HASH_FIELD(df_a);
    ENG_HASH_FIELD(eq_rgb);
    ENG_HASH_FIELD(eq_a);
    ENG_HASH_FIELD(depth_test);
    ENG_HASH_FIELD(depth_write);
    ENG_HASH_FIELD(depth_func);
    ENG_HASH_FIELD(cull_enable);
    ENG_HASH_FIELD(cull_face);
    ENG_HASH_FIELD(front_face);
    ENG_HASH_FIELD(color_mask);
    ENG_HASH_FIELD(color_mask_mrt);
    ENG_HASH_FIELD(blend_mrt);
    ENG_HASH_FIELD(rt_fp16);
    ENG_HASH_FIELD(stencil_enable);
    ENG_HASH_FIELD(stencil_two_sided);
    ENG_HASH_FIELD(s_func);
    ENG_HASH_FIELD(s_func_mask);
    ENG_HASH_FIELD(s_write_mask);
    ENG_HASH_FIELD(s_fail);
    ENG_HASH_FIELD(s_zfail);
    ENG_HASH_FIELD(s_zpass);
    ENG_HASH_FIELD(bs_func);
    ENG_HASH_FIELD(bs_fail);
    ENG_HASH_FIELD(bs_zfail);
    ENG_HASH_FIELD(bs_zpass);
    ENG_HASH_FIELD(depth_bounds_test);
    ENG_HASH_FIELD(depth_clamp);
    ENG_HASH_FIELD(poly_offset_fill);
#undef ENG_HASH_FIELD
    return hash;
}

/* ---- topology expansion -------------------------------------------------- */

/* Every expansion is bounded by the restart cuts, so a strip that the guest
 * broke with the sentinel index gets no connecting triangle across the break.
 * Missing that decode is what upstream's aa7fb63 records as "the exploded
 * spiky mesh that occluded the scene". */
u32 rsx_draw_engine_topology_index_count(u32 primitive, u32 source_refs,
                                         const u32* cuts, u32 cut_count)
{
    const u32 segments = cut_count + 1;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES:
        return source_refs - source_refs % 3u;
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_POLYGON: {
        u32 total = 0;
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            (void)begin;
            if (count >= 3) total += (count - 2) * 3;
        }
        return total;
    }
    case RSX_PRIMITIVE_QUAD_STRIP: {
        /* Two vertices per quad after the first pair, so a segment of n
         * carries (n - 2) / 2 quads and an odd trailing vertex is dropped. */
        u32 total = 0;
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            (void)begin;
            if (count >= 4) total += ((count - 2u) / 2u) * 6u;
        }
        return total;
    }
    case RSX_PRIMITIVE_QUADS:
        return (source_refs / 4u) * 6u;
    default:
        return 0;
    }
}

static u32 eng_topology_vertex(const u32* occurrence_to_unique, u32 occurrence)
{
    return occurrence_to_unique ? occurrence_to_unique[occurrence] : occurrence;
}

void rsx_draw_engine_write_topology_indices(u32 primitive, u32 source_refs,
                                            const u32* cuts, u32 cut_count,
                                            const u32* occurrence_to_unique,
                                            u32* indices)
{
    u32 write = 0;
    const u32 segments = cut_count + 1;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES: {
        const u32 count = source_refs - source_refs % 3u;
        for (u32 o = 0; o < count; o++)
            indices[write++] = eng_topology_vertex(occurrence_to_unique, o);
        break;
    }
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 3) continue;
            /* Odd triangles swap their first two vertices, so the whole strip
             * keeps one winding. */
            for (u32 i = 0; i + 2 < count; i++) {
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + (i & 1u));
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + 1u - (i & 1u));
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + 2u);
            }
        }
        break;
    /* A polygon is a convex fan around its own first vertex, which is what
     * both of this tree's other renderers make of one. */
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_POLYGON:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 3) continue;
            for (u32 i = 1; i + 1 < count; i++) {
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + i);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + i + 1u);
            }
        }
        break;
    case RSX_PRIMITIVE_QUAD_STRIP:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 4) continue;
            /* Every quad is split along the diagonal between the two pairs,
             * so each one keeps the strip's winding without alternating the
             * way a triangle strip has to; a cut simply starts the pairing
             * again from the segment's own first vertex. This is the
             * expansion the vtable path's emit_vertices performs. */
            for (u32 q = 0; q + 3 < count; q += 2) {
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 1u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 2u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 1u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 3u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 2u);
            }
        }
        break;
    case RSX_PRIMITIVE_QUADS:
        for (u32 q = 0; q < source_refs / 4u; q++) {
            const u32 base = q * 4u;
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 1u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 2u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 2u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 3u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base);
        }
        break;
    default:
        break;
    }
}

/* Does this primitive become an indexed triangle list, and is the index buffer
 * needed at all? rsx_vertex_topology_plan answers that for the reference
 * engine, whose own expansion stops at quads. Quad strips and polygons are
 * this engine's, so their two cases are decided here rather than in the
 * shared helper, which the vendored rsx_live_draw.c also calls. */
static int eng_topology_rebuild(u32 primitive, int refs_remapped, int* indexed)
{
    if (primitive == RSX_PRIMITIVE_QUAD_STRIP ||
        primitive == RSX_PRIMITIVE_POLYGON) {
        (void)refs_remapped;
        *indexed = 1;
        return 1;
    }
    return rsx_vertex_topology_plan(primitive, refs_remapped, indexed);
}

/* ---- surfaces ------------------------------------------------------------ */

static rsx_be_format eng_surface_format(u32 color_format)
{
    switch (color_format & 0x1Fu) {
    case RSX_SURFACE_FMT_F_W16Z16Y16X16: return RSX_BE_FMT_R16G16B16A16F;
    case 0x0C: return RSX_BE_FMT_R32G32B32A32F;
    case 0x0D: return RSX_BE_FMT_R32F;
    default:   return RSX_BE_FMT_R8G8B8A8;
    }
}

/* Decode the guest's own bytes behind a colour surface into host R,G,B,A rows
 * so a freshly created target starts with what the title CPU-initialised it
 * to. Returns the staging pointer, or NULL when the bytes are unreadable or
 * the format is not one the decoder handles. */
static const void* eng_surface_seed(u32 location, u32 offset, u32 w, u32 h,
                                    rsx_be_format fmt, u32* out_row_bytes)
{
    *out_row_bytes = 0;
    if (fmt != RSX_BE_FMT_R8G8B8A8) return NULL;
    /* Only a surface in IO-mapped MAIN memory is seeded. RSX local memory is
     * reserved and not backed by this tree's guest VM -- runtime/memory/vm.h
     * maps the whole space PROT_NONE and commits main memory and the stacks,
     * leaving a runner to commit what its own title needs -- so reading a VRAM
     * surface's backing would fault long before it could help. Both halves are
     * checked: the DMA context says which space the offset is in, and the IO
     * table says the page is really mapped. */
    if (location != RSX_LOCATION_MAIN ||
        (!s_guest_reader && !cellGcmResolveIO(offset))) return NULL;
    rsx_tex_layout tl;
    /* A8R8G8B8 with the LN bit: a surface is linear, never swizzled. */
    rsx_texture_layout(0x85u | 0x20u, w, h, &tl);
    if (!tl.face_bytes || !tl.dst_row_bytes) return NULL;
    const u8* src = eng_guest_linear(location, offset, tl.face_bytes);
    if (!src) return NULL;
    const u32 bytes = tl.dst_row_bytes * tl.rows;
    if (g.tex_staging_cap < bytes) {
        u8* n = (u8*)realloc(g.tex_staging, bytes);
        if (!n) return NULL;
        g.tex_staging = n;
        g.tex_staging_cap = bytes;
    }
    rsx_texture_decode(g.tex_staging, tl.dst_row_bytes, src, w, h, &tl,
                       rsx_texture_argb_is_rgba());
    *out_row_bytes = tl.dst_row_bytes;
    return g.tex_staging;
}

static inline u32 eng_addr_bucket(u32 location, u32 offset)
{
    return (u32)(((((u64)location << 32) | offset) * 0x9E3779B97F4A7C15ull) >> 53) & (ENG_ADDR_BUCKETS - 1u);
}
static void eng_addr_index(void)
{
    if (!g.addr_dirty) return;
    g.addr_dirty = 0;
    memset(g.surf_head, 0, sizeof g.surf_head);
    memset(g.z_head, 0, sizeof g.z_head);
    for (u32 i = g.n_surfaces; i-- > 0;) {
        if (!g.surfaces[i].handle) continue;
        const u32 b = eng_addr_bucket(g.surfaces[i].location, g.surfaces[i].offset);
        g.surf_next[i] = g.surf_head[b]; g.surf_head[b] = (u16)(i + 1u);
    }
    for (u32 i = g.n_zdepths; i-- > 0;) {
        const u32 b = eng_addr_bucket(g.zdepths[i].location, g.zdepths[i].offset);
        g.z_next[i] = g.z_head[b]; g.z_head[b] = (u16)(i + 1u);
    }
}
/* The colour targets (with a handle) / depth buffers at an address, in slot
 * order: for (i = eng_surf_first(l, o); i != ENG_INVALID; i = eng_surf_next(i)). */
static inline u32 eng_surf_from(u32 link, u32 location, u32 offset)
{
    for (; link; link = g.surf_next[link - 1u])
        if (g.surfaces[link - 1u].location == location && g.surfaces[link - 1u].offset == offset)
            return link - 1u;
    return ENG_INVALID;
}
static inline u32 eng_surf_first(u32 location, u32 offset)
{
    eng_addr_index();
    return eng_surf_from(g.surf_head[eng_addr_bucket(location, offset)], location, offset);
}
static inline u32 eng_surf_next(u32 i)
{
    return eng_surf_from(g.surf_next[i], g.surfaces[i].location, g.surfaces[i].offset);
}
static inline u32 eng_z_from(u32 link, u32 location, u32 offset)
{
    for (; link; link = g.z_next[link - 1u])
        if (g.zdepths[link - 1u].location == location && g.zdepths[link - 1u].offset == offset)
            return link - 1u;
    return ENG_INVALID;
}
static inline u32 eng_z_first(u32 location, u32 offset)
{
    eng_addr_index();
    return eng_z_from(g.z_head[eng_addr_bucket(location, offset)], location, offset);
}
static inline u32 eng_z_next(u32 i)
{
    return eng_z_from(g.z_next[i], g.zdepths[i].location, g.zdepths[i].offset);
}

/* The target a reader of (address, w x h) means: one of exactly that size
 * if there is one, else the most recently drawn into at that address. w = 0
 * asks for the most recent. */
static u32 eng_surface_find(u32 location, u32 offset, u32 w, u32 h)
{
    u32 best = ENG_INVALID, exact = ENG_INVALID;
    for (u32 i = eng_surf_first(location, offset); i != ENG_INVALID; i = eng_surf_next(i)) {
        const eng_surface* s = &g.surfaces[i];
        if (w && s->w == w && s->h == h &&
            (exact == ENG_INVALID || s->last_write > g.surfaces[exact].last_write)) exact = i;
        if (best == ENG_INVALID || s->last_write > g.surfaces[best].last_write) best = i;
    }
    return exact != ENG_INVALID ? exact : best;
}

/* A target leaving the list (its slot is reused) takes what was drawn into
 * it along: anything that samples its address afterwards finds no target and
 * decodes guest memory -- which never received the drawing, so a backdrop or
 * map rendered once at level load came back minutes later as noise ("neon"
 * garbage on distant scenery after long play). Its pixels are written to its
 * guest memory first, as the RSX would have left them there. Only when that
 * memory still holds what it held then: if the game has written there since,
 * its data wins. Linear 32-bit ARGB targets (the A8R8G8B8 family). */
/* The guest bytes a retired target's pixels are written to, and its row pitch. */
static u32 eng_retire_span(const eng_surface* s, u32* pitch_out)
{
    u32 pitch = s->pitch ? s->pitch : s->w * 4u;
    if (s->raster == 2) pitch = s->w * 4u;
    if (pitch_out) *pitch_out = pitch;
    return pitch * s->h;
}

#if defined(__ANDROID__)
/* Android has no MEM_WRITE_WATCH, so rsx_ww_guest_written_since always says "not written" and a
 * retired target was written back over whatever the game had put in its memory since. Thor,
 * v113-android.10: a 640x640 target at main 0x09D41600 (EA 0x29D41600), idle for minutes, was
 * retired and written back; the game had reused that memory for AsyncMoby's (job BA9700) module
 * blob at 0x29DDD900, the job fetched pixels instead of code and two SPU lanes branched into them
 * (LS 0x5600): the job chain stopped and the game hung. So the target's pages are armed
 * (read-only, rsx_writewatch.c) at its first draw, and at retirement any write since -- the
 * game's, an SPU's, a file read's or the engine's own readback -- skips the write-back, as the
 * Windows write watch does. Pages that cannot be armed read as written: no write-back. */
static void eng_surface_arm(eng_surface* s)
{
    s->mem_epoch = 0;
    if (!rsx_ww_on()) return;
    const u32 span = eng_retire_span(s, NULL);
    if (!span || span > (64u << 20)) return;
    const u8* p = (const u8*)eng_guest_ptr(NULL, s->location, s->offset, span);
    if (!p) return;
    (void)rsx_ww_written_since(p, span, 0);   /* arms the pages it can; its answer is not needed */
    s->mem_epoch = rsx_ww_epoch();            /* read after asking: the arm stamps do not exceed it */
}

/* v113-android.42: has the game put its own bytes where a small target lies, after the GPU last
 * drew into it? Windows asks its write watch (eng_surface_rows_stale); here that always said no,
 * so a CPU copy (NV0039) out of memory an old target still claimed read the whole target back
 * first: a wait for the GPU to drain, and then the target's old pixels written over the bytes
 * the game was about to move. The owner's .41 log (Thor, Zolar Forest): the game compacts a
 * heap at local 0x02C7F280-0x02CB5500 in 5-26 KB moves; "2 target(s) in 0:0x02C83C00+0x4A80
 * read back for a CPU copy out of it" again and again, 2-13 read-backs in each of the frames
 * [hitch] printed at 66-109 ms (drain 59-100 ms), and the 16x16 targets there retired later
 * "idle 6898995 binds ... its memory was written since its first draw".
 *
 * The answer here is exact for targets of up to 16 KB of guest memory (RACACIT_SYNC_FP_KB): every
 * draw or clear into one takes a hash of the bytes a read-back would write -- the rows' pixels,
 * not the pitch's padding -- and a copy out of it that finds other bytes there knows they were
 * written after the GPU last drew there (by the game, an SPU, a file read or an RSX copy into
 * them: all newer than the target's pixels, as on the PS3, where a target is only its memory).
 * (v113-android.43: at every draw, not the first of a frame. Taken once a frame, a game write
 * between two draws of the same frame read as "newer than the GPU" although the second draw
 * came after it, and the copy moved the game's older bytes. 16 KB, not 64: a hash a draw into
 * such a target, ~1-3 us at most; the targets in the owner's .41 log are 16x16, 1 KB.)
 * Then the target is not read back and counts as in step with its memory. Unknown (a larger
 * target, an unmapped one, the engine's own partial read-back since) reads back as before.
 * RACACIT_SYNC_FP=0: off. */
static int s_sync_fp_on = -1;
static u32 s_sync_fp_max;
/* The guest bytes a whole read-back of the target writes, at `pitch` a row; 0 = none. */
static u32 eng_sync_span(const eng_surface* s, u32* pitch_out)
{
    const int swz = s->raster == 2;
    if (swz && ((s->w & (s->w - 1u)) || (s->h & (s->h - 1u)))) return 0;
    const u32 pitch = swz ? s->w * 4u : (s->pitch ? s->pitch : s->w * 4u);
    if (pitch < s->w * 4u || !s->h) return 0;
    const u64 span = (u64)pitch * s->h;
    if (span > 0xFFFFFFFFull) return 0;
    if (pitch_out) *pitch_out = pitch;
    return (u32)span;
}
static u64 eng_fp_rows(const u8* p, u32 w, u32 h, u32 pitch)
{
    u64 x = 0x52414369545F4650ull;
    if (pitch == w * 4u) return eng_hash_bytes(p, (size_t)pitch * h, x);
    for (u32 y = 0; y < h; y++) x = eng_hash_bytes(p + (size_t)y * pitch, (size_t)w * 4u, x);
    return x;
}
static void eng_surface_fp(eng_surface* s)
{
    s->mem_fp_frame = g.frames + 1u;
    s->mem_fp_ok = 0;
    if (s_sync_fp_on < 0) {
        const char* e = getenv("RACACIT_SYNC_FP");
        s_sync_fp_on = !(e && *e == '0');
        const char* m = getenv("RACACIT_SYNC_FP_KB");
        const long kb = m ? atol(m) : 0;
        s_sync_fp_max = (kb > 0 && kb <= 16384 ? (u32)kb : 16u) << 10;
    }
    if (!s_sync_fp_on || !s->rsx_fmt || s->fmt != RSX_BE_FMT_R8G8B8A8) return;
    u32 pitch = 0;
    const u32 span = eng_sync_span(s, &pitch);
    if (!span || span > s_sync_fp_max) return;
    const u8* p = (const u8*)eng_guest_ptr(NULL, s->location, s->offset, span);
    if (!p) return;
    s->mem_fp = eng_fp_rows(p, s->w, s->h, pitch);
    s->mem_fp_pitch = pitch;
    s->mem_fp_ok = 1;
}
#endif

/* Returns nonzero only when the pixels could not be read back (the target
 * should then stay): 0 when they are in guest memory now, were already, or
 * cannot be put there (the reason is noted). */
static int eng_surface_retire(u32 slot)
{
    eng_surface* s = &g.surfaces[slot];
    static unsigned long long n_wb, n_skip, n_ret;
    if (!s->handle || !s->color_written) return 0;
    /* Guest memory has its last drawing already (a CPU copy or blit read it
     * back): no second readback, each of which waits for the GPU. */
    if (s->synced_serial == s->last_write) return 0;
    const unsigned long long age = (unsigned long long)(g.surf_serial - s->last_use);
    const int swz = s->raster == 2;
    const char* why = NULL;
    u32 pitch;
    const u32 span = eng_retire_span(s, &pitch);
    if (!g.be->readback || s->fmt != RSX_BE_FMT_R8G8B8A8) why = "not RGBA8";
    else if (!(s->rsx_fmt == 4 || s->rsx_fmt == 5 || s->rsx_fmt == 8)) why = "surface format";
    else if (swz && ((s->w & (s->w - 1u)) || (s->h & (s->h - 1u)))) why = "swizzled, not power of two";
    else if (pitch < s->w * 4u || (u64)span > (64u << 20)) why = "pitch";
    u8* dst = why ? NULL : (u8*)eng_guest_ptr(NULL, s->location, s->offset, span);
    if (!why && !dst) why = "unmapped";
    if (++n_ret <= 64 || (n_ret & 63u) == 0)
        fprintf(stderr, "[rsx engine] retiring target %u:0x%08X %ux%u%s (idle %llu binds; %llu retired)%c",
                s->location, s->offset, s->w, s->h, swz ? " swizzled" : "", age, n_ret, 10);
    /* Android: dropped, as before (its pixels are lost). Windows v130 keeps such a target (a GPU
     * blit target has no RSX surface format), which on the Thor would hold it past the VRAM budget. */
    if (why) return 0;
#if defined(__ANDROID__)
    if (!s->mem_epoch || rsx_ww_written_since(dst, span, s->mem_epoch)) {
        n_skip++;
        if (n_skip <= 16 || (n_skip & (n_skip - 1)) == 0)
            fprintf(stderr, "[rsx engine] retired target %u:0x%08X %ux%u not written back: %s (%llu skipped)%c",
                    s->location, s->offset, s->w, s->h,
                    s->mem_epoch ? "its memory was written since its first draw" : "its memory could not be watched",
                    n_skip, 10);
        return 0;
    }
#else
    if (rsx_ww_on() && rsx_ww_guest_written_since(dst, span, s->ww_epoch)) { n_skip++; return 0; }
    /* Without the write watch (macOS, or RACACIT_NO_WRITE_WATCH) the engine
     * cannot tell whether the game has reused this memory since the target
     * was drawn. In main memory the game recycles such ranges for other data
     * (SPU job code and buffers among it), and writing stale pixels over them
     * hung Zolar Forest: an SPU job then branched into the pixels. Leave main
     * memory alone; local (video) memory only ever holds graphics. The
     * target then holds the only copy of its pixels, so it stays (nonzero). */
    if (!rsx_ww_on() && s->location == 1) { n_skip++; return 1; }
#endif
    u8* px = (u8*)malloc((size_t)s->w * s->h * 4u);
    if (!px) return -1;
    /* A failed readback writes nothing: the buffer is not pixels. */
    if (g.be->readback(g.be->user, s->handle, 0, 0, s->w, s->h, px, s->w * 4u)) { free(px); return -1; }
    u32 l2w = 0, l2h = 0;
    while ((1u << l2w) < s->w) l2w++;
    while ((1u << l2h) < s->h) l2h++;
    rsx_ww_self_begin(dst, span);
    for (u32 y = 0; y < s->h; y++)
        for (u32 x = 0; x < s->w; x++) {
            const u8* q = px + ((size_t)y * s->w + x) * 4u;
            u8* d = swz ? dst + (size_t)rsx_swizzle_offset(x, y, l2w, l2h) * 4u
                        : dst + (size_t)y * pitch + x * 4u;
            d[0] = q[3]; d[1] = q[0]; d[2] = q[1]; d[3] = q[2];   /* RGBA -> A,R,G,B */
        }
    rsx_ww_self_end(dst, span);
    free(px);
    if (++n_wb <= 16 || (n_wb & (n_wb - 1)) == 0)
        fprintf(stderr, "[rsx engine] retired target %u:0x%08X %ux%u%s written back to guest memory (%llu so far, %llu skipped: rewritten by the game)%c",
                s->location, s->offset, s->w, s->h, swz ? " (swizzled)" : "", n_wb, n_skip, 10);
    return 0;
}

static u64 s_frame_serial;              /* defined with the frame bookkeeping below */
static u32 eng_surface_span(const eng_surface* s);
static int eng_surface_writes_back(const eng_surface* s);
static int eng_superseded(u32 loc, u32 off, u32 span, u64 last_write, const void* self);
static int eng_surface_superseded(const eng_surface* s);
static int eng_surface_overwritten(u32 i);
static int eng_surface_rows_stale(u32 i, u32 y, u32 h);

/* Did the game write guest memory in [p, p+len) since `epoch`? Only the 4 KB
 * pages lying wholly inside count (write-watch is per page): a target that
 * does not start or end on a page shares its first and last page with other
 * data, and the game writing THAT made the target read as overwritten -- its
 * reads decoded memory for a frame (small targets: the moons' landing pads
 * flickered with dark patches, owner v81; log: 128x96 at 0x02C73280 and 16x16
 * ones at 0x02C8xxxx "overwritten by the game"). A span with no whole page
 * cannot be told apart: its GPU contents stand. eng_zdepth_overwritten
 * already did this. */
static int eng_ww_written_inner(const u8* p, u32 len, u32 epoch)
{
    if (!p || !len) return 0;
    const uintptr_t a = ((uintptr_t)p + 4095u) & ~(uintptr_t)4095u;
    const uintptr_t e = ((uintptr_t)p + len) & ~(uintptr_t)4095u;
    if (e <= a) return 0;
    return rsx_ww_watched((const void*)a, (unsigned)(e - a)) &&
           rsx_ww_guest_written_since((const void*)a, (unsigned)(e - a), epoch);
}

/* A written depth buffer dropped while it may still be read: its contents
 * are gone (a static shadow map shown again later comes back empty). */
static void eng_note_lossy_depth(const eng_zdepth* z, const char* why)
{
    static unsigned long long lossy;
    if (++lossy <= 32 || (lossy & 63u) == 0)
        fprintf(stderr, "[rsx mem] depth %u:0x%08X %ux%u dropped (%s; idle %llu binds; %llu so far): its contents are lost%c",
                z->location, z->offset, z->w, z->h, why, (unsigned long long)(g.surf_serial - z->last_use), lossy, 10);
}

/* The 16 least recently bound entries no draw of this frame used, oldest
 * first, as indices into `cand`; how many. */
#define ENG_VICTIM_CANDS 16u
static u32 eng_oldest(const u64* last_use, u32 stride, u32 n, u32 skip, u32* cand)
{
    u32 nc = 0;
    for (u32 i = 0; i < n; i++) {
        const u64 lu = *(const u64*)((const u8*)last_use + (size_t)i * stride);
        if (i == skip || lu > s_frame_serial) continue;
        u32 p;
        if (nc < ENG_VICTIM_CANDS) p = nc++;
        else if (lu < *(const u64*)((const u8*)last_use + (size_t)cand[nc - 1] * stride)) p = nc - 1;
        else continue;
        while (p > 0 && *(const u64*)((const u8*)last_use + (size_t)cand[p - 1] * stride) > lu) { cand[p] = cand[p - 1]; p--; }
        cand[p] = i;
    }
    return nc;
}

/* The slot a full colour-target list gives up, by the budget pass's tiers:
 * among the oldest, superseded or never drawn first, then colour that writes
 * back, then the oldest of the rest -- and never one whose pixels could not
 * be read back. ENG_INVALID: none qualifies (the caller keeps the old LRU). */
typedef struct { u64 key; u32 idx; } eng_victim_ent;
static int eng_victim_cmp(const void* a, const void* b)
{
    const u64 x = ((const eng_victim_ent*)a)->key, y = ((const eng_victim_ent*)b)->key;
    return x < y ? -1 : x > y;
}
static u32 eng_surface_victim(void)
{
    u32 cand[ENG_VICTIM_CANDS];
    const u32 nc = eng_oldest(&g.surfaces[0].last_use, (u32)sizeof g.surfaces[0], g.n_surfaces,
                              g.last_present_surface, cand);
    u64 key[ENG_VICTIM_CANDS];
    for (u32 k = 0; k < nc; k++) {
        const eng_surface* s = &g.surfaces[cand[k]];
        const u64 tier = (!s->color_written || eng_surface_superseded(s) ||
                          eng_surface_overwritten(cand[k])) ? 0u : eng_surface_writes_back(s) ? 1u : 2u;
        key[k] = (tier << 60) | (s->last_use & ((1ull << 60) - 1u));
    }
    for (u32 a = 1; a < nc; a++)                    /* 16 entries: insertion sort */
        for (u32 b = a; b > 0 && key[b - 1] > key[b]; b--) {
            const u64 tk = key[b]; key[b] = key[b - 1]; key[b - 1] = tk;
            const u32 tc = cand[b]; cand[b] = cand[b - 1]; cand[b - 1] = tc;
        }
    for (u32 k = 0; k < nc; k++) {
        if (!(key[k] >> 60)) return cand[k];       /* loses nothing: no write-back either */
        if (!eng_surface_retire(cand[k])) return cand[k];
    }
    /* None of the oldest can go (without the write watch, main-memory targets
     * whose only copy is on the GPU): the whole list, in the same order. */
    static eng_victim_ent all[ENG_SURFACE_SLOTS];
    u32 n = 0;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* s = &g.surfaces[i];
        if (i == g.last_present_surface || s->last_use > s_frame_serial) continue;
        int tried = 0;
        for (u32 k = 0; k < nc; k++) tried |= cand[k] == i;
        if (tried) continue;
        const u64 tier = (!s->color_written || eng_surface_superseded(s) ||
                          eng_surface_overwritten(i)) ? 0u : eng_surface_writes_back(s) ? 1u : 2u;
        all[n].key = (tier << 60) | (s->last_use & ((1ull << 60) - 1u)); all[n].idx = i; n++;
    }
    qsort(all, n, sizeof all[0], eng_victim_cmp);
    for (u32 k = 0; k < n; k++)
        if (!(all[k].key >> 60) || !eng_surface_retire(all[k].idx)) return all[k].idx;
    return ENG_INVALID;
}

/* The same for a full depth list: superseded or never written first; a
 * written one only as a last resort, logged. */
static u32 eng_zdepth_victim(void)
{
    u32 cand[ENG_VICTIM_CANDS];
    const u32 nc = eng_oldest(&g.zdepths[0].last_use, (u32)sizeof g.zdepths[0], g.n_zdepths, ENG_INVALID, cand);
    for (u32 k = 0; k < nc; k++) {
        const eng_zdepth* z = &g.zdepths[cand[k]];
        if (!z->had_write || eng_superseded(z->location, z->offset, z->w * z->h * 4u, z->last_write, z)) return cand[k];
    }
    if (!nc) return ENG_INVALID;
    eng_note_lossy_depth(&g.zdepths[cand[0]], "depth list full");
    return cand[0];
}

/* The colour target for this (location, offset, size, format), created when
 * there is none yet. Returns a slot index, or ENG_INVALID.
 * rsx_live_draw.c's surface_get (2605-2690). */
static u32 eng_surface_get(u32 location, u32 offset, u32 want_w, u32 want_h,
                          rsx_be_format want_fmt, u32 pitch, u32 aa_grid)
{
    if (!want_w) want_w = g.width;
    if (!want_h) want_h = g.height;

    /* Identity is (address, size, format). A title aliases one block of VRAM
     * as differently sized targets within a frame -- A Crack in Time draws a
     * 960x704 shadow mask at 0x1904100 and later a 240x176 bloom level at the
     * same address -- and reallocating one target on every size change
     * destroyed what the next reader of the other size needed (and re-seeded
     * it from guest memory, every frame). Readers pick by size and recency
     * (eng_surface_find). */
    for (u32 i = eng_surf_first(location, offset); i != ENG_INVALID; i = eng_surf_next(i))
        if (g.surfaces[i].w == want_w &&
            g.surfaces[i].h == want_h && g.surfaces[i].fmt == want_fmt) {
            g.surfaces[i].last_use = ++g.surf_serial;
            return i;
        }

    /* Never create a target because one malformed command decoded a guest
     * pointer as clip dimensions. */
    if (want_w > ENG_MAX_SURFACE_DIM || want_h > ENG_MAX_SURFACE_DIM) {
        static u32 logs = 0;
        if (logs++ < 8)
            fprintf(stderr, "[rsx engine] rejected implausible surface 0x%X %ux%u%c",
                    offset, want_w, want_h, 10);
        return eng_surface_find(location, offset, 0, 0);
    }
    u32 slot;
    if (g.n_surfaces < ENG_MAX_SURFACES) {
        slot = g.n_surfaces;
    } else {
        slot = eng_surface_victim();
        if (slot == ENG_INVALID) {
            /* Every target holds pixels that are only on the GPU: never give
             * one up. Grow into the spare room; past that, this target isn't
             * made (its draws are skipped) rather than losing another's pixels. */
            static unsigned long long n_grow, n_refused;
            if (g.n_surfaces < ENG_SURFACE_SLOTS) {
                slot = g.n_surfaces;
                if (++n_grow <= 8 || (n_grow & (n_grow - 1)) == 0)
                    fprintf(stderr, "[rsx engine] target list full of targets whose pixels are only on the GPU: grown to %u (%llu so far)%c",
                            g.n_surfaces + 1u, n_grow, 10);
            } else {
                if (++n_refused <= 8 || (n_refused & (n_refused - 1)) == 0)
                    fprintf(stderr, "[rsx engine] target list full (%u) of targets whose pixels are only on the GPU: %u:0x%08X %ux%u not made (%llu so far)%c",
                            g.n_surfaces, location, offset, want_w, want_h, n_refused, 10);
                return ENG_INVALID;
            }
        }
    }

    u32 seed_row = 0;
    const void* seed = eng_surface_seed(location, offset, want_w, want_h,
                                        want_fmt, &seed_row);
    const u64 c0_ = eng_hf_tsc();
    const u32 handle = g.be->color_target_create(g.be->user, want_fmt,
                                                 want_w, want_h, seed, seed_row);
    if (!handle) return ENG_INVALID;

    eng_surface* s = &g.surfaces[slot];
    if (s->feedback) { g.be->texture_release(g.be->user, s->feedback); s->feedback = 0; }
    if (s->handle) g.be->color_target_release(g.be->user, s->handle);
    s_hf.create_cyc += eng_hf_tsc() - c0_;
    s->location = location; s->offset = offset;
    s->w = want_w; s->h = want_h; s->fmt = want_fmt; s->aa_grid = aa_grid;
    s->handle = handle;
    s->color_serial = 0;
    s->guest_dirty = 0;
    s->color_written = 0;
    s->last_write = 0;
    s->ww_epoch = 0; s->ww_check_frame = 0; s->ww_stale = 0;   /* a new target: no verdict of the old one */
    s->mem_epoch = 0;                                          /* armed at its first draw */
    s->mem_fp_ok = 0; s->mem_fp_frame = 0;                     /* taken at its first draw of a frame */
    s->copy_h = 0;
    s->smp_x = s->smp_y = 1;
    s->synced_serial = 0;
    s->own_snap = 0; s->own_snap_of = 0; s->own_snap_at = 0;
    s->last_use = ++g.surf_serial;
    s->draws_since_present = 0;
    if (slot == g.n_surfaces) g.n_surfaces++;
    s_hf.surfs++;
    g.addr_dirty = 1;
    g.bind_epoch++;
    /* RSX_ENG_SURF_LOG=<frame>: every new target from that frame on (400 at most). */
    { static u32 logs = 0; static long from = -2;
      if (from == -2) { const char* e = getenv("RSX_ENG_SURF_LOG"); from = e ? (atol(e) > 0 ? atol(e) : 4000) : -1; }
      if (logs++ < 16 || (from >= 0 && g.frames > (u32)from && logs < 400))
        fprintf(stderr, "[rsx engine] surface %u:0x%08X %ux%u fmt %d%s\n",
                location, offset, want_w, want_h, (int)want_fmt,
                seed ? " (seeded from guest memory)" : ""); }
    return slot;
}

/* The colour targets SET_SURFACE_COLOR_TARGET names, as slots into
 * g.surfaces, with A first. One for an ordinary draw; an MRT set adds B, C
 * and D, each created at target A's size and format, which is the rule the
 * vtable path's target_for binds by. Resolution stops at the first member
 * that cannot be created, as that path stops at the first gap. Returns how
 * many were resolved, or 0. */
/* A 4x square multisampled surface (SURFACE_FORMAT antialias 4 or 5: 2x2
 * samples a pixel) is laid out in memory as a 1x surface twice as wide and
 * twice as high. A Crack in Time draws its half-resolution particles that
 * way: 480x352 at 4x straight over the 960x704 1x image (and its 960x704
 * depth), each particle pixel covering 2x2 -- the electric balls and blade
 * trails of the arena's Hydra, the Great Clock lizards' attacks... v70: such
 * a surface is the 1x one at twice the size, drawn at full resolution
 * (viewport and scissor scaled); before, it was a separate 480x352 image
 * that nothing read, and every particle drawn into it was lost (owner, v69).
 * RSX_ENG_AA4_SPLIT=1 keeps it separate (the old way).
 *
 * A 2x multisampled surface (antialias 3, DIAGONAL_CENTERED_2) is laid out
 * as a 1x surface twice as wide. A Crack in Time draws its scene that way --
 * normals, then materials, 960x704 into 0x00880000 with its depth at
 * 0x00E00000 -- and its own passes read the samples back as a 1920x704
 * texture: the sun-shadow masks, the depth copy into 0x01380000 (both
 * samples, the farther kept) and the resolve, whose bilinear read halfway
 * between two samples averages them. That average is the PS3's edge
 * anti-aliasing. With RACACIT_MSAA on (s_msaa_on) the pass is drawn at
 * 1920x704, the samples side by side as in memory, so those passes find real
 * samples; off, it is drawn at 960x704 and both reads of a pixel find the
 * same one. The two samples sit side by side here (x + 1/4, x + 3/4) where
 * the RSX puts them on the diagonal: steep edges are smoothed as on the PS3,
 * near-horizontal ones less.
 *
 * Returns the grid as x | y << 8 (1 | 1 << 8 for an ordinary pass). */
static u32 eng_aa_grid(void)
{
    static int split = -1;
    if (split < 0) { const char* e = getenv("RSX_ENG_AA4_SPLIT"); split = e && *e == '1'; }
    const u32 aa = (rsx_dsp_reg(&g.rsx, 0x0208u) >> 12) & 0xFu;   /* SURFACE_FORMAT antialias */
    if (!split && (aa == 4u || aa == 5u)) return 2u | 2u << 8;
    if (aa == 3u && s_msaa_on) return 2u | 1u << 8;
    return 1u | 1u << 8;
}
#define ENG_AA_X(grid) ((grid) & 0xFFu)
#define ENG_AA_Y(grid) ((grid) >> 8)

/* ToD (2026-12-15): RACACIT_BLIT_SAMPLES=0 = copies out of a multisampled target as before (for an A/B). */
static int eng_smp_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_BLIT_SAMPLES"); on = !(e && *e == '0'); }
    return on;
}
/* Samples in guest memory per pixel of the host target, x | y << 8. ToD's 960x704 scene is 2x multisampled
 * (antialias 3, pitch 8192): 1920 samples a row in memory, held here as 960 pixels while MSAA is off. An
 * NV3089 copy out of it counts samples (rsx_draw_engine_blit_pitched), as rac-tod's engine handles it
 * (its eng_surface.aa). 1 | 1 << 8 for a target held at its sample grid (eng_aa_grid) or with one sample. */
static u32 eng_aa_samples(u32 grid)
{
    if (!eng_smp_on()) return 1u | 1u << 8;
    const u32 aa = (rsx_dsp_reg(&g.rsx, 0x0208u) >> 12) & 0xFu;
    const u32 sx = aa >= 3u ? 2u : 1u, sy = aa >= 4u ? 2u : 1u;
    return (sx > ENG_AA_X(grid) ? sx / ENG_AA_X(grid) : 1u) | (sy > ENG_AA_Y(grid) ? sy / ENG_AA_Y(grid) : 1u) << 8;
}
static inline u32 eng_smp_x(const eng_surface* s) { return s->smp_x ? s->smp_x : 1u; }
static inline u32 eng_smp_y(const eng_surface* s) { return s->smp_y ? s->smp_y : 1u; }

/* RACACIT_MSAA turned off: the 1920x704 targets of the 2x pass go. Kept,
 * the resolve's 1920x704 read would find the last one drawn (by size, in
 * eng_surface_find) and show that frame for good. Between frames only. */
static void eng_msaa_drop_wide(void)
{
    u32 j = 0, lp = g.last_present_surface, ev = 0;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        eng_surface* s = &g.surfaces[i];
        if (s->handle && s->aa_grid == (2u | 1u << 8) && i != g.last_present_surface) {
            if (s->feedback) g.be->texture_release(g.be->user, s->feedback);
            g.be->color_target_release(g.be->user, s->handle);
            ev++;
            continue;
        }
        if (i == g.last_present_surface) lp = j;
        if (j != i) g.surfaces[j] = g.surfaces[i];
        j++;
    }
    if (!ev) return;
    /* As eng_budget_enforce leaves it: the vacated tail zeroed, so the next
     * eng_surface_get there releases nothing still in use. */
    memset(&g.surfaces[j], 0, (size_t)(g.n_surfaces - j) * sizeof g.surfaces[0]);
    g.n_surfaces = j; g.last_present_surface = lp;
    g.addr_dirty = 1;
    g.bind_epoch++;
    fprintf(stderr, "[msaa] off: %u sample-grid target%s released%c", ev, ev == 1 ? "" : "s", 10);
}

/* Drawn at twice the size, shaded as often as the RSX shaded it (rsx_draw_backend.set_half_rate). */
static void eng_set_half_rate(u32 on)
{
    static u32 last;
    if (g.be->set_half_rate && on != last) { last = on; g.be->set_half_rate(g.be->user, on); }
}

/* Tools of Destruction draws its 1280x704 picture into a 1280x720 display buffer through a clip window at
 * line 8, and its post passes then sample that window as a texture of its own, at offset + 8 * pitch
 * (0xA000 / 0x442000). Targets are listed under the buffer's address, so that texture matched none and was
 * decoded from guest memory the GPU never writes: Clank's slow time (R1) turned the whole screen black
 * (public issue 227; the Windows renderer has the same rule, alias_off). Remembered here for each target
 * drawn through such a window: the window's address, and the target that holds it. A target's rows start
 * at the clip origin, so the window is the whole target. RSX_CLIP_ORIGIN_TEX=0: off. */
#define ENG_MAX_CLIP_WINDOWS 16u
static struct { u32 location, at, offset, pitch, w, h; } s_clip_win[ENG_MAX_CLIP_WINDOWS];
static u32 s_n_clip_win, s_clip_win_next;
static void eng_clip_window_note(const eng_surface* s, u32 clip_x, u32 clip_y)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RSX_CLIP_ORIGIN_TEX"); on = !(e && *e == '0'); }
    if (!on || s->fmt != RSX_BE_FMT_R8G8B8A8 || !s->pitch) return;
    u32 i = 0;
    while (i < s_n_clip_win && (s_clip_win[i].location != s->location || s_clip_win[i].offset != s->offset ||
                                s_clip_win[i].w != s->w || s_clip_win[i].h != s->h)) i++;
    const int have = i < s_n_clip_win;
    if (!(clip_x | clip_y)) {                         /* drawn from the buffer's own origin now */
        if (have) { s_clip_win[i] = s_clip_win[--s_n_clip_win]; g.bind_epoch++; }
        return;
    }
    const u32 at = s->offset + clip_y * s->pitch + clip_x * 4u;
    if (have && s_clip_win[i].at == at && s_clip_win[i].pitch == s->pitch) return;
    if (!have) i = s_n_clip_win < ENG_MAX_CLIP_WINDOWS ? s_n_clip_win++ : s_clip_win_next++ % ENG_MAX_CLIP_WINDOWS;
    s_clip_win[i].location = s->location; s_clip_win[i].at = at; s_clip_win[i].offset = s->offset;
    s_clip_win[i].pitch = s->pitch; s_clip_win[i].w = s->w; s_clip_win[i].h = s->h;
    g.bind_epoch++;                                   /* a unit may have resolved this address to memory */
    static u32 n; if (n++ < 16u)
        fprintf(stderr, "[rsx engine] target %u:0x%08X %ux%u is drawn through a window at %u,%u: a texture at 0x%08X is this target%c",
                s->location, s->offset, s->w, s->h, clip_x, clip_y, at, 10);
}
/* A linear 32-bit texture at a window's address reads the target behind it. Only when no target or depth
 * buffer lies at the address itself, and the target is still listed and drawn. Returns 1 when `t` was moved. */
static int eng_clip_window_tex(rsx_dsp_texture* t)
{
    const u32 f = t->format & 0x9Fu;                  /* A8R8G8B8, D8R8G8B8 */
    if (!(t->format & 0x20u) || (f != 0x85u && f != 0x9Eu)) return 0;
    for (u32 i = 0; i < s_n_clip_win; i++) {
        if (s_clip_win[i].at != t->offset || s_clip_win[i].location != t->location || s_clip_win[i].pitch != t->pitch) continue;
        if (eng_surf_first(t->location, t->offset) != ENG_INVALID || eng_z_first(t->location, t->offset) != ENG_INVALID) return 0;
        const u32 k = eng_surface_find(t->location, s_clip_win[i].offset, t->width, t->height);
        if (k == ENG_INVALID || g.surfaces[k].w != s_clip_win[i].w || g.surfaces[k].h != s_clip_win[i].h ||
            !g.surfaces[k].color_written) return 0;
        t->offset = s_clip_win[i].offset;
        return 1;
    }
    return 0;
}

static u32 eng_current_target_set(u32 slots[RSX_BE_MAX_COLOR_TARGETS])
{
    rsx_dsp_surface sf;
    eng_get_surface(&g.rsx, &sf);
    const u32 aa_grid = eng_aa_grid();
    sf.clip_w *= ENG_AA_X(aa_grid); sf.clip_h *= ENG_AA_Y(aa_grid);
    /* SET_SURFACE_COLOR_TARGET 2 selects B alone; every other value starts at
     * A, and the MRT selectors add B, C and D on top of it. */
    const u32 sel = (sf.color_target == CELL_GCM_SURFACE_TARGET_1) ? 1u : 0u;
    const rsx_be_format fmt = eng_surface_format(sf.color_format);
    const u32 first = eng_surface_get(sf.color_location[sel], sf.color_offset[sel],
                                      sf.clip_w, sf.clip_h, fmt, sf.color_pitch[sel], aa_grid);
    if (first == ENG_INVALID) return 0;
    g.surfaces[first].pitch = sf.color_pitch[sel];
    g.surfaces[first].rsx_fmt = sf.color_format & 0x1Fu;
    g.surfaces[first].copy_h = 0;                 /* drawn into: every row is the GPU's */
    g.surfaces[first].raster = sf.raster_type;
    const u32 smp = eng_aa_samples(aa_grid);
    g.surfaces[first].smp_x = (u8)(smp & 0xFFu); g.surfaces[first].smp_y = (u8)(smp >> 8);
    if (sf.antialias < 3u && ((sf.clip_x | sf.clip_y) || s_n_clip_win)) eng_clip_window_note(&g.surfaces[first], sf.clip_x, sf.clip_y);
    slots[0] = first;
    u32 n = 1;

    static const u32 mrt_from[3] = {
        CELL_GCM_SURFACE_TARGET_MRT1, CELL_GCM_SURFACE_TARGET_MRT2,
        CELL_GCM_SURFACE_TARGET_MRT3
    };
    for (u32 i = 0; i < 3; i++) {
        if (sf.color_target < mrt_from[i]) break;
        /* At A's size, which may be larger than the clip (see above): the
         * framebuffer takes A's extent, and every attachment must cover it. */
        const u32 slot = eng_surface_get(sf.color_location[i + 1],
                                         sf.color_offset[i + 1],
                                         g.surfaces[first].w, g.surfaces[first].h, fmt,
                                         sf.color_pitch[i + 1], aa_grid);
        if (slot == ENG_INVALID) break;
        g.surfaces[slot].pitch = sf.color_pitch[i + 1];
        g.surfaces[slot].smp_x = (u8)(smp & 0xFFu); g.surfaces[slot].smp_y = (u8)(smp >> 8);
        /* A set naming one buffer twice would attach the same target twice,
         * which no host API allows. */
        int seen = 0;
        for (u32 k = 0; k < n; k++) if (slots[k] == slot) seen = 1;
        if (seen) break;
        slots[n++] = slot;
    }
    return n;
}

/* ---- coherence with guest memory around 2D transfers ------------------- */

/* Bytes per pixel of a surface a 2D transfer can touch: A8R8G8B8, and the
 * FP16 RGBA target an HDR pass renders into (Twisted Metal copies its bloom
 * out of one for the SPU post-FX). 0 for any other format. */
static u32 eng_transfer_bpp(rsx_be_format fmt)
{
    switch (fmt) {
    case RSX_BE_FMT_R8G8B8A8:      return 4u;
    case RSX_BE_FMT_R16G16B16A16F: return 8u;
    default:                       return 0u;
    }
}

/* The surface holding guest bytes [offset, offset + pitch * h), with the byte
 * position of `offset` inside its row (*xb) and its row (*y). Only a surface
 * laid out with the transfer's own pitch qualifies: another pitch puts the
 * rows elsewhere. The CLOSEST base at or below the address wins: surfaces'
 * guest ranges overlap, and an FP16 target right after an RGBA8 one must not
 * resolve into the RGBA8 one's rows (rsx_live_draw.c's resolve takes the same
 * rule, and its comment records copying out of a stale surface at 0x0 before
 * it did). */
static u32 eng_surface_at(u32 location, u32 offset, u32 pitch, u32* xb, u32* y)
{
    u32 best = ENG_INVALID;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* s = &g.surfaces[i];
        if (!s->handle || s->location != location || offset < s->offset) continue;
        const u32 bpp = eng_transfer_bpp(s->fmt);
        if (!bpp || s->pitch != pitch) continue;
        const u32 d = offset - s->offset;
        if (d / pitch >= s->h || d % pitch >= s->w * bpp) continue;
        /* Two targets at one base (the 2x pass's sample grid and the 1x image
         * resolved over it, RACACIT_MSAA): the one drawn into last holds what
         * guest memory would. */
        if (best != ENG_INVALID && (g.surfaces[best].offset > s->offset ||
            (g.surfaces[best].offset == s->offset && g.surfaces[best].last_write > s->last_write))) continue;
        best = i;
        *xb = d % pitch;
        *y = d / pitch;
    }
    return best;
}

static u8* s_coherence_rows;
static u32 s_coherence_cap;

/* RSX_ENGINE_COHERENCE_LOG=<n>: log the first n transfers the engine syncs,
 * with how many non-zero pixels moved -- the question when a composite comes
 * out black is whether the GPU surface had anything in it. */
static int eng_coherence_log(void)
{
    static int left = -1;
    if (left < 0) { const char* e = getenv("RSX_ENGINE_COHERENCE_LOG"); left = e ? atoi(e) : 0; }
    return left > 0 ? left-- : 0;
}

/* Pixels of `bpp` bytes whose colour (the first three quarters: R,G,B) is
 * not all zero. */
static u32 eng_nonzero_pixels(const u8* rows, u32 n, u32 bpp)
{
    u32 k = 0;
    for (u32 i = 0; i < n; i++, rows += bpp) {
        u8 any = 0;
        for (u32 b = 0; b < bpp * 3u / 4u; b++) any |= rows[b];
        k += any != 0;
    }
    return k;
}

static u8* eng_coherence_buffer(u32 bytes)
{
    if (s_coherence_cap < bytes) {
        u8* n = (u8*)realloc(s_coherence_rows, bytes);
        if (!n) return NULL;
        s_coherence_rows = n;
        s_coherence_cap = bytes;
    }
    return s_coherence_rows;
}

/* One row of 32-bit pixels between the backend's R,G,B,A and the guest's
 * A8R8G8B8 bytes (or straight through with TEX_RGBA). Copied a byte at a
 * time, with the TEX_RGBA test inside the loop, these two conversions were
 * about a quarter of the FIFO thread's time while Twisted Metal booted; at
 * the -O2 the runtime builds with, GCC vectorises neither form. Each pixel is
 * one 32-bit rotate instead: bytes s0..s3 load as s0 | s1<<8 | s2<<16 | s3<<24
 * on a little-endian host (ps3emu/endian.h), so rotating left by 8 gives
 * s3,s0,s1,s2 (to the guest) and right by 8 gives s1,s2,s3,s0 (from it). */
static void eng_row_convert(u8* dst, const u8* src, u32 w, int rgba, int to_guest)
{
    if (rgba) { memcpy(dst, src, (size_t)w * 4u); return; }
    for (u32 c = 0; c < w; c++) {
        u32 v;
        memcpy(&v, src + (size_t)c * 4u, 4);
        v = to_guest ? (v << 8) | (v >> 24) : (v >> 8) | (v << 24);
        memcpy(dst + (size_t)c * 4u, &v, 4);
    }
}

void rsx_draw_engine_guest_read(u32 location, u32 offset, u32 pitch, u32 w, u32 h)
{
    if (!g.ready || !g.be->readback || !pitch || !w || !h) return;
    u32 xb = 0, y = 0;
    const u32 slot = eng_surface_at(location, offset, pitch, &xb, &y);
    if (slot == ENG_INVALID) {
        if (eng_coherence_log())
            fprintf(stderr, "[rsx engine] guest_read %u:0x%08X %ux%u: no surface\n",
                    location, offset, w, h);
        return;
    }
    const eng_surface* s = &g.surfaces[slot];
    const u32 bpp = eng_transfer_bpp(s->fmt);
    /* The transfer counts 32-bit pixels, so w * 4 bytes per row; an FP16
     * surface pixel is two of them. Read back every surface pixel those bytes
     * touch, then store exactly the bytes. */
    u32 bytes = w * 4u;
    if (xb + bytes > s->w * bpp) bytes = s->w * bpp - xb;
    if (y + h > s->h) h = s->h - y;
    const u32 x = xb / bpp, skip = xb % bpp;
    const u32 n = (skip + bytes + bpp - 1u) / bpp;
    u8* rows = eng_coherence_buffer(n * bpp * h);
    if (!rows) return;
    g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
    g.be->readback(g.be->user, s->handle, x, y, n, h, rows, n * bpp);
    if (eng_coherence_log())
        fprintf(stderr, "[rsx engine] guest_read %u:0x%08X %ux%u <- surface 0x%08X (%u bpp) at %u,%u:"
                        " %u non-zero pixels\n", location, offset, w, h, s->offset, bpp, x, y,
                eng_nonzero_pixels(rows, n * h, bpp));
    const int rgba = rsx_texture_argb_is_rgba();
    for (u32 r = 0; r < h; r++) {
        u8* dst = (u8*)eng_guest_ptr(NULL, location, offset + r * pitch, bytes);
        if (!dst) return;
        u8* src = rows + (size_t)r * n * bpp;
        if (bpp == 8u) {
            /* R,G,B,A halves, each stored big-endian: the layout
             * rsx_texture_decode reads W16_Z16_Y16_X16_FLOAT from. */
            for (u32 c = 0; c < n * 4u; c++) {
                const u8 t = src[2 * c]; src[2 * c] = src[2 * c + 1]; src[2 * c + 1] = t;
            }
        } else if (!rgba) {
            eng_row_convert(src, src, n, 0, 1);   /* in place: one pixel per load/store */
        }
        if (rsx_tiling_active()) rsx_tiled_write(&s_eng_mem, location, offset + r * pitch, src + skip, bytes);
        else                     memcpy(dst, src + skip, bytes);
    }
}

void rsx_draw_engine_guest_wrote(u32 location, u32 offset, u32 pitch, u32 w, u32 h)
{
    if (!g.ready || !g.be->color_target_write || !pitch || !w || !h) return;
    u32 x = 0, y = 0;
    const u32 slot = eng_surface_at(location, offset, pitch, &x, &y);
    /* color_target_write takes R,G,B,A bytes: an A8R8G8B8 surface only. */
    if (slot == ENG_INVALID || g.surfaces[slot].fmt != RSX_BE_FMT_R8G8B8A8) {
        if (eng_coherence_log())
            fprintf(stderr, "[rsx engine] guest_wrote %u:0x%08X %ux%u: no A8R8G8B8 surface\n",
                    location, offset, w, h);
        return;
    }
    x /= 4u;
    const eng_surface* s = &g.surfaces[slot];
    if (x + w > s->w) w = s->w - x;
    if (y + h > s->h) h = s->h - y;
    u8* rows = eng_coherence_buffer(w * 4u * h);
    if (!rows) return;
    const int rgba = rsx_texture_argb_is_rgba();
    for (u32 r = 0; r < h; r++) {
        const u8* src = eng_guest_linear(location, offset + r * pitch, w * 4u);
        if (!src) return;
        eng_row_convert(rows + (size_t)r * w * 4u, src, w, rgba, 0);
    }
    if (eng_coherence_log())
        fprintf(stderr, "[rsx engine] guest_wrote %u:0x%08X %ux%u -> surface 0x%08X at %u,%u:"
                        " %u non-zero pixels\n", location, offset, w, h, s->offset, x, y,
                eng_nonzero_pixels(rows, w * h, 4u));
    g.be->color_target_write(g.be->user, s->handle, x, y, w, h, rows, w * 4u);
}

static u32 eng_current_surface(void)
{
    u32 slots[RSX_BE_MAX_COLOR_TARGETS];
    return eng_current_target_set(slots) ? slots[0] : ENG_INVALID;
}

/* ---- per-zeta depth ------------------------------------------------------ */

/* One depth target per guest zeta address. Sharing a single resource across a
 * title's shadow, scene and post passes cross-contaminates later depth tests;
 * upstream's ef3271b records that as "the black player-character mass". */
static void eng_zdepth_extend(eng_zdepth* z, u32 rt_w, u32 rt_h)
{
    if (!rt_w) rt_w = g.width;
    if (!rt_h) rt_h = g.height;
    if (rt_w > z->ext_w) z->ext_w = rt_w < z->w ? rt_w : z->w;
    if (rt_h > z->ext_h) z->ext_h = rt_h < z->h ? rt_h : z->h;
}

static u32 eng_zdepth_get_alloc(u32 location, u32 offset, u32 rt_w, u32 rt_h);
/* The depth target for this zeta, remembering the area the pass renders:
 * the allocation is at least the canvas, and a reader samples the rendered
 * area in 0..1 -- A Crack in Time draws its scene at 960x704 into a depth
 * buffer the canvas makes 1280x720, and its 64x64 shadow maps likewise. */
static u32 eng_zdepth_get(u32 location, u32 offset, u32 rt_w, u32 rt_h)
{
    const u32 slot = eng_zdepth_get_alloc(location, offset, rt_w, rt_h);
    if (slot != ENG_INVALID) g.zdepths[slot].last_use = ++g.surf_serial;
    if (slot != ENG_INVALID && rt_w && rt_h) {
        eng_zdepth* z = &g.zdepths[slot];
        const u32 uw = rt_w < z->w ? rt_w : z->w, uh = rt_h < z->h ? rt_h : z->h;
        if (uw != z->used_w || uh != z->used_h) {   /* copies of the old area are stale */
            z->used_w = uw; z->used_h = uh;
            z->snapshot_valid = 0; z->as_color_valid = 0; z->zview_valid = 0;
        }
    }
    return slot;
}

/* What the shadow maps drawn at their own scale (rsx_depth_target_scale) may
 * take together, each with its snapshot: a sixteenth of the card's video memory,
 * 192-512 MB (about 450 at 7 GB: Zolar's eight 512x512 maps fit); RACACIT_SHADOW_MB
 * sets it. The small maps (under 512 a side) get half of that, so a crowd of
 * them cannot take the hero's and the sun's room.
 * A fight's shadow pool makes dozens of maps a frame. In the owner's v96 Valkyrie
 * fleet fight its 512x512 ones, 32 MB + 16 MB each at 4x, took the process to 7.9
 * GB of a 7 GB budget; every failed allocation then waited for the GPU, 100+ ms
 * frames. Past the cap, or while the card is short (g_rsx_vram_tight), a new map
 * is made one pixel wider: not a power of two, so the backend draws it at the
 * scene's scale, as before v96, and the engine's own accounting (which goes by
 * size) agrees. 1 if a w x h map fits beside the others (bar `skip`). */
static u64 eng_zdepth_bytes(const eng_zdepth* z);
volatile int g_rsx_vram_tight;
extern unsigned g_rsx_vram_budget_mb;
static int eng_shadow_room(u32 w, u32 h, u32 skip)
{
    if (g_rsx_vram_tight) return 0;
    static u64 cap;
    if (!cap) { const char* e = getenv("RACACIT_SHADOW_MB"); const long v = e ? atol(e) : 0;
                u64 mb = v > 0 ? (u64)v : g_rsx_vram_budget_mb / 16u;
                if (v <= 0) { if (mb < 192u) mb = 192u; if (mb > 512u) mb = 512u; }
                cap = mb << 20; }
    const int small_ = w < 512u && h < 512u;
    const double sc = rsx_depth_target_scale(w, h);
    const u64 nb = (u64)((double)w * h * 12.0 * sc * sc);
    u64 all = nb, sm = small_ ? nb : 0;
    for (u32 i = 0; i < g.n_zdepths && all <= cap; i++) {
        const eng_zdepth* z = &g.zdepths[i];
        if (i == skip || !z->handle || rsx_depth_target_scale(z->w, z->h) == g_rsx_res_scale) continue;
        const u64 b = eng_zdepth_bytes(z);
        all += b;
        if (z->w < 512u && z->h < 512u) sm += b;
    }
    return all <= cap && (!small_ || sm <= cap / 2u);
}

static u32 eng_zdepth_get_alloc(u32 location, u32 offset, u32 rt_w, u32 rt_h)
{
    /* The attachment must cover the whole canvas: an early pass declaring a
     * smaller clip than the live viewport otherwise gets a target the host
     * API rejects when a later, larger pass binds it. */
    /* A small pass (a shadow map) gets its own size: a canvas-sized buffer
     * for each of a pool's dozens of maps was most of a gigabyte. */
    /* So does a shadow map the backend draws at its own scale
     * (rsx_depth_target_scale): A Crack in Time's 512x512 hero and sun maps
     * covered a quarter of the canvas and got canvas-sized (1280x720, not a
     * power of two), which kept them at the scene's scale. A later larger
     * pass at the address grows the buffer as for any other. */
    u32 want_w = rt_w, want_h = rt_h;
    /* Every shadow-map size, also where its scale happens to be the scene's. A 1024x1024
     * map from 2x up took the canvas rule below: 1280x1024 of depth, 163 MB at 4x, for each
     * of the pool's addresses. A broken crate or a crowd repacks the pool: over 7 GB within
     * seconds, on any card that had it, then failed allocations and every texture thrown out. */
    const int shadow_size = rt_w && rt_h && rsx_depth_target_is_map(rt_w, rt_h);
    /* v113-android.42: a square pass keeps its own size too. The shadow pool's big maps are not
     * powers of two in every level: the owner's .41 log (Zolar Forest, Thor) has Z16 passes of
     * 544x544, 576x576, 608x608 and 640x640, the size and the addresses moving from frame to
     * frame as the pool repacks. From 480x480 up they are a quarter of the canvas, so each
     * address got a canvas-sized buffer -- "depth 0:0x01A5D900 1280x720 for a 608x608 pass", 2.5
     * to 3 times the pixels, with its snapshot, at the scene's scale: 374-552 MB in 32-44 depth
     * buffers, the hard limit reached ("over the hard limit ... its contents are lost"), 4,925
     * depth buffers evicted and made again in 3,600 frames -- 10 to 30 new ones in the frames
     * [hitch] printed -- and the image pool swinging between 17 and 36 blocks of 64 MB. The
     * small maps (288x288, 128x288) always had their own size, by the area test below, and are
     * read the same way. A later larger pass at the address grows the buffer as for any other.
     * RACACIT_Z_SQUARE=0: the canvas rule for them, as before. */
    static int s_z_square = -1;
    if (s_z_square < 0) { const char* e = getenv("RACACIT_Z_SQUARE");
#if defined(__ANDROID__)
                          s_z_square = !(e && *e == '0');
#else
                          s_z_square = e && *e == '1';
#endif
    }
    const int own_size = shadow_size ||
                         (s_z_square && rt_w == rt_h && rt_w >= 32u && rt_w <= 1024u);
    if (!own_size && (!rt_w || !rt_h || (u64)rt_w * rt_h * 4u >= (u64)g.width * g.height)) {
        want_w = rt_w > g.width ? rt_w : g.width;
        want_h = rt_h > g.height ? rt_h : g.height;
    }
    if (want_w > ENG_MAX_SURFACE_DIM || want_h > ENG_MAX_SURFACE_DIM)
        return ENG_INVALID;

    u32 slot = ENG_MAX_ZDEPTHS, shrink = 0;
    { const u32 i = eng_z_first(location, offset);
      if (i != ENG_INVALID) {
          eng_zdepth* z = &g.zdepths[i];
          /* The pool repacks: the address of the hero's 512x512 map is
           * drawn at 1024x512 once a few seconds into Zolar, and grown to
           * canvas size the buffer stayed at the scene's scale for the
           * session. A shadow pass takes it back to its own size once no pass
           * has needed more than the shadow passes there for ~2 s (a pass
           * that needs it every frame keeps it big: no churn). */
          if (shadow_size) {
              if (rt_w > z->sh_w) z->sh_w = rt_w;
              if (rt_h > z->sh_h) z->sh_h = rt_h;
          } else if (want_w > z->sh_w || want_h > z->sh_h) {
              z->big_frame = g.frames + 1u;
          }
          shrink = shadow_size && z->w >= want_w && z->h >= want_h &&
                   !rsx_depth_target_is_map(z->w, z->h) && rsx_depth_target_is_map(z->sh_w, z->sh_h) &&
                   g.frames + 1u - z->big_frame > 120u &&
                   (rsx_depth_target_scale(z->sh_w, z->sh_h) <= g_rsx_res_scale || eng_shadow_room(z->sh_w, z->sh_h, i));
          if (!shrink && z->w >= want_w && z->h >= want_h) { eng_zdepth_extend(z, rt_w, rt_h); return i; }
          slot = i;
          if (shrink) { want_w = z->sh_w; want_h = z->sh_h; }
          else {
              if (want_w < z->w) want_w = z->w;
              if (want_h < z->h) want_h = z->h;
          }
      } }
    /* Only where the scene's scale saves anything: at 4x it would cost more. */
    if (rsx_depth_target_scale(want_w, want_h) > g_rsx_res_scale && !eng_shadow_room(want_w, want_h, slot)) {
        static unsigned long long n; ++n;
        if (n <= 8 || (n & (n - 1)) == 0)
            fprintf(stderr, "[rsx engine] shadow maps past their memory cap: depth %u:0x%08X %ux%u made at the scene's scale (%llu so far)%c",
                    location, offset, want_w, want_h, n, 10);
        want_w++;
    }
    if (slot == ENG_MAX_ZDEPTHS) {
        if (g.n_zdepths < ENG_MAX_ZDEPTHS) {
            slot = g.n_zdepths;
        } else {
            slot = eng_zdepth_victim();
            if (slot == ENG_INVALID) {             /* least recently bound */
                slot = 0;
                for (u32 i = 1; i < g.n_zdepths; i++)
                    if (g.zdepths[i].last_use < g.zdepths[slot].last_use) slot = i;
            }
            { static u32 logs = 0; if (logs++ < 4)
                fprintf(stderr, "[rsx engine] depth list full: 0x%08X replaces 0x%08X%c",
                        offset, g.zdepths[slot].offset, 10); }
        }
    }

    const u64 c0_ = eng_hf_tsc();
    const u32 handle = g.be->depth_target_create(g.be->user, want_w, want_h);
    if (!handle)
        return (slot < g.n_zdepths && g.zdepths[slot].handle) ? slot : ENG_INVALID;
    { static u32 logs;   /* which depth buffers a level makes, and at what scale */
      if (logs++ < 64)
          fprintf(stderr, "[rsx engine] depth %u:0x%08X %ux%u for a %ux%u pass, x%.2f%s%c", location, offset,
                  want_w, want_h, rt_w, rt_h, (double)rsx_depth_target_scale(want_w, want_h),
                  shrink ? " (back to its shadow maps' size)" : "", 10); }

    eng_zdepth* z = &g.zdepths[slot];
    /* A buffer remade at its own address after this frame wrote it: what was
     * drawn there is gone before anything later in the frame reads it. */
    if (z->handle && z->location == location && z->offset == offset && z->had_write && z->last_write > s_frame_serial) {
        static unsigned long long n; ++n;
        if (n <= 32 || (n & (n - 1)) == 0)
            fprintf(stderr, "[rsx engine] depth %u:0x%08X %ux%u (x%.2f) drawn this frame, remade %ux%u (x%.2f) for a %ux%u pass%s, frame %u (%llu so far)%c",
                    location, offset, z->w, z->h, (double)rsx_depth_target_scale(z->w, z->h), want_w, want_h,
                    (double)rsx_depth_target_scale(want_w, want_h), rt_w, rt_h, shrink ? " (back to its shadow maps' size)" : "",
                    g.frames, n, 10);
    }
    if (z->handle) g.be->depth_target_release(g.be->user, z->handle);
    /* RACiT: the depth snapshot is owned by the backend (one per depth
     * object, reused), so it is not released here as upstream does. */
    if (z->conv) g.be->texture_release(g.be->user, z->conv);
    if (z->dbz_copy && g.be->texture_release) g.be->texture_release(g.be->user, z->dbz_copy);
    z->dbz_copy = 0; z->dbz_w = z->dbz_h = 0; z->dbz_serial = 0;
    z->conv = 0;
    s_hf.create_cyc += eng_hf_tsc() - c0_; s_hf.zcreates++;
    if (slot >= g.n_zdepths || z->location != location || z->offset != offset) {
        z->sh_w = shadow_size ? rt_w : 0; z->sh_h = shadow_size ? rt_h : 0;
        z->big_frame = shadow_size ? 0u : g.frames + 1u;
        z->bpp = 0;
    }
    z->location = location; z->offset = offset;
    z->w = want_w; z->h = want_h;
    z->handle = handle;
    z->snapshot = 0;
    z->cleared = 0;
    z->had_write = 0;
    z->last_write = 0;
    z->ww_epoch = 0; z->ww_check_frame = 0; z->ww_stale = 0;   /* a new buffer: no verdict of the old one */
    z->snapshot_valid = 0;
    z->zview = 0; z->zview_valid = 0;   /* it went with the old target */
    z->depth_serial = 0;
    z->guest_dirty = 0;
    z->ext_w = z->ext_h = 0;
    eng_zdepth_extend(z, rt_w, rt_h);
    if (z->as_color) g.be->color_target_release(g.be->user, z->as_color);
    z->as_color = 0;
    z->as_color_valid = 0;
    if (z->as_color_spare) g.be->color_target_release(g.be->user, z->as_color_spare);
    z->as_color_spare = 0;
    z->used_w = z->used_h = 0;
    z->last_use = ++g.surf_serial;
    if (slot == g.n_zdepths) g.n_zdepths++;
    g.addr_dirty = 1;
    g.bind_epoch++;
    return slot;
}

/* A depth target read back as a texture, but only once the pass has executed
 * a depth-WRITING draw: a write-enable bit alone does not prove the pass
 * produced a usable depth map, and a clear-only zeta falls through to guest
 * memory instead (rsx_live_draw.c:6016-6018, 6265-6269). */
/* tex_w x tex_h: the size the reader declares, when it is not the area the
 * pass drew (0 = that area). A swizzled shadow map drawn at 512x256 and read
 * as a 512x512 texture is its top half: stretching the drawn area over the
 * whole texture put every lookup on the wrong row. */
static u64 s_snap_builds, s_ascolor_builds, s_memo_hits;
static u32 eng_zdepth_snapshot_tex(u32 slot, u32 tex_w, u32 tex_h)
{
    eng_zdepth* z = &g.zdepths[slot];
    if (!z->handle || !z->had_write) return 0;
    const u32 uw = z->used_w ? z->used_w : z->w, uh = z->used_h ? z->used_h : z->h;
    if (!g.be->depth_snapshot_sized || (tex_w == uw && tex_h == uh)) tex_w = tex_h = 0;
    if (z->snapshot_valid && z->snapshot && z->snap_w == tex_w && z->snap_h == tex_h) return z->snapshot;
    if (!g.be->depth_snapshot) return 0;
    s_snap_builds++; s_hf.snaps++;
    const u64 c0_ = eng_hf_tsc();
    const u32 tex = (tex_w && tex_h)
        ? g.be->depth_snapshot_sized(g.be->user, z->handle, uw, uh, tex_w, tex_h)
        : g.be->depth_snapshot(g.be->user, z->handle, uw, uh);
    s_hf.snap_cyc += eng_hf_tsc() - c0_;
    if (!tex) return 0;
    /* RACiT: no release of the previous snapshot here (upstream ec5a7a6f):
     * the Vulkan backend owns one snapshot image per depth target and swaps
     * it with a spare, so the old handle is still its own. */
    z->snapshot = tex;
    z->snapshot_valid = 1;
    z->snap_w = tex_w; z->snap_h = tex_h;
    return tex;
}
static u32 eng_zdepth_snapshot(u32 slot)
{
    return eng_zdepth_snapshot_tex(slot, 0, 0);
}

/* 0.5.8: the depth target itself, read in place. A copy (eng_zdepth_snapshot) takes the whole image through
 * memory twice, depth to a buffer and the buffer to an R32F texture: ~24 MB for the 960x704 scene at 1.5x, three
 * and more times a frame, for a depth nothing writes again before it has been read. `how`: 1 = the reader
 * fetches texels (Load), 2 = it filters. 0 = not here, take the copy. The texture is the whole target,
 * whatever part of it the pass used. */
extern unsigned g_rsx_depth_direct;
static u64 s_zview_reads;
static u32 eng_zdepth_direct(u32 slot, unsigned how)
{
    eng_zdepth* z = &g.zdepths[slot];
    if (g_rsx_depth_direct < how || !g.be->depth_view || !z->handle || !z->had_write) return 0;
    if (z->zview_valid && z->zview) return z->zview;
    const u32 t = g.be->depth_view(g.be->user, z->handle);
    if (!t) return 0;
    s_zview_reads++;
    z->zview = t; z->zview_valid = 1;
    return t;
}
/* A read with a depth format, as tex_w x tex_h: in place when that is the whole target. */
static u32 eng_zdepth_read(u32 slot, u32 tex_w, u32 tex_h)
{
    const eng_zdepth* z = &g.zdepths[slot];
    if (tex_w == z->w && tex_h == z->h && (!z->used_w || z->used_w == z->w) && (!z->used_h || z->used_h == z->h)) {
        const u32 t = eng_zdepth_direct(slot, 2u);
        if (t) return t;
    }
    return eng_zdepth_snapshot_tex(slot, tex_w, tex_h);
}

/* A depth buffer sampled with a COLOUR format reads its raw D24S8 words: in
 * A8R8G8B8, a = depth[23:16], r = depth[15:8], g = depth[7:0], b = stencil.
 * PS3 titles reconstruct depth that way -- A Crack in Time's blob shadows and
 * decals read the scene depth at 0x1380000 as ARGB8 to project onto the
 * ground. Its colour twin there is never written (the pass that fills the
 * depth masks colour off), so reading that gave depth 0 and every decal
 * painted its whole quad: the dark box around the player. Built on the GPU
 * from the depth snapshot by one full-screen draw, at most once per change.
 * The 24-bit value is rounded and capped, not "+ 0.5": in float, 1.0 x
 * 16777215 + 0.5 rounds up to 16777216 = 0x1000000, whose low 24 bits are 0 --
 * the far plane read as the nearest depth. A Crack in Time copies its scene
 * depth this way (pass b87682533c764a97 into 0x01380000) for every particle
 * and effect pass after it; over open sky (depth 1.0) the copy said 0, and
 * all of them failed their depth test there: the Aphelion's blaster bolts
 * were invisible until they flew in front of something. */
static const char* const kEngDepthAsColorPS =
"struct PSInput {\n"
"    float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1;\n"
"    float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
"    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7;\n"
"};\n"
"Texture2D    rsx_tex[16] : register(t0);\n"
"SamplerState rsx_samp[16] : register(s0);\n"
"cbuffer PSConstants : register(b1) {\n"
"    float4 fp_constants[1];\n"
"    float4 fp_alpha;\n"
"};\n"
"float4 main(PSInput input) : SV_TARGET {\n"
"    float2 sz; rsx_tex[0].GetDimensions(sz.x, sz.y);\n"
"    float d = rsx_tex[0].Load(int3(int2(input.position.xy * fp_constants[0].xy * sz), 0)).r;\n"
"    uint z = min((uint)round(saturate(d) * 16777215.0), 16777215u);\n"
"    return float4((float)((z >> 8) & 255u), (float)(z & 255u), 0.0,\n"
"                  (float)((z >> 16) & 255u)) / 255.0;\n"
"}\n";

/* The fragment constant block last handed to the backend (rsx_draw_engine
 * draw path): an identical one is not sent again. Anything else that binds
 * fragment constants resets s_ps_last_n. */
static u8* s_ps_last; static u32 s_ps_last_n, s_ps_last_cap;
static u32 s_d2c_pipe;        /* 0 = not built yet, ENG_INVALID = failed */
/* Its vertex shader: kEngFixedVS's transform, but only ATTR0 declared. The
 * pass is fed one vertex slot (position), and a vertex input with no
 * attribute behind it is a Vulkan error (VUID-VkGraphicsPipelineCreateInfo-
 * Input-07904) that reads whatever the driver leaves there. */
static const char* const kEngDepthAsColorVS =
"struct VSInput { float4 a0:ATTR0; };\n"
"struct VSOutput {\n"
"    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
"    float4 fog:FOG;\n"
"    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
"    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
"};\n"
"cbuffer VPConst : register(b0) {\n"
"    float4 vp_c[512];\n"
"    float4 vp_posscale;\n"
"    float4 vp_posoffset;\n"
"};\n"
"VSOutput main(VSInput input) {\n"
"    float4 _p = float4(dot(vp_c[0], input.a0), dot(vp_c[1], input.a0),\n"
"                       dot(vp_c[2], input.a0), dot(vp_c[3], input.a0));\n"
"    float _m = dot(abs(vp_c[0]), 1.0) + dot(abs(vp_c[1]), 1.0)\n"
"             + dot(abs(vp_c[2]), 1.0) + dot(abs(vp_c[3]), 1.0);\n"
"    if (_m == 0.0) _p = input.a0;\n"
"    VSOutput Out;\n"
"    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
"    Out.col0 = (float4)0; Out.col1 = float4(0,0,0,1); Out.fog = (float4)0;\n"
"    Out.t0 = (float4)0; Out.t1 = (float4)0; Out.t2 = (float4)0; Out.t3 = (float4)0;\n"
"    Out.t4 = (float4)0; Out.t5 = (float4)0; Out.t6 = (float4)0; Out.t7 = (float4)0;\n"
"    return Out;\n"
"}\n";
static const char* const kEngFixedVS;

static u32 eng_zdepth_as_color(u32 slot)
{
    eng_zdepth* z = &g.zdepths[slot];
    if (z->as_color_valid && z->as_color) return z->as_color;
    s_ascolor_builds++; s_hf.snaps++;
    const u32 direct = eng_zdepth_direct(slot, 1u);
    u32 snap = direct ? direct : eng_zdepth_snapshot(slot);
    if (!snap) return 0;
    z = &g.zdepths[slot];
    const u32 cw = z->used_w ? z->used_w : z->w, ch = z->used_h ? z->used_h : z->h;
    if (z->as_color && (z->as_color_w != cw || z->as_color_h != ch)) {
        /* A depth buffer used at two sizes (a full and a half-size pass over
         * the same memory) alternates: keep the other size's target as a
         * spare instead of a release and a create each time. */
        const u32 sp = z->as_color_spare, sw = z->spare_w, sh = z->spare_h;
        z->as_color_spare = z->as_color; z->spare_w = z->as_color_w; z->spare_h = z->as_color_h;
        z->as_color = 0;
        if (sp && sw == cw && sh == ch) { z->as_color = sp; z->as_color_w = cw; z->as_color_h = ch; }
        else if (sp) g.be->color_target_release(g.be->user, sp);
    }
    if (!z->as_color) {
        z->as_color = g.be->color_target_create(g.be->user, RSX_BE_FMT_R8G8B8A8, cw, ch, NULL, 0);
        if (!z->as_color) return 0;
        z->as_color_w = cw; z->as_color_h = ch;
    }
    rsx_vertex_layout_plan lp;
    rsx_vertex_layout_plan_init(&lp, 1u);
    rsx_be_render_state rs;
    memset(&rs, 0, sizeof rs);
    rs.color_mask = 0x01010101u;
    if (!s_d2c_pipe) {
        s_d2c_pipe = g.be->pipeline_create(g.be->user, kEngDepthAsColorVS, kEngDepthAsColorPS, &rs, &lp,
                                           lp.stride, RSX_BE_FMT_R8G8B8A8, 1u);
        if (!s_d2c_pipe) {
            s_d2c_pipe = ENG_INVALID;
            fprintf(stderr, "[rsx engine] depth-as-colour pipeline FAILED; such reads stay guest memory%c", 10);
        }
    }
    if (s_d2c_pipe == ENG_INVALID) return 0;

    static u8 vcb[ENG_VP_CB_BYTES];
    { const float one[4] = { 1, 1, 1, 0 };
      memcpy(vcb + RSX_DSP_NUM_CONSTANTS * 16u, one, sizeof one); }
    /* One over the target's size in the backend's pixels: the shader reads
     * the snapshot texel under each pixel at whatever scale the snapshot is
     * (a shadow map's is not the scene's: rsx_depth_target_scale). */
    const float rs_ = g_rsx_res_scale;
    const float tw_ = rs_ == 1.0f ? (float)cw : (float)(u32)((float)cw * rs_ + 0.5f);
    const float th_ = rs_ == 1.0f ? (float)ch : (float)(u32)((float)ch * rs_ + 0.5f);
    /* Read in place, the texture is the whole target, not the used corner a copy holds: one over its own size,
     * so that a pixel still reads the texel under it. */
    const float dw_ = !direct ? tw_ : rs_ == 1.0f ? (float)z->w : (float)(u32)((float)z->w * rs_ + 0.5f);
    const float dh_ = !direct ? th_ : rs_ == 1.0f ? (float)z->h : (float)(u32)((float)z->h * rs_ + 0.5f);
    const float pcb[8] = { 1.0f / dw_, 1.0f / dh_, 0, 0, 0, 0, 0, 0 };
    u32 tex[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc smp[RSX_BE_MAX_TEXTURES];
    u32 vtex[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_sampler_desc vsmp[RSX_BE_MAX_VERTEX_TEXTURES];
    memset(tex, 0, sizeof tex); memset(smp, 0, sizeof smp);
    memset(vtex, 0, sizeof vtex); memset(vsmp, 0, sizeof vsmp);
    tex[0] = snap;
    static const float quad[6][4] = {
        { -1, -1, 0, 1 }, { 1, -1, 0, 1 }, { 1, 1, 0, 1 },
        { -1, -1, 0, 1 }, { 1, 1, 0, 1 }, { -1, 1, 0, 1 } };
    g.be->bind_targets(g.be->user, &z->as_color, 1, 0);
    g.be->bind_pipeline(g.be->user, s_d2c_pipe);
    g.be->bind_vs_constants(g.be->user, vcb, ENG_VP_CB_BYTES);
    s_vp_cb_bound = vcb;
    g.be->bind_ps_constants(g.be->user, pcb, sizeof pcb);
    s_ps_last_n = 0;
    g.be->bind_textures(g.be->user, tex, smp, 1u);
    g.be->bind_vertex_textures(g.be->user, vtex, vsmp, 0u);
    g.be->set_viewport(g.be->user, 0.0f, 0.0f, (float)cw, (float)ch);
    g.be->set_scissor(g.be->user, 0, 0, cw, ch);
    g.be->set_stencil_ref(g.be->user, 0);
    eng_set_half_rate(0u);
    g.be->draw(g.be->user, RSX_TOPOLOGY_TRIANGLES, quad, 6, 16, NULL, 0);
    z->as_color_valid = 1;
    /* RSX_ENG_D2C_CHECK=<n>: the first n of these passes read back and
     * compared with the snapshot they were made from (both at the guest's
     * size): how many pixels hold their depth's 24 bits. */
    { static long chk = -1;
      if (chk < 0) { const char* e = getenv("RSX_ENG_D2C_CHECK"); chk = e ? atol(e) : 0; }
      if (chk > 0 && g.be->readback) {
          chk--;
          if (direct) snap = eng_zdepth_snapshot(slot);   /* the copy it did without, to compare with */
          u8* c = (u8*)malloc((size_t)cw * ch * 4u); float* d = (float*)malloc((size_t)cw * ch * 4u);
          if (c && d && !g.be->readback(g.be->user, z->as_color, 0, 0, cw, ch, c, cw * 4u) &&
              !g.be->readback(g.be->user, snap, 0, 0, cw, ch, d, cw * 4u)) {
              u64 ok = 0, n = (u64)cw * ch;
              for (u64 i = 0; i < n; i++) {
                  const double v = (d[i] < 0 ? 0 : d[i] > 1 ? 1 : d[i]) * 16777215.0 + 0.5;
                  const u32 want = v >= 16777215.0 ? 16777215u : (u32)v;
                  const u32 got = ((u32)c[i * 4 + 3] << 16) | ((u32)c[i * 4 + 0] << 8) | c[i * 4 + 1];
                  if ((got > want ? got - want : want - got) <= 1u) ok++;
              }
              fprintf(stderr, "[rsx engine] depth-as-colour check 0x%08X %ux%u (depth x%.2f): %llu of %llu pixels hold their depth%c",
                      z->offset, cw, ch, (double)rsx_depth_target_scale(z->w, z->h),
                      (unsigned long long)ok, (unsigned long long)n, 10);
          }
          free(c); free(d);
      } }
    return z->as_color;
}

/* PS3RECOMP_ENG_DEPTH_VIA_GUEST=1 (read at engine init): a depth target read
 * as A8R8G8B8 or DEPTH16 goes through guest memory even when the backend can
 * convert it itself (eng_zdepth_as_color). */
static int s_depth_via_guest;

/* A Z24S8 depth target read as a linear A8R8G8B8 texture of its own pitch:
 * a deferred renderer rebuilding depth from the bytes. Storing it into guest
 * memory for that (eng_zdepth_to_guest) waits for the GPU, converts on the CPU
 * and decodes and uploads the texture again, every time the depth changed:
 * at several reads a frame that is most of the FIFO thread. The backend
 * converts it on the GPU instead, in command order, into the texels the
 * decode would give, and the unit samples a view of that with its own
 * crossbar. Guest memory is left as it was (guest_dirty stays set for any
 * other reader). That holds for the zeta still bound too: a title may read
 * its depth with depth writes off and the zeta left in place, and the
 * conversion, in command order, takes the depth as the draws so far left it,
 * which is what the store reads back.
 * A Z16 depth target read as a linear DEPTH16 texture of its own pitch, a
 * shadow map, takes the same way: without it every read of a freshly
 * rendered shadow map is a wait for the GPU plus a decode and an upload of
 * up to 2 MB. Returns the view, or 0 for the store through guest memory. */
static u32 eng_zdepth_as_color_conv(u32 slot, const rsx_dsp_texture* t)   /* upstream; RACiT binds eng_zdepth_as_color */
{
    eng_zdepth* z = &g.zdepths[slot];
    const u32 base_fmt = t->format & RSX_TEX_FMT_BASE_MASK & ~(u32)RSX_TEX_FMT_UNNORM;
    const int z16 = z->zfmt == 1u;      /* SURFACE_FORMAT Z16 */
    const int bytes = base_fmt == RSX_TEX_FMT_A8R8G8B8 && !z16 && !rsx_texture_argb_is_rgba();
    const int d16 = base_fmt == RSX_TEX_FMT_DEPTH16 && z16;
    if (s_depth_via_guest || !g.be->depth_as_color || !g.be->surface_view ||
        !z->handle || !(bytes || d16) || !(t->format & RSX_TEX_FMT_LINEAR) ||
        t->cubemap || t->dimension == 3 || t->mipmaps > 1)
        return 0;
    const u32 used_w = z->used_w < z->w ? z->used_w : z->w;
    const u32 used_h = z->used_h < z->h ? z->used_h : z->h;
    if (!t->width || !t->height || t->width > used_w || t->height > used_h ||
        t->pitch != z->pitch)
        return 0;
    if (!z->conv || z->conv_serial != z->depth_serial || z->conv_fmt != base_fmt ||
        z->conv_w != t->width || z->conv_h != t->height) {
        const u32 tex = g.be->depth_as_color(g.be->user, z->handle, t->width, t->height,
                                             base_fmt);
        if (!tex) return 0;
        if (z->conv) g.be->texture_release(g.be->user, z->conv);
        z->conv = tex;
        z->conv_w = t->width; z->conv_h = t->height; z->conv_fmt = base_fmt;
        z->conv_serial = z->depth_serial;
    }
    return g.be->surface_view(g.be->user, z->conv, t->remap & 0xFFFFu, t->format);
}

/* ---- textures ------------------------------------------------------------ */

static rsx_be_format eng_texfmt(rsx_texfmt f)
{
    switch (f) {
    case RSX_TEXFMT_R8:              return RSX_BE_FMT_R8;
    case RSX_TEXFMT_R8G8:            return RSX_BE_FMT_R8G8;
    case RSX_TEXFMT_R8G8B8A8:        return RSX_BE_FMT_R8G8B8A8;
    case RSX_TEXFMT_BC1:             return RSX_BE_FMT_BC1;
    case RSX_TEXFMT_BC2:             return RSX_BE_FMT_BC2;
    case RSX_TEXFMT_BC3:             return RSX_BE_FMT_BC3;
    case RSX_TEXFMT_R16:             return RSX_BE_FMT_R16;
    case RSX_TEXFMT_R16G16:          return RSX_BE_FMT_R16G16;
    case RSX_TEXFMT_R16G16F:         return RSX_BE_FMT_R16G16F;
    case RSX_TEXFMT_R16G16B16A16F:   return RSX_BE_FMT_R16G16B16A16F;
    case RSX_TEXFMT_R32F:            return RSX_BE_FMT_R32F;
    case RSX_TEXFMT_R32G32B32A32F:   return RSX_BE_FMT_R32G32B32A32F;
    default:                         return RSX_BE_FMT_R8;
    }
}

/* How many guest bytes a texture occupies: the whole mip chain, times six for
 * a cube map. That is what the content hash has to cover, or a title
 * animating one face or one lower level keeps its stale upload. */
static u32 eng_texture_span(u32 fmt, u32 w, u32 h, u32 levels, u32 pitch, int cube)
{
    if (cube) return rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) * 6u;
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 n = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!n) return 0;
    return lv[n - 1].offset + lv[n - 1].tl.face_bytes;
}

/* A 3D texture: each level is `depth` slices (halving with the level), one
 * face_bytes each -- consecutive for a linear image, one Morton block for a
 * swizzled one. */
static u32 eng_texture_span_3d(u32 fmt, u32 w, u32 h, u32 depth, u32 levels, u32 pitch)
{
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 n = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!n) return 0;
    u32 total = 0, d = depth ? depth : 1u;
    for (u32 m = 0; m < n; m++) { total += lv[m].tl.face_bytes * d; if (d > 1) d >>= 1; }
    return total;
}

/* Slice z of a swizzled 3D level, de-interleaved into row-major rows of
 * w * bpp bytes, so the 2D decode can convert it as a linear image. */
static void eng_deswizzle_3d_slice(u8* dst, const u8* src, u32 w, u32 h, u32 d, u32 z, u32 bpp)
{
    u32 lw = 0, lh = 0, ld = 0;
    while ((1u << lw) < w) lw++;
    while ((1u << lh) < h) lh++;
    while ((1u << ld) < d) ld++;
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++)
            memcpy(dst + ((size_t)y * w + x) * bpp,
                   src + (size_t)rsx_swizzle_offset_3d(x, y, z, lw, lh, ld) * bpp, bpp);
}

/* Slice z of a block-compressed 3D level in NVIDIA's VTC layout
 * (https://registry.khronos.org/OpenGL/extensions/NV/NV_texture_compression_vtc.txt),
 * into dst in plain S3TC order. Slices go in groups of four, and each 4x4x4
 * block is four consecutive 4x4 blocks, one per layer; the d % 4 slices left
 * over form a last group of 4x4x1, 4x4x2 or 4x4x3 blocks. So block i of slice
 * z is at (4 * floor(z / 4) * blocks + i * n + z % 4) * block_bytes, n the
 * layer count of z's group. For full groups that is the spec's blockIndex; for
 * the last group the spec's formula stores the slices one after another, which
 * contradicts its prose for d % 4 >= 2, and the prose is followed. `blocks` is
 * the blocks in one slice. Only a volume whose width and height are powers of
 * two is stored this way; any other is slice after slice. */
static void eng_unvtc_3d_slice(u8* dst, const u8* src, u32 blocks, u32 d, u32 z, u32 block_bytes)
{
    const u32 group = z & ~3u;
    const u32 n = group + 4 <= d ? 4 : d - group;
    const u8* base = src + (size_t)group * blocks * block_bytes;
    for (u32 i = 0; i < blocks; i++)
        memcpy(dst + (size_t)i * block_bytes,
               base + ((size_t)i * n + (z & 3)) * block_bytes, block_bytes);
}

/* One hash per cached texture per presented frame. Word-at-a-time FNV over
 * the whole span is deliberately cheap: this is a mutation detector, not a
 * content id (rsx_live_draw.c:2002-2026). */
/* RSX_ENG_STATS: what the texture cache costs (hash vs upload). */
static u64 s_tex_slot_cyc, s_tex_ww_skips, s_geom_ww_skips;
static u64 s_tex_hash_cyc, s_tex_hash_bytes, s_tex_hashes, s_tex_up_cyc, s_tex_ups, s_tex_lookups, s_tex_probe;
static u64 eng_texture_content_hash(u32 location, u32 offset, u32 span,
                                    int* readable)
{
    /* in tiled main memory, every byte the texture's texels are stored in */
    if (rsx_tiling_active()) rsx_tiling_footprint(location, offset, span, &offset, &span);
    const u8* src = span ? eng_guest_ptr(NULL, location, offset, span) : NULL;
    if (!src) { *readable = 0; return 0; }
    const u64 t0 = eng_rdtsc();
    const u64 hash = span >= 256 ? eng_hash_long(src, span, 0x746578ull) : eng_hash_bytes(src, span, 0x746578ull);
    s_tex_hash_cyc += eng_rdtsc() - t0;
    s_tex_hash_bytes += span; s_tex_hashes++;
    *readable = 1;
    return hash;
}

/* The cheap per-frame change check: 64 bytes out of every 2 KB, plus the
 * last 64. A rewrite of the whole texture (a video frame, a UI redraw, a
 * streamed replacement) changes it at once; a small write between the
 * sampled blocks is left to the full hash, which every texture still gets
 * every ENG_TEXHASH_FULL_EVERY frames. */
#define ENG_TEXHASH_STRIDE      2048u
#define ENG_TEXHASH_FULL_EVERY  8u          /* a power of two */
#define ENG_TEXHASH_SMALL       16384u      /* at or below: full every frame */
static u64 eng_texture_sparse_hash(u32 location, u32 offset, u32 span,
                                   int* readable)
{
    if (rsx_tiling_active()) rsx_tiling_footprint(location, offset, span, &offset, &span);
    const u8* src = span ? eng_guest_ptr(NULL, location, offset, span) : NULL;
    if (!src) { *readable = 0; return 0; }
    u64 hash = 1469598103934665603ull;
    for (u32 i = 0; i + 64 <= span; i += ENG_TEXHASH_STRIDE)
        for (u32 k = 0; k < 64; k += 8) {
            u64 word;
            memcpy(&word, src + i + k, sizeof(word));
            hash = (hash ^ word) * 1099511628211ull;
        }
    for (u32 i = span > 64 ? span - 64 : 0; i < span; i++)
        hash = (hash ^ src[i]) * 1099511628211ull;
    *readable = 1;
    return hash;
}

/* Whether a cached texture gets the full hash at this use: always when it
 * is small or under PS3RECOMP_ENG_TEXHASH_FULL=1 (the old behaviour, read
 * at engine init), otherwise once ENG_TEXHASH_FULL_EVERY frames have passed
 * since its last one. New entries start staggered by slot, so the full
 * hashes of a scene's textures spread over the frames instead of landing on
 * the same one. */
static int s_texhash_full_always;
static int eng_texture_full_rehash(u32 span, u32 last_full_frame)
{
    return s_texhash_full_always || span <= ENG_TEXHASH_SMALL ||
           (u32)(g.frames - last_full_frame) >= ENG_TEXHASH_FULL_EVERY;
}

static int eng_staging_reserve(u32 bytes)
{
    if (g.tex_staging_cap >= bytes) return 1;
    u8* n = (u8*)realloc(g.tex_staging, bytes);
    if (!n) return 0;
    g.tex_staging = n;
    g.tex_staging_cap = bytes;
    return 1;
}

/* Decode a guest texture out of guest memory and hand every face and level to
 * the backend. Returns the backend handle, or 0. */
/* Texture (re)uploads from guest memory; a movie re-uploads its planes every
 * frame, so this over the stats window is the movie's real frame rate. */
volatile unsigned long g_eng_tex_uploads, g_eng_tex_upload_bytes;
/* Texture quality (RACACIT_TEX_QUALITY: high = as the game ships, medium,
 * low; read at start): how many of a texture's top mip levels to leave out.
 * Only textures that carry a mip chain -- scenery, characters, effects, the
 * ones the game itself shows smaller with distance -- and only while the
 * level kept is at least 128 (medium) or 64 (low) texels on its short side.
 * The art is the game's own, read from its smaller levels, as the PS3 shows
 * it from further away. Medium is a quarter of the texture memory and upload
 * work, low a sixteenth.
 * NOT the HUD, text and menus: the game's font pages DO carry full mip chains
 * (font_header.dat in global_cached.psarc: 2048x2048 DXT1 with 10 levels,
 * 1024x512 with 9, 512x256 DXT5 with 8), so at low every HUD letter came from
 * a 512x512 copy of a 2048x2048 page -- the blurry HUD on the Thor (owner,
 * .44). Textures sampled by draws into the display buffers, where the game
 * draws its HUD and menus once the 3D frame is done, keep every level
 * (eng_tex_full: a cache entry of their own). RACACIT_TEX_QUALITY_HUD=0
 * gives them the scene's quality again. */
static int eng_tex_quality(void)
{
    static int q = -1;
    if (q < 0) {
        const char* e = getenv("RACACIT_TEX_QUALITY");
        q = e && (!strcmp(e, "low") || !strcmp(e, "0")) ? 2 : e && (!strcmp(e, "medium") || !strcmp(e, "1")) ? 1 : 0;
        if (q) fprintf(stderr, "[rsx engine] texture quality %s: mip-mapped textures from level %d (HUD and menus: every level)%c",
                       q == 2 ? "low" : "medium", q, 10);
    }
    return q;
}
static u32 eng_tex_skip_levels(u32 w, u32 h, u32 nlv)
{
    const int q = eng_tex_quality();
    if (!q || nlv < 2) return 0;
    const u32 floor_ = q == 2 ? 64u : 128u;
    u32 k = 0;
    while (k < (u32)q && k + 1u < nlv && (w >> (k + 1u)) >= floor_ && (h >> (k + 1u)) >= floor_) k++;
    return k;
}
/* A texture whose every channel the unit reads signed (TEXTURE_FILTER
 * [28:31] = 0xF) in a plain 8-bit format is kept in the cache as offset
 * binary, each byte XOR 0x80: the sampler then filters values in their
 * signed order and the shader's decode is linear (rsx_texmode, fp_texp .w
 * bit 5). Read as raw unorm and sign-extended after filtering, two texels
 * either side of zero (0x02 and 0xFE: +0.016 and -0.016) blend to 0x80,
 * -1.0 -- A Crack in Time's water normals came out as a field of
 * full-strength spikes wherever a wave slope crossed zero. The flag rides in
 * the cache key's remap word, bit 30 (the crossbar uses the low 16). */
#define ENG_REMAP_SIGNED_STORE (1u << 30)
static int eng_dyn_tex(void);
/* Only with the dynamic texture modes (the default): RSX_FP_DYNAMIC_TEX=0
 * bakes the modes into the programs, which do not decode signed channels. */
static int eng_signed_store_ok(const rsx_dsp_texture* t)
{
    const u32 base = t->format & 0x9Fu;
    return ((t->filter >> 28) & 0xFu) == 0xFu && (base == 0x85u || base == 0x8Bu) && !t->cubemap &&
           eng_dyn_tex();
}
static u32 s_tex_sstore;   /* units bound from the cache in that form (fp_texp .w bit 5) */

/* A 3D texture (FORMAT dimension 3) laid out linearly (format bit 0x20):
 * its slices follow one another in memory, pitch * height bytes each, so it
 * decodes as one 2D image `depth` slices tall and the program's rsx_tex3d
 * picks slices out of it (rsx_fp_tex3d_mask). Swizzled 3D textures
 * interleave their slices and are still read as their first slice. */
static int eng_tex3d_ok(const rsx_dsp_texture* t)
{
    return t->enabled && t->dimension == 3u && t->depth > 1u && t->depth <= 4095u && (t->format & 0x20u) &&
           !t->cubemap && t->width && t->height && eng_dyn_tex();
}
/* Unit u's bit of eng_tex3d_mask (and its first-sighting log line). */
static u32 eng_tex3d_bit(const rsx_dsp_texture* tp, u32 u)
{
    const rsx_dsp_texture t = *tp;
    if (t.enabled && t.dimension == 3u) {   /* each distinct one, a few times */
        static u32 seen[16]; static u32 ns;
        const u32 k = t.offset ^ (t.depth << 20) ^ (t.format << 8);
        u32 i = 0; while (i < ns && seen[i] != k) i++;
        if (i == ns && ns < 16u) { seen[ns++] = k;
            fprintf(stderr, "[rsx engine] 3D texture on unit %u: %u:0x%08X %ux%ux%u pitch %u fmt 0x%02X wrap %08X filter %08X border %08X -> %s%c",
                    u, t.location, t.offset, t.width, t.height, t.depth, t.pitch, t.format, t.wrap, t.filter, t.border_color,
                    eng_tex3d_ok(&t) ? "stacked slices" : "first slice only (swizzled or dynamic modes off)", 10); }
    }
    return eng_tex3d_ok(&t) ? 1u : 0u;
}
static u32 eng_tex3d_mask(void)
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES && u < 16u; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= eng_tex3d_bit(&t, u) << u;
    }
    return mask;
}

/* `depth`: slices of a 3D texture (1 otherwise); a volume goes up as one
 * through texture_create_3d where the backend has it (upstream), else as
 * before. `into`, when nonzero, is an existing 2D texture of exactly this key
 * to rewrite instead of creating one. */
static u32 eng_texture_upload(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                              u32 levels, u32 pitch, int cube, u32 remap, u32 depth, u32 into, int full)
{
    const int signed_store = (remap & ENG_REMAP_SIGNED_STORE) != 0;
    remap &= 0xFFFFu;
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 nlv = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!nlv || !lv[0].tl.face_bytes) return 0;
    /* A volume: every slice of every level decoded and uploaded on its own.
     * inFAMOUS 2's occlusion volumes read an 8x8x8 cone LUT; uploaded as its
     * first slice and sampled in 2D it darkened whole boxes round every prop.
     * A DXT volume too: a retail title's explosion smoke is a 256x256x16 DXT5
     * animation, and its first 64 KB read as one 2D image (four slices'
     * blocks interleaved) drew dark squares where the smoke was. */
    if (!into && depth > 1 && !cube && g.be->texture_create_3d && g.be->texture_upload_3d &&
        (lv[0].tl.compressed || lv[0].tl.bytes_per_texel)) {
        const u32 span = eng_texture_span_3d(fmt, w, h, depth, levels, pitch);
        const u8* src = eng_guest_linear(location, offset, span);
        if (!src) return 0;
        const u32 handle = g.be->texture_create_3d(g.be->user, eng_texfmt(lv[0].tl.fmt),
                                                   w, h, depth, nlv, remap, fmt);
        if (!handle) return 0;
        const u8* level_src = src;
        u32 d = depth;
        for (u32 m = 0; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            const int vtc = tl->compressed && !(lv[m].w & (lv[m].w - 1u)) &&
                            !(lv[m].h & (lv[m].h - 1u));
            const u32 lin_bytes = tl->swizzled ? tl->row_bytes * tl->rows : 0u;
            if (!eng_staging_reserve(tl->dst_row_bytes * tl->rows + lin_bytes)) {
                g.be->texture_release(g.be->user, handle);
                return 0;
            }
            for (u32 z = 0; z < d; z++) {
                if (vtc) {
                    /* Block rows go up as they are (rsx_texture_decode only copies them). */
                    eng_unvtc_3d_slice(g.tex_staging, level_src, tl->face_bytes / tl->block_bytes, d, z,
                                       tl->block_bytes);
                } else if (tl->swizzled) {
                    u8* lin = g.tex_staging + tl->dst_row_bytes * tl->rows;
                    eng_deswizzle_3d_slice(lin, level_src, lv[m].w, lv[m].h, d, z, tl->bytes_per_texel);
                    rsx_tex_layout ltl = *tl; ltl.swizzled = 0;
                    rsx_texture_decode(g.tex_staging, tl->dst_row_bytes, lin, lv[m].w, lv[m].h,
                                       &ltl, rsx_texture_argb_is_rgba());
                } else {
                    rsx_texture_decode(g.tex_staging, tl->dst_row_bytes,
                                       level_src + (size_t)z * tl->face_bytes, lv[m].w, lv[m].h,
                                       tl, rsx_texture_argb_is_rgba());
                }
                g.be->texture_upload_3d(g.be->user, handle, z, m, lv[m].w, lv[m].h,
                                        g.tex_staging, tl->dst_row_bytes);
            }
            level_src += (size_t)tl->face_bytes * d;
            if (d > 1) d >>= 1;
        }
        return handle;
    }
    const u32 faces = cube ? 6u : 1u;
    const u32 face_stride = cube
        ? rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) : 0u;
    const u32 span = eng_texture_span(fmt, w, h, levels, pitch, cube);
    const u8* src = eng_guest_linear(location, offset, span);
    if (!src) return 0;
    g_eng_tex_uploads++; g_eng_tex_upload_bytes += span;
    /* ENG_TEXDBG_OFF=<hex>: the first 64 bytes of every upload from that offset. */
    { static long s_off = -2; static int n = 0;
      if (s_off == -2) { const char* e = getenv("ENG_TEXDBG_OFF"); s_off = e ? (long)strtoul(e, 0, 16) : -1; }
      if (s_off >= 0 && offset == (u32)s_off && n < 24) { n++;
          fprintf(stderr, "[eng-tex] upload loc %u off 0x%08X fmt 0x%02X %ux%u:", location, offset, fmt, w, h);
          for (u32 i = 0; i < 64 && i < span; i++) fprintf(stderr, "%s%02X", (i & 3) ? "" : " ", src[i]);
          fprintf(stderr, "\n"); } }
    { static int dbg = -1; if (dbg < 0) dbg = getenv("ENG_TEXDBG") ? 1 : 0;
      static int n = 0;
      if (dbg && n < 40 && w >= 640) { n++;
          u32 p = pitch ? pitch : w;
          fprintf(stderr, "[eng-tex] loc %u off 0x%08X fmt 0x%02X %ux%u pitch %u span %u nlv %u rows:",
                  location, offset, fmt, w, h, pitch, span, nlv);
          for (u32 y = 0; y < h; y += h / 8 ? h / 8 : 1) {
              u32 sum = 0; for (u32 x = 0; x < w && x < p; x++) sum += src[(size_t)y * p + x];
              fprintf(stderr, " %u:%u", y, sum / (w < p ? w : p));
          }
          fprintf(stderr, " | tl rows %u row_bytes %u face_bytes %u\n", lv[0].tl.rows, lv[0].tl.dst_row_bytes, lv[0].tl.face_bytes);
      } }

    /* `into`: the guest rewrote a cached texture -- the same image takes the
     * new bytes. A fresh image and allocation per refresh was ~8 kernel
     * round trips a frame in Zolar Forest (its animated textures). */
    const u32 skip = full ? 0u : eng_tex_skip_levels(w, h, nlv);   /* texture quality */
    const u32 handle = into ? into
                            : g.be->texture_create(g.be->user, eng_texfmt(lv[0].tl.fmt),
                                                   lv[skip].w, lv[skip].h, nlv - skip, faces, remap, fmt);
    if (!handle) return 0;

    for (u32 f = 0; f < faces; f++) {
        const u8* face = src + (size_t)f * face_stride;
        for (u32 m = skip; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            if (!eng_staging_reserve(tl->dst_row_bytes * tl->rows)) {
                if (!into) g.be->texture_release(g.be->user, handle);
                return 0;
            }
            rsx_texture_decode(g.tex_staging, tl->dst_row_bytes,
                               face + lv[m].offset, lv[m].w, lv[m].h, tl,
                               rsx_texture_argb_is_rgba());
            if (signed_store) {
                u8* b = (u8*)g.tex_staging;
                const size_t n = (size_t)tl->dst_row_bytes * tl->rows;
                for (size_t i = 0; i < n; i++) b[i] ^= 0x80u;
            }
            g.be->texture_upload(g.be->user, handle, f, m - skip, lv[m].w, lv[m].h,
                                 g.tex_staging, tl->dst_row_bytes, tl->rows);
        }
    }
    return handle;
}

/* The cache slot for a texture unit's bytes, keyed on where they are and what
 * the registers say they are. An already-cached entry is re-hashed at most
 * once per presented frame and re-decoded when the guest changed it, which is
 * what makes an animated UI or a video texture update at all. A miss with the
 * cache full evicts the least recently used entry rather than returning
 * nothing: returning white "made the recovered orphanage render as flat
 * green/black geometry" (rsx_live_draw.c:2326-2334). */
static u64 s_tex_evicts;
static u32 eng_tex_index_hash(const u32 id[8])
{
    return (u32)eng_hash_bytes(id, 32, 0x7469ull) & (ENG_TEX_INDEX - 1u);
}
static void eng_tex_index_insert(u32 index)
{
    for (u32 hi = eng_tex_index_hash((const u32*)&g.textures[index]);; hi = (hi + 1u) & (ENG_TEX_INDEX - 1u))
        if (!g.tex_index[hi]) { g.tex_index[hi] = (u16)(index + 1u); return; }
}
/* Evicted textures' identities (a direct-mapped table of their full hashes),
 * so one decoded again after its eviction is counted in the [rsx mem] line:
 * whether the cache's caps cost re-decodes, or only drop the dead. */
static u32 s_tex_gone[8192];
static unsigned long long s_tex_remade;
static u32 eng_tex_id_hash(const u32 id[8])
{
    const u32 h = (u32)eng_hash_bytes(id, 32, 0x676F6E65ull);
    return h ? h : 1u;
}
static void eng_tex_gone(const eng_texture* e)
{
    const u32 h = eng_tex_id_hash((const u32*)e);
    s_tex_gone[h & 8191u] = h;
}
static void eng_tex_index_rebuild(void)
{
    memset(g.tex_index, 0, sizeof g.tex_index);
    for (u32 i = 0; i < g.n_textures; i++) eng_tex_index_insert(i);
}

/* RSX_ENG_VERIFY=<bits>: check the caches' shortcuts against ground truth
 * and log every disagreement. 1 textures the write watch called unchanged,
 * 2 cached geometry the write watch called unchanged, 4 vertex blocks (each
 * reuse against a fresh conversion), 8 texture units a program samples that
 * end up with nothing bound. A mismatch is also repaired (converted again). */
static int eng_verify(int bit)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("RSX_ENG_VERIFY"); v = e ? (int)strtol(e, 0, 0) : 0; }
    return (v & bit) != 0;
}
static int eng_verify_say(const char* what)   /* rate limit: first 40 of each kind, then every 500th */
{
    static unsigned long long n[4];
    const int k = what[0] == 't' ? 0 : what[0] == 'g' ? 1 : what[0] == 'v' ? 2 : 3;
    const unsigned long long c = ++n[k];
    return c <= 40 || c % 500 == 0;
}

/* The identity's last word: bit 0 a cube map, bit 1 every mip level kept
 * (eng_tex_full), so a HUD texture is not the scene's reduced copy. */
static u32 eng_tex_id_kind(int cube, int full) { return (u32)(cube != 0) | (full ? 2u : 0u); }
static u32 eng_texture_slot_core(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                                 u32 levels, u32 pitch, int cube, u32 remap, u32 depth, int full)
{
    /* RACiT: a volume only where the backend takes one (upstream's
     * texture_create_3d); otherwise depth 1 and the stacked-slices path
     * (eng_tex3d_ok) as before. The cache identity does not hold `depth`. */
    if (!depth || !(g.be->texture_create_3d && g.be->texture_upload_3d)) depth = 1;
#define ENG_TEX_SPAN() (depth > 1 ? eng_texture_span_3d(fmt, w, h, depth, levels, pitch) \
                                  : eng_texture_span(fmt, w, h, levels, pitch, cube))
    if (!w || !h || w > ENG_MAX_TEX_DIM || h > s_eng_max_h) return 0;

    s_tex_lookups++;
    /* Identity is the first eight fields of eng_texture, in order. A linear
     * walk of the table here was ~280 compares per lookup, six lookups a draw:
     * most of the texture stage. */
    const u32 id[8] = { location, offset, fmt, w, h, pitch, remap, eng_tex_id_kind(cube, full) };
    for (u32 hi = eng_tex_index_hash(id);; hi = (hi + 1u) & (ENG_TEX_INDEX - 1u)) {
        const u32 slot = g.tex_index[hi];
        if (!slot) break;
        eng_texture* e = &g.textures[slot - 1u];
        s_tex_probe++;
        if (memcmp(e, id, sizeof id) != 0)
            continue;
        /* No image behind it (its create failed -- out of video memory, the
         * backend's object table full; the backend thread can only say so
         * later): drop it and make it again below. Kept, every draw with it
         * sampled the magenta "nothing bound" texture until the entry was
         * evicted -- for a texture in view all the time, until a restart. */
        if (e->handle && g.be->texture_failed && g.be->texture_failed(g.be->user, e->handle)) {
            g.be->texture_release(g.be->user, e->handle);
            e->handle = 0; e->content_hash = 0;
            if (e->fails < 6u) e->fails++;
            g.bind_epoch++;
            static u32 logs;
            if (logs < 32) { logs++;
                fprintf(stderr, "[rsx engine] texture %u:0x%08X %ux%u fmt 0x%02X has no image (out of video memory?): made again%c",
                        location, offset, w, h, fmt, 10); }
        }
        /* A create that failed is tried again: after 30 frames, twice as long
         * after each further failure (one the backend can never make -- a
         * format it lacks -- settles at every half a minute), at most 4 a
         * frame in all (a failed allocation waits for the GPU). It used to
         * stay failed, the unit unbound, for the entry's life. */
        if (!e->handle) {
            static u32 s_retry_frame, s_retries;
            if (s_retry_frame != g.frames) { s_retry_frame = g.frames; s_retries = 0; }
            if (s_retries < 4u && g.frames - e->last_hash_frame >= (30u << e->fails)) {
                s_retries++;
                e->last_hash_frame = g.frames;
                const u32 span = ENG_TEX_SPAN();
                int readable = 0;
                const u32 ww_now = rsx_ww_on() ? rsx_ww_epoch() : 0u;
                const u64 hash = span ? eng_texture_content_hash(location, offset, span, &readable) : 0;
                const u32 fresh = span ? eng_texture_upload(location, offset, fmt, w, h, levels, pitch, cube, remap, depth, 0, full) : 0;
                if (!fresh && e->fails < 6u) e->fails++;
                if (fresh) {
                    e->handle = fresh; e->levels = levels; e->span = span; e->content_hash = hash;
                    e->ww_epoch = readable ? ww_now : 0u;
                    g.bind_epoch++;
                }
            }
        }
        if (e->handle && e->last_hash_frame != g.frames) {
            /* The span is the entry's own unless the mip count changed: the
             * whole mip-chain layout per lookup was ~8% of the RSX thread. */
            const u32 span = (e->levels == levels && e->span)
                ? e->span : ENG_TEX_SPAN();
            if (!span) return 0;
            /* Nothing in its pages written since it was last checked: the
             * same bytes, no hash (rsx_writewatch.h). */
            if (e->ww_epoch && e->levels == levels) {
                const u8* src = eng_guest_ptr(NULL, location, offset, span);
                if (src && !rsx_ww_written_since(src, span, e->ww_epoch)) {
                    int stale = 0;
                    /* Spot check (default on): about one write-watch skip in
                     * 512, at most 32 a frame, is hashed anyway -- a change
                     * the watch missed shows up as [verify] and is re-decoded
                     * here instead of staying wrong for the rest of the
                     * session. RSX_ENG_VERIFY=1 checks every skip. */
                    static u32 s_spot, s_spot_frame, s_spot_n;
                    if (s_spot_frame != g.frames) { s_spot_frame = g.frames; s_spot_n = 0; }
                    const int spot = ((++s_spot & 511u) == 0) && s_spot_n < 32u;
                    if (spot) s_spot_n++;
                    if (eng_verify(1) || spot) {
                        int rd = 0;
                        const u64 h2 = eng_texture_content_hash(location, offset, span, &rd);
                        if (rd && h2 != e->content_hash) {
                            stale = 1;
                            if (eng_verify_say("tex"))
                                fprintf(stderr, "[verify] texture %u:0x%08X %ux%u fmt 0x%02X span %u changed with no write seen (frame %u, epoch %u)%c",
                                        location, offset, w, h, fmt, span, g.frames, e->ww_epoch, 10);
                        }
                    }
                    if (!stale) {
                        e->last_hash_frame = g.frames;
                        s_tex_ww_skips++;
                        e->last_use_serial = ++g.texture_use_serial; e->last_use_frame = g.frames;
                        return e->handle;
                    }
                }
            }
            int readable = 0;
            const u32 ww_now = rsx_ww_on() ? rsx_ww_epoch() : 0u;
            const u64 hash = eng_texture_content_hash(location, offset, span,
                                                      &readable);
            e->last_hash_frame = g.frames;
            if (readable) e->ww_epoch = ww_now;
            if (readable && hash != e->content_hash) {
                const u64 t0 = eng_hf_tsc();
                const u32 into = (depth <= 1 && e->levels == levels) ? e->handle : 0u;
                const u32 fresh = eng_texture_upload(location, offset, fmt, w, h,
                                                     levels, pitch, cube, remap, depth, into, full);
                { const u64 dc_ = eng_hf_tsc() - t0; s_tex_up_cyc += dc_; s_hf.tex_cyc += dc_; } s_tex_ups++; s_hf.tex_ups++;
                if (fresh) {
                    if (fresh != e->handle) g.be->texture_release(g.be->user, e->handle);
                    if (fresh != e->handle) g.bind_epoch++;
                    e->handle = fresh;
                    e->levels = levels;
                    e->span = span;
                    e->content_hash = hash;
                }
                if (fresh) e->content_hash = hash;
            }
        }
        e->last_use_serial = ++g.texture_use_serial; e->last_use_frame = g.frames;
        return e->handle;
    }

    const u32 span = ENG_TEX_SPAN();
    if (!span) return 0;
    u32 index;
    u32 evicted = 0;
    /* RSX_ENG_TEX_CAP=<n>: a smaller texture cache (testing the eviction path). */
    static u32 s_cap = 0;
    if (!s_cap) { const char* c_ = getenv("RSX_ENG_TEX_CAP"); s_cap = c_ ? (u32)atoi(c_) : 0;
                  if (!s_cap || s_cap > ENG_MAX_TEXTURES) s_cap = ENG_MAX_TEXTURES; }
    if (g.n_textures < s_cap) {
        index = g.n_textures++;
    } else {
        /* The least recently used one that no draw of this frame has bound:
         * one this frame used may sit in a draw still being put together (a
         * unit bound before the one being resolved now). */
        index = ENG_INVALID;
        for (u32 i = 0; i < g.n_textures; i++)
            if (g.textures[i].last_use_frame != g.frames &&
                (index == ENG_INVALID || g.textures[i].last_use_serial < g.textures[index].last_use_serial))
                index = i;
        if (index == ENG_INVALID) return 0;         /* everything is in use: leave the unit unbound */
        evicted = g.textures[index].handle;
        eng_tex_gone(&g.textures[index]);
        s_tex_evicts++;
    }
    { const u32 h = eng_tex_id_hash(id);
      if (s_tex_gone[h & 8191u] == h) { s_tex_gone[h & 8191u] = 0; s_tex_remade++; } }

    eng_texture e;
    memset(&e, 0, sizeof(e));
    e.location = location; e.offset = offset; e.format = fmt;
    e.width = w; e.height = h; e.pitch = pitch;
    e.remap = remap; e.cubemap = eng_tex_id_kind(cube, full); e.depth = depth; e.levels = levels;
    e.last_hash_frame = g.frames;
    e.last_use_serial = ++g.texture_use_serial; e.last_use_frame = g.frames;
    { int readable = 0;
      const u32 ww_now = rsx_ww_on() ? rsx_ww_epoch() : 0u;
      e.content_hash = eng_texture_content_hash(location, offset, span, &readable);
      if (readable) e.ww_epoch = ww_now; }
    { const u64 t0 = eng_hf_tsc();
      e.handle = eng_texture_upload(location, offset, fmt, w, h, levels, pitch,
                                    cube, remap, depth, 0, full);
      e.levels = levels;
      e.span = span;
      { const u64 dc_ = eng_hf_tsc() - t0; s_tex_up_cyc += dc_; s_hf.tex_cyc += dc_; } s_tex_ups++; s_hf.tex_ups++; }
    if (e.handle && evicted) g.be->texture_release(g.be->user, evicted);
    if (e.handle || !evicted) {
        g.textures[index] = e;
        if (evicted) { eng_tex_index_rebuild(); g.bind_epoch++; }   /* an identity left: rare */
        else eng_tex_index_insert(index);
    }
    return e.handle;
#undef ENG_TEX_SPAN
}

/* ---- surfaces read through guest memory --------------------------------- */

/* A texture may name a surface's bytes in a format the surface was not
 * rendered in: a deferred renderer reads its D24S8 depth buffer as A8R8G8B8
 * to rebuild positions, samples its Z16 shadow map as DEPTH16, and reads back
 * as X32_FLOAT a float it packed into an RGBA8 target. On RSX that is only
 * memory. Here the surface is stored into guest memory in its own layout --
 * the bytes RSX would have left there -- and the texture is then decoded from
 * guest memory like any other, so every format the decoder knows reads them
 * the way RSX would. A surface is stored at most once per write to it. */

/* Re-hash, on their next use rather than next frame, the cached textures that
 * start inside [offset, offset + bytes): their bytes changed within this one. */
static void eng_textures_touch(u32 location, u32 offset, u32 bytes)
{
    for (u32 i = 0; i < g.n_textures; i++) {
        eng_texture* e = &g.textures[i];
        if (e->location == location && e->offset >= offset && e->offset - offset < bytes) {
            e->last_hash_frame = g.frames - 1u;
            e->last_full_frame = g.frames - ENG_TEXHASH_FULL_EVERY;   /* hash it all */
            e->rewritten = 1;
        }
    }
}

/* Formats that read an RGBA8 surface's 32-bit pixels as something else: the
 * host image cannot be sampled as them, the guest bytes can. */
static int eng_format_reinterprets_rgba8(u32 base_fmt)
{
    switch (base_fmt) {
    case RSX_TEX_FMT_DEPTH24_D8:
    case 0x91u:     /* DEPTH24_D8_FLOAT */
    case 0x92u:     /* DEPTH16          */
    case 0x93u:     /* DEPTH16_FLOAT    */
    case 0x95u:     /* Y16_X16          */
    case 0x9Cu:     /* X32_FLOAT        */
    case 0x9Fu:     /* Y16_X16_FLOAT    */
        return 1;
    default:
        return 0;
    }
}

/* Store a colour surface into guest memory, A,R,G,B per pixel at its own
 * pitch. Returns 0 when it cannot, and the caller samples as before. */
static int eng_surface_to_guest(u32 slot)
{
    eng_surface* s = &g.surfaces[slot];
    if (!s->guest_dirty) return 1;
    if (s->fmt != RSX_BE_FMT_R8G8B8A8 || s->pitch < s->w * 4u || !g.be->readback)
        return 0;
    rsx_draw_engine_guest_read(s->location, s->offset, s->pitch, s->w, s->h);
    s->guest_dirty = 0;
    eng_textures_touch(s->location, s->offset, s->pitch * s->h);
    return 1;
}

static float* s_depth_rows;
static u32 s_depth_cap;

/* One row of depth values, clamped to [0, 1] (NaN to 0), quantized and stored
 * big-endian: Z16 as 16 bits, Z24S8 as 24 bits of depth and a zero stencil
 * byte. The format test is hoisted out of the pixel loops and the clamps are
 * selects, so both loops vectorize; a large depth target can be read back
 * several times a frame. */
static void eng_depth_row_to_guest(u8* dst, const float* src, u32 w, u32 bpp)
{
    if (bpp == 2u) {
        for (u32 c = 0; c < w; c++) {
            float d = src[c];
            d = d > 0.0f ? d : 0.0f;
            d = d < 1.0f ? d : 1.0f;
            /* Exactly round(d * 0xFFFF), as depth_as_color takes it: in
             * float the product rounds first and a value within 0.002 of a
             * half could go the other way. */
            const u32 v = (u32)((double)d * 65535.0 + 0.5);
            dst[2u * c] = (u8)(v >> 8); dst[2u * c + 1u] = (u8)v;
        }
        return;
    }
    for (u32 c = 0; c < w; c++) {
        float d = src[c];
        d = d > 0.0f ? d : 0.0f;
        d = d < 1.0f ? d : 1.0f;
        /* Float32 rounding at this magnitude can turn depth 1 into
         * 0x1000000. Quantize in double before storing the 24-bit value. */
        const u32 v = (u32)((double)d * 16777215.0 + 0.5);
        dst[4u * c] = (u8)(v >> 16); dst[4u * c + 1u] = (u8)(v >> 8);
        dst[4u * c + 2u] = (u8)v; dst[4u * c + 3u] = 0;
    }
}

/* Store a depth target into guest memory as its zeta format lays it out:
 * Z16 as one big-endian 16-bit value, Z24S8 as a big-endian word with the
 * depth in the top 24 bits. The stencil byte is written as 0: the host depth
 * target keeps no stencil to copy. Returns 0 when it cannot. */
static int eng_zdepth_to_guest(u32 slot)
{
    eng_zdepth* z = &g.zdepths[slot];
    if (!z->guest_dirty) return 1;
    if (!g.be->depth_readback || !z->handle) return 0;
    const u32 bpp = (z->zfmt == 1u) ? 2u : 4u;      /* SURFACE_FORMAT Z16 = 1 */
    const u32 w = z->used_w < z->w ? z->used_w : z->w;
    const u32 h = z->used_h < z->h ? z->used_h : z->h;
    if (!w || !h || z->pitch < w * bpp) return 0;
    if (s_depth_cap < w * h) {
        float* n = (float*)realloc(s_depth_rows, (size_t)w * h * sizeof(float));
        if (!n) return 0;
        s_depth_rows = n;
        s_depth_cap = w * h;
    }
    g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
    if (g.be->depth_readback(g.be->user, z->handle, 0, 0, w, h, s_depth_rows,
                             w * (u32)sizeof(float)) != 0)
        return 0;
    /* Rows of a zeta in tiled main memory are built here and stored through the tiling. */
    const int tiled = eng_tiled(z->location, z->offset, z->pitch * h);
    static u8* tile_row;
    static u32 tile_row_cap;
    if (tiled && tile_row_cap < w * bpp) {
        u8* n = (u8*)realloc(tile_row, w * bpp);
        if (!n) return 0;
        tile_row = n;
        tile_row_cap = w * bpp;
    }
    for (u32 r = 0; r < h; r++) {
        u8* const row = tiled ? tile_row
                              : (u8*)eng_guest_ptr(NULL, z->location, z->offset + r * z->pitch, w * bpp);
        if (!row) return 0;
        eng_depth_row_to_guest(row, s_depth_rows + (size_t)r * w, w, bpp);
        if (tiled) rsx_tiled_write(&s_eng_mem, z->location, z->offset + r * z->pitch, row, w * bpp);
    }
    z->guest_dirty = 0;
    eng_textures_touch(z->location, z->offset, z->pitch * h);
    if (eng_coherence_log())
        fprintf(stderr, "[rsx engine] depth 0x%08X (%s, pitch %u) %ux%u stored to guest memory\n",
                z->offset, bpp == 2u ? "Z16" : "Z24S8", z->pitch, w, h);
    return 1;
}

/* A depth write or clear through the current zeta, recorded with what the
 * guest-memory copy needs to lay it out. */
static void eng_zdepth_wrote(u32 slot, const rsx_dsp_surface* sf)
{
    eng_zdepth* z = &g.zdepths[slot];
    z->depth_serial = ++g.write_serial;
    z->guest_dirty = 1;
    z->zfmt = sf->depth_format;
    z->pitch = sf->zeta_pitch;
    z->used_w = sf->clip_w ? sf->clip_w : g.width;
    z->used_h = sf->clip_h ? sf->clip_h : g.height;
}

static void eng_surfaces_wrote(const u32* targets, u32 n_targets)
{
    const u64 serial = ++g.write_serial;
    for (u32 i = 0; i < n_targets; i++) {
        g.surfaces[targets[i]].color_serial = serial;
        g.surfaces[targets[i]].guest_dirty = 1;
    }
}

/* ---- parked-VRAM watch ---------------------------------------------------
 * Before a vendor's preview movie, the pause menu and the like, A Crack in
 * Time copies 7.25 MB of RSX local memory (0x0E98FF80..) to main memory with
 * NV0039, and nothing copies it back through NV0039; afterwards level
 * textures can turn into striped noise and stay that way (HANDOFF, open
 * blocker). From every NV0039 copy of >= 1 MB, for RSX_PARK_FLIPS flips
 * (default 1800) this logs "[park]" lines:
 *  - at the copy: each colour target, depth buffer and cached texture
 *    overlapping the source, and whether the copy got its pixels (the copy
 *    reads back only drawn RGBA8 colour; anything else only the GPU has is
 *    copied as whatever guest memory held);
 *  - every 4th flip, when it changed: how many 64 KB chunks of the source
 *    equal the copy -- the source being overwritten, and being restored;
 *  - every texture bound from either range: new, re-decoded or cached; a
 *    cached one is re-hashed every 32 flips and logged STALE when guest
 *    memory no longer matches what was decoded (a write the watch missed);
 *  - other NV0039 copies touching either range;
 *  - (cellGcmSys) methods on subchannels 1-7 and SPU PUTs into the ranges.
 * Only runs inside a window, so it is on by default: the owner's own log
 * then carries the evidence. RSX_PARK_WATCH=0 = off. */
#define ENG_PARK_HITS 128
static struct {
    u32 flips_left;                 /* 0 = not watching */
    u32 src_loc, src_off, dst_loc, dst_off, bytes;
    u32 flip;                       /* flips since the copy */
    u32 eq_chunks;
    int compared;
    u32 n_hits;
    u32 hit_loc[ENG_PARK_HITS], hit_off[ENG_PARK_HITS], hit_check[ENG_PARK_HITS];
    u8  hit_redecodes[ENG_PARK_HITS], hit_stale[ENG_PARK_HITS];
    u32 tex_lines, cmp_lines, copy_lines, stale;
    u32 parks;
} s_park;

static int eng_park_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RSX_PARK_WATCH"); on = !(e && *e == '0'); }
    return on;
}

/* 1 when [off, off + n) at `loc` overlaps the parked source, 2 the copy, 0 neither. */
static int eng_park_range(u32 loc, u32 off, u32 n)
{
    if (!s_park.flips_left) return 0;
    const u64 lo = off, hi = (u64)off + n;
    if (loc == s_park.src_loc && lo < (u64)s_park.src_off + s_park.bytes && hi > s_park.src_off) return 1;
    if (loc == s_park.dst_loc && lo < (u64)s_park.dst_off + s_park.bytes && hi > s_park.dst_off) return 2;
    return 0;
}

/* What a copy out of [off, off + bytes) at `loc` gets from what overlaps it. */
static void eng_park_audit(u32 loc, u32 off, u32 bytes)
{
    const u64 lo = off, hi = (u64)off + bytes;
    u32 lines = 0, nsurf = 0, nstale = 0, nz = 0, nzw = 0, ntex = 0, ntex_recent = 0;
    u64 texb = 0;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* s = &g.surfaces[i];
        if (!s->handle || s->location != loc) continue;
        const int swz = s->raster == 2;
        const u32 pitch = swz ? s->w * 4u : (s->pitch ? s->pitch : s->w * 4u);
        const u64 so = s->offset, se = so + (u64)pitch * s->h;
        if (so >= hi || se <= lo) continue;
        nsurf++;
        const char* st =
            !s->color_written ? "never drawn" :
            s->synced_serial == s->last_write ? "guest memory already has its pixels" :
            !g.be->readback ? "NOT read back (no readback): the copy gets stale bytes" :
            s->fmt != RSX_BE_FMT_R8G8B8A8 ? "NOT read back (not RGBA8): the copy gets stale bytes" :
            !s->rsx_fmt ? "NOT read back (surface format unknown): the copy gets stale bytes" :
            (swz && ((s->w & (s->w - 1u)) || (s->h & (s->h - 1u)))) ? "NOT read back (swizzled, not a power of two): the copy gets stale bytes" :
            pitch < s->w * 4u ? "NOT read back (pitch below width): the copy gets stale bytes" :
            "read back for the copy";
        if (st[0] == 'N') nstale++;
        if (lines++ < 40)
            fprintf(stderr, "[park]   target %u:0x%08X %ux%u fmt %u rsx_fmt 0x%X %s pitch %u (+0x%llX): %s%c",
                    s->location, s->offset, s->w, s->h, (unsigned)s->fmt, s->rsx_fmt, swz ? "swizzled" : "linear",
                    pitch, (unsigned long long)(so > lo ? so - lo : 0), st, 10);
    }
    for (u32 i = 0; i < g.n_zdepths; i++) {
        const eng_zdepth* z = &g.zdepths[i];
        if (!z->handle || z->location != loc) continue;
        const u64 zo = z->offset, ze = zo + (u64)z->w * z->h * 4u;
        if (zo >= hi || ze <= lo) continue;
        nz++; if (z->had_write) nzw++;
        if (lines++ < 40)
            fprintf(stderr, "[park]   depth %u:0x%08X %ux%u (+0x%llX)%s%s: %s%c", z->location, z->offset, z->w, z->h,
                    (unsigned long long)(zo > lo ? zo - lo : 0), z->cleared ? " cleared" : "", z->snapshot ? " snapshot" : "",
                    z->had_write ? "written on the GPU only, NOT read back: the copy gets stale bytes" : "never written", 10);
    }
    for (u32 i = 0; i < g.n_textures; i++) {
        const eng_texture* t = &g.textures[i];
        if (!t->handle || t->location != loc) continue;
        const u64 to = t->offset, te = to + (t->span ? t->span : 1u);
        if (to >= hi || te <= lo) continue;
        ntex++; texb += t->span;
        if (g.frames - t->last_use_frame < 60u) ntex_recent++;
    }
    fprintf(stderr, "[park] source %u:0x%08X+0x%X: %u colour targets (%u NOT read back), %u depth buffers (%u written on the GPU), %u cached textures (%.1f MB, %u used in the last 60 frames)%s%c",
            loc, off, bytes, nsurf, nstale, nz, nzw, ntex, texb / 1048576.0, ntex_recent,
            lines > 40 ? "; target/depth list cut at 40" : "", 10);
}

/* NV0039 is about to copy `bytes` from (src_loc, src_off) to (dst_loc,
 * dst_off); called before the read-back of the source. */
void rsx_draw_engine_park_note(u32 src_loc, u32 src_off, u32 dst_loc, u32 dst_off, u32 bytes)
{
    if (!g.ready || !eng_park_on() || !bytes) return;
    /* libgcm splits one transfer into lines of at most 0x3FFFFF bytes: the
     * next piece continues the park. */
    if (s_park.flips_left && s_park.flip <= 2u && src_loc == s_park.src_loc && dst_loc == s_park.dst_loc &&
        src_off == s_park.src_off + s_park.bytes && dst_off == s_park.dst_off + s_park.bytes) {
        eng_park_audit(src_loc, src_off, bytes);
        s_park.bytes += bytes;
        return;
    }
    if (bytes < (1u << 20)) {
        const int a = eng_park_range(src_loc, src_off, bytes), b = eng_park_range(dst_loc, dst_off, bytes);
        if ((a || b) && s_park.copy_lines < 64) { s_park.copy_lines++;
            fprintf(stderr, "[park] flip %u: NV0039 %u:0x%08X -> %u:0x%08X, %u bytes: %s%s%s%c", s_park.flip,
                    src_loc, src_off, dst_loc, dst_off, bytes,
                    a ? (a == 1 ? "reads the parked source" : "reads the copy") : "", a && b ? ", " : "",
                    b ? (b == 1 ? "writes into the parked source" : "writes into the copy") : "", 10); }
        return;
    }
    static u32 s_flips = 0;
    if (!s_flips) { const char* e = getenv("RSX_PARK_FLIPS"); s_flips = e ? (u32)atoi(e) : 0; if (!s_flips) s_flips = 1800u; }
    const u32 parks = s_park.parks + 1u;
    if (s_park.flips_left)
        fprintf(stderr, "[park] new park replaces the watch of park %u at flip %u%c", s_park.parks, s_park.flip, 10);
    memset(&s_park, 0, sizeof s_park);
    s_park.parks = parks;
    if (parks > 32u) return;                  /* enough evidence for one log */
    fprintf(stderr, "[park] park %u (frame %u): NV0039 %u:0x%08X -> %u:0x%08X, %u bytes; watching %u flips%c",
            parks, g.frames, src_loc, src_off, dst_loc, dst_off, bytes, s_flips, 10);
    eng_park_audit(src_loc, src_off, bytes);
    s_park.flips_left = s_flips;
    s_park.src_loc = src_loc; s_park.src_off = src_off;
    s_park.dst_loc = dst_loc; s_park.dst_off = dst_off;
    s_park.bytes = bytes;
}

/* The park being watched (1, 2, ...), or 0. */
u32 rsx_draw_engine_park_id(void) { return s_park.flips_left ? s_park.parks : 0u; }

/* Once per guest flip. */
static void eng_park_flip(void)
{
    if (!s_park.flips_left) return;
    s_park.flip++;
    if (--s_park.flips_left == 0) {
        fprintf(stderr, "[park] park %u watch ended after %u flips: %u textures bound from the ranges, %u stale cache hits%c",
                s_park.parks, s_park.flip, s_park.n_hits, s_park.stale, 10);
        return;
    }
    if (s_park.flip & 3u) return;
    const u8* a = eng_guest_ptr(NULL, s_park.src_loc, s_park.src_off, s_park.bytes);
    const u8* b = eng_guest_ptr(NULL, s_park.dst_loc, s_park.dst_off, s_park.bytes);
    if (!a || !b) return;
    u32 eq = 0, n = 0, d0 = 0xFFFFFFFFu, d1 = 0;
    for (u32 o = 0; o < s_park.bytes; o += 65536u, n++) {
        const u32 len = s_park.bytes - o < 65536u ? s_park.bytes - o : 65536u;
        if (!memcmp(a + o, b + o, len)) eq++;
        else { if (d0 == 0xFFFFFFFFu) d0 = o; d1 = o + len; }
    }
    if (s_park.compared && eq == s_park.eq_chunks) return;
    if (s_park.cmp_lines++ < 64) {
        if (eq == n) fprintf(stderr, "[park] flip %u: the parked source equals the copy again (all %u chunks)%c", s_park.flip, n, 10);
        else fprintf(stderr, "[park] flip %u: %u of %u 64 KB chunks of the parked source equal the copy; differing +0x%X..+0x%X%c",
                     s_park.flip, eq, n, d0, d1, 10);
    }
    s_park.compared = 1; s_park.eq_chunks = eq;
}

static u32 eng_tex_find(const u32 id[8])        /* textures[] + 1, or 0 */
{
    for (u32 hi = eng_tex_index_hash(id);; hi = (hi + 1u) & (ENG_TEX_INDEX - 1u)) {
        const u32 slot = g.tex_index[hi];
        if (!slot) return 0;
        if (!memcmp(&g.textures[slot - 1u], id, 8u * sizeof(u32))) return slot;
    }
}

/* eng_texture_slot_core, plus the park watch's report for a texture in a
 * watched range. */
static u32 eng_texture_slot(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                            u32 levels, u32 pitch, int cube, u32 remap, u32 depth, int full)
{
    const int pr = s_park.flips_left ? eng_park_range(location, offset, w * h * 4u) : 0;
    if (!pr) return eng_texture_slot_core(location, offset, fmt, w, h, levels, pitch, cube, remap, depth, full);
    const u32 id[8] = { location, offset, fmt, w, h, pitch, remap, eng_tex_id_kind(cube, full) };
    const u32 k0 = eng_tex_find(id);
    const u64 h0 = k0 ? g.textures[k0 - 1u].content_hash : 0;
    const u32 hd0 = k0 ? g.textures[k0 - 1u].handle : 0;
    const u32 r = eng_texture_slot_core(location, offset, fmt, w, h, levels, pitch, cube, remap, depth, full);
    const u32 k1 = eng_tex_find(id);
    const int redec = k0 && k1 && (g.textures[k1 - 1u].content_hash != h0 || g.textures[k1 - 1u].handle != hd0);
    u32 hi = 0;
    while (hi < s_park.n_hits && !(s_park.hit_loc[hi] == location && s_park.hit_off[hi] == offset)) hi++;
    const int first = hi == s_park.n_hits;
    if (first) {
        if (hi >= ENG_PARK_HITS) return r;
        s_park.n_hits++;
        s_park.hit_loc[hi] = location; s_park.hit_off[hi] = offset;
        s_park.hit_check[hi] = s_park.flip; s_park.hit_redecodes[hi] = 0; s_park.hit_stale[hi] = 0;
    }
    const u32 base = pr == 1 ? s_park.src_off : s_park.dst_off;
    const char* st = !r ? "not bound" : !k0 ? "new: decoded now" : redec ? "memory changed: re-decoded" : "cached";
    int say = first || (redec && s_park.hit_redecodes[hi] < 2u);
    if (redec && s_park.hit_redecodes[hi] < 255u) s_park.hit_redecodes[hi]++;
    /* A cached one: does guest memory still hold what was decoded? */
    if (r && k0 && !redec && k1 && s_park.flip - s_park.hit_check[hi] >= 32u) {
        s_park.hit_check[hi] = s_park.flip;
        const eng_texture* e = &g.textures[k1 - 1u];
        int rd = 0;
        const u32 span = e->span ? e->span : eng_texture_span(fmt, w, h, levels, pitch, cube);
        if (span && eng_texture_content_hash(location, offset, span, &rd) != e->content_hash && rd) {
            s_park.stale++;
            if (s_park.hit_stale[hi] < 2u) { s_park.hit_stale[hi]++; say = 1; st = "STALE: guest memory differs from what was decoded, no write seen"; }
        }
    }
    if (say && s_park.tex_lines < 200u) { s_park.tex_lines++;
        fprintf(stderr, "[park] flip %u: texture %u:0x%08X %ux%u fmt 0x%02X levels %u from the parked %s (+0x%X): %s%c",
                s_park.flip, location, offset, w, h, fmt, levels, pr == 1 ? "source" : "copy",
                offset > base ? offset - base : 0u, st, 10); }
    return r;
}

/* SET_TEXTURE_FILTER's min field is [18:16] (1 NEAREST, 2 LINEAR, then 3..6,
 * the four combinations of a nearest/linear minification with a
 * nearest/linear mip filter) and mag [26:24]; SET_TEXTURE_CONTROL0 carries
 * max LOD at [18:7] and min LOD at [30:19], both 4.8 fixed point. RSX's LOD
 * bias, SET_TEXTURE_FILTER [12:0], is not applied: the reference engine
 * leaves it at zero too. */
/* SET_TEXTURE_BORDER_COLOR as rsx_be_sampler_desc.border. The colour is
 * ARGB; a depth texture compares against its low 24 bits as depth. inFAMOUS
 * 2's sun shadow maps (DEPTH24_D8, wrap BORDER, a depth compare) set
 * 0x00FFFFFF, depth 1.0, so a lookup outside the map compares against the far
 * plane; read as transparent black it compared against 0 instead and flipped
 * the shadow term for everything the map does not cover.
 * PS3RECOMP_ENG_BORDER=0: always transparent black, the old behaviour. */
static u8 eng_border_class(u32 format, u32 border)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_BORDER"); on = e ? atoi(e) : 1; }
    if (!on) return 0u;
    const u32 base = format & 0x9Fu;               /* without the LN/UN bits */
    if (base >= 0x90u && base <= 0x93u)            /* DEPTH24_D8(_FLOAT), DEPTH16(_FLOAT) */
        return (border & 0x00FFFFFFu) == 0x00FFFFFFu ? 2u : 0u;   /* 1.0 -> white, 0 -> black */
    if (border == 0x00000000u) return 0u;
    if (border == 0xFF000000u) return 1u;
    if (border == 0xFFFFFFFFu) return 2u;
    return 3u;                                     /* not expressible: edge clamp */
}

static void eng_decode_sampler(u32 filter, u32 wrap, u32 control0,
                               rsx_be_sampler_desc* out)
{
    const u32 minf = (filter >> 16) & 7u;
    const u32 magf = (filter >> 24) & 7u;
    out->min_linear  = (u8)(minf == 2 || minf == 4 || minf == 6);
    out->mag_linear  = (u8)(magf == 2);
    out->mip_present = (u8)(minf >= 3);
    out->mip_linear  = (u8)(minf == 5 || minf == 6);
    out->wrap_s = (u8)(wrap & 0xFu);
    out->wrap_t = (u8)((wrap >> 8) & 0xFu);
    out->wrap_r = (u8)((wrap >> 16) & 0xFu);
    out->min_lod = (float)((control0 >> 19) & 0xFFFu) / 256.0f;
    out->max_lod = out->mip_present ? (float)((control0 >> 7) & 0xFFFu) / 256.0f
                                    : 0.0f;
    if (out->max_lod < out->min_lod) out->max_lod = out->min_lod;
}

/* ---- pipelines ----------------------------------------------------------- */

static u32 eng_vtex_mask(void)
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_VERTEX_TEXTURES; u++) {
        rsx_dsp_vertex_texture vt;
        rsx_dsp_get_vertex_texture(&g.rsx, u, &vt);
        if (vt.enabled && vt.width && vt.height) mask |= 1u << u;
    }
    return mask;
}

/* Units addressed in texels (RSX_TEX_FMT_UNNORM), with each one's size in
 * dim. No host sampling mode is unnormalised for these, so the fragment
 * program divides the coordinates instead, and the divisor makes the sizes
 * pipeline identity (rsx_live_draw.c keys them the same way). */
static u32 eng_unnorm_units(u32 dim[RSX_DSP_NUM_TEXTURES][3])
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        dim[u][0] = dim[u][1] = dim[u][2] = 0;
        if (!t.enabled || !(t.format & RSX_TEX_FMT_UNNORM) || !t.width || !t.height)
            continue;
        mask |= 1u << u;
        dim[u][0] = t.width;
        dim[u][1] = t.height;
        dim[u][2] = t.depth;
    }
    return mask;
}

/* Units bound to a 3D texture (SET_TEXTURE_FORMAT dimension 3 with a
 * depth), declared Texture3D and sampled with three coordinates. Only when
 * the backend can create one: otherwise the first slice stays a 2D texture
 * and the program samples it in 2D, as before. */
static u32 eng_volume_mask(void)
{
    if (!g.be->texture_create_3d || !g.be->texture_upload_3d) return 0;
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        if (t.enabled && !t.cubemap && t.dimension == 3 && t.depth > 1 && t.width && t.height)
            mask |= 1u << u;
    }
    return mask;
}

static int eng_is_depth_fmt(u32 format)
{
    const u32 b = format & RSX_TEX_FMT_BASE_MASK & ~(u32)RSX_TEX_FMT_UNNORM;
    return b >= RSX_TEX_FMT_DEPTH24_D8 && b <= RSX_TEX_FMT_DEPTH16_F;
}

/* Units sampling a depth texture with a compare function (TEX_ADDRESS ZFUNC,
 * bits 28-31, not NEVER): the hardware returns (ref OP depth), PCF-filtered,
 * not the depth. A Crack in Time's character shadows are a 64x64 DEPTH16 map
 * read this way; sampled as plain depth, every pixel of the shadow volume
 * read as shadowed -- a dark box around the player. */
/* Unit t's bit of eng_shadow_mask, and its compare function (0 = none). */
static u32 eng_shadow_bit(const rsx_dsp_texture* t, u8* func)
{
    *func = 0;
    if (!t->enabled || !eng_is_depth_fmt(t->format)) return 0;
    const u32 zf = (t->wrap >> 28) & 7u;
    if (!zf) return 0;
    *func = (u8)zf;
    /* RSX_ENG_SHADOW_FUNC=<n>: every compare uses function n instead
     * (7 = always lit/1, 8 = always 0) -- a diagnostic. */
    { static long ov = -2; if (ov == -2) { const char* e = getenv("RSX_ENG_SHADOW_FUNC"); ov = e ? atol(e) : -1; }
      if (ov >= 0) *func = (u8)ov; }
    return 1;
}
static u32 eng_shadow_mask(u8 func[16])
{
    u32 mask = 0;
    for (u32 u = 0; u < 16; u++) {
        func[u] = 0;
        if (u >= RSX_DSP_NUM_TEXTURES) continue;
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= eng_shadow_bit(&t, &func[u]) << u;
    }
    return mask;
}

/* Units whose format carries RSX_TEX_FMT_UNNORM: the program samples them
 * with texel coordinates (Bink's YUV planes in A Crack in Time's movies), and
 * the HLSL sampler wants 0..1, so the coordinates are divided by the image
 * size in the shader (rsx_fp_apply_unnorm_scale -- same as rsx_live_draw). */
static u32 eng_unnorm_bit(const rsx_dsp_texture* t, u32 dim[2])
{
    dim[0] = dim[1] = 0;
    if (!t->enabled || !(t->format & RSX_TEX_FMT_UNNORM) || !t->width || !t->height) return 0;
    dim[0] = t->width; dim[1] = t->height;
    return 1;
}
static u32 eng_unnorm_mask(u32 dim[][2])
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= eng_unnorm_bit(&t, dim[u]) << u;
    }
    return mask;
}

/* Units whose TEXTURE_ADDRESS unsigned remap (bits 12-15) is BIASED: the
 * unit returns 2x-1 (rsx_fp_biased_mask). */
static u32 eng_biased_bit(const rsx_dsp_texture* t) { return t->enabled && ((t->wrap >> 12) & 0xFu) == 1u ? 1u : 0u; }
static u32 eng_biased_mask(void)
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= eng_biased_bit(&t) << u;
    }
    return mask;
}

/* TEXTURE_FILTER [28:31] (A, R, G, B signed): the unit reads those bytes
 * of the texel as two's-complement, -128..127 over 127 (RPCS3 RSXTexture.cpp
 * format_ex, _sext_unorm8x4). The flags belong to the incoming channels, so
 * they follow the crossbar to the output channels; a channel the crossbar
 * forces to 0 or 1 is not touched. Four bits per unit in output order R, G,
 * B, A. The 8-bit colour formats only: RPCS3's get_format_features, minus
 * Y16_X16 (16-bit sign extension, not done here).
 *
 * A Crack in Time's water reads its two G8B8 wave normal maps this way.
 * Read unsigned, every slope came out positive, the surface normal leaned
 * ~50 degrees the same way everywhere, every reflection ray left the
 * reflection map, and the river showed one flat blue at any shallow angle. */
/* Unit t's four bits of eng_signed_mask. */
static u32 eng_signed_nib(const rsx_dsp_texture* tp)
{
    const rsx_dsp_texture t = *tp;
    const u32 argb = (t.filter >> 28) & 0xFu;          /* bit0 A, 1 R, 2 G, 3 B */
    if (!t.enabled || !argb) return 0;
    switch (t.format & 0x9Fu) {
    case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87: case 0x88:
    case 0x8B: case 0x8D: case 0x8E: case 0x8F: case 0x97: case 0x9D: case 0x9E:
        break;
    default:
        return 0;
    }
    u32 out = 0;
    /* remap: source select at bit 2i, op at 8 + 2i, i = A, R, G, B; op 2 = from the texel */
    static const u32 out_bit[4] = { 3u, 0u, 1u, 2u };  /* A, R, G, B -> R0 G1 B2 A3 */
    for (u32 i = 0; i < 4u; i++) {
        const u32 sel = (t.remap >> (2u * i)) & 3u, op = (t.remap >> (8u + 2u * i)) & 3u;
        if (op == 2u && ((argb >> sel) & 1u)) out |= 1u << out_bit[i];
    }
    return out;
}
static u64 eng_signed_mask(void)
{
    u64 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= (u64)eng_signed_nib(&t) << (u * 4u);
    }
    return mask;
}

/* TEXTURE_ADDRESS gamma [20:23] (R, G, B, A): the unit converts those
 * channels from sRGB to linear on read. Four bits per unit. */
static u32 eng_gamma_nib(const rsx_dsp_texture* t) { return t->enabled ? (t->wrap >> 20) & 0xFu : 0u; }
static u64 eng_gamma_mask(void)
{
    u64 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= (u64)eng_gamma_nib(&t) << (u * 4u);
    }
    return mask;
}

/* A cube face is square by construction, so a non-square image cannot be one; the fragment
 * program is compiled against this mask and a texturecube slot filled with a 2D texture is a
 * validation failure, not a wrong pixel. */
static u32 eng_cube_bit(const rsx_dsp_texture* t) { return t->enabled && t->cubemap && t->width && t->width == t->height ? 1u : 0u; }
static u32 eng_cube_mask(void)
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        mask |= eng_cube_bit(&t) << u;
    }
    return mask;
}

/* 0.2.0.23: the texture-derived masks unit by unit. eng_pipeline_get recomputed all seven masks above
 * -- sixteen register decodes each, 112 a time -- whenever any texture register took a new value
 * (tex_gen_all), which at the galacton_ship spawn view was about every other draw ("pipeline: masks
 * 5%" of sink_end). Each unit's bits depend on that unit's registers alone (the helpers above, the
 * same code the full masks run), and tex_gen[u] moves with exactly the registers rsx_dsp_get_texture
 * reads, so only the units whose generation moved are decoded again, once each.
 * RACACIT_TEXMASK_INC=0: the full masks as before; =2: both, compared (RSX_ENG_STATS counts). */
typedef struct { u32 gen; u8 valid, cube, t3d, unnorm, shadow, func, biased, gamma, sgn; u32 dim[2]; } eng_unit_masks;
static eng_unit_masks s_um[RSX_DSP_NUM_TEXTURES];
static u32 s_um_all;              /* tex_gen_all when s_um was last brought up to date */
static int s_um_on = -1;
static u64 s_um_units, s_um_checks, s_um_bad;
typedef struct { u32 cube, t3d, unnorm, shadow, biased; u64 gamma, sgn; u32 dim[RSX_DSP_NUM_TEXTURES][2]; u8 func[16]; } eng_tex_masks;
static void eng_tex_masks_full(eng_tex_masks* m)
{
    memset(m, 0, sizeof *m);
    m->cube = eng_cube_mask();
    m->t3d = eng_tex3d_mask();
    m->unnorm = eng_unnorm_mask(m->dim);
    m->shadow = eng_shadow_mask(m->func);
    m->biased = eng_biased_mask();
    m->gamma = eng_gamma_mask();
    m->sgn = eng_signed_mask();
}
static void eng_tex_masks_inc(eng_tex_masks* m)
{
    if (g.rsx.tex_gen_all < s_um_all) memset(s_um, 0, sizeof s_um);   /* the register file was set up again */
    s_um_all = g.rsx.tex_gen_all;
    memset(m, 0, sizeof *m);
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES && u < 16u; u++) {
        eng_unit_masks* const e = &s_um[u];
        if (!e->valid || e->gen != g.rsx.tex_gen[u]) {
            rsx_dsp_texture t;
            rsx_dsp_get_texture(&g.rsx, u, &t);
            e->cube = (u8)eng_cube_bit(&t);
            e->t3d = (u8)eng_tex3d_bit(&t, u);
            e->unnorm = (u8)eng_unnorm_bit(&t, e->dim);
            e->shadow = (u8)eng_shadow_bit(&t, &e->func);
            e->biased = (u8)eng_biased_bit(&t);
            e->gamma = (u8)eng_gamma_nib(&t);
            e->sgn = (u8)eng_signed_nib(&t);
            e->gen = g.rsx.tex_gen[u]; e->valid = 1;
            s_um_units++;
        }
        m->cube |= (u32)e->cube << u; m->t3d |= (u32)e->t3d << u; m->unnorm |= (u32)e->unnorm << u;
        m->shadow |= (u32)e->shadow << u; m->biased |= (u32)e->biased << u;
        m->gamma |= (u64)e->gamma << (u * 4u); m->sgn |= (u64)e->sgn << (u * 4u);
        m->dim[u][0] = e->dim[0]; m->dim[u][1] = e->dim[1]; m->func[u] = e->func;
    }
}
static void eng_tex_masks_get(eng_tex_masks* m)
{
    if (__builtin_expect(s_um_on < 0, 0)) {
        const char* e = getenv("RACACIT_TEXMASK_INC");
        s_um_on = !e || !*e ? 1 : *e == '0' ? 0 : *e == '2' ? 2 : 1;
    }
    if (!s_um_on) { eng_tex_masks_full(m); return; }
    eng_tex_masks_inc(m);
    if (__builtin_expect(s_um_on == 2, 0)) {
        eng_tex_masks full;
        eng_tex_masks_full(&full);
        s_um_checks++;
        if (memcmp(&full, m, sizeof full)) {
            if (s_um_bad++ < 8)
                fprintf(stderr, "[rsx engine] texture masks MISMATCH frame %u: cube %X/%X t3d %X/%X unnorm %X/%X shadow %X/%X biased %X/%X gamma %llX/%llX signed %llX/%llX%c",
                        g.frames, m->cube, full.cube, m->t3d, full.t3d, m->unnorm, full.unnorm, m->shadow, full.shadow,
                        m->biased, full.biased, (unsigned long long)m->gamma, (unsigned long long)full.gamma,
                        (unsigned long long)m->sgn, (unsigned long long)full.sgn, 10);
            *m = full;   /* verify: the full answer is the one used */
        }
    }
}

/* Are both of the guest's own programs resident? One answer, used by the
 * layout and by the pipeline, because they must not disagree: the built-in
 * program declares all sixteen inputs, so narrowing the layout for it would
 * leave the pipeline's vertex descriptor short of what the shader reads. */
/* The fragment program eng_guest_programs last read; `serial` changes
 * whenever it had to be read again. */
static struct { int valid; u32 reg, size, epoch, serial; const u8* ptr; } s_fpc;
/* Its texture units, found by the walk that sized it, for read number s_fpc_mask_serial
 * (0 = none: eng_fp_tex_mask walks it). */
static u32 s_fpc_mask, s_fpc_mask_serial;
/* Programs already sized, by register: a frame switches between them on nearly every
 * draw, and each switch walked the program's words again, then again for its texture
 * units. An entry stands while none of its bytes are written (rsx_writewatch.h). */
typedef struct { u32 reg, size, epoch, mask, mask_ok, neg; const u8* ptr; } eng_fp_memo;
/* 0.2.0.6: 2048 sets of 2 (was 256 direct-mapped): at 25k draws a frame 98% of the walks were "another
 * register than the memo slot's" (RSX_ENG_STATS, galacton_ship), the game's programs outnumbering or
 * colliding in 256 slots; s_fpm_lru names the way to replace next in each set. */
#define ENG_FPM_SETS 2048u
static eng_fp_memo s_fpm[ENG_FPM_SETS * 2u], *s_fpm_cur;
static u8 s_fpm_lru[ENG_FPM_SETS];
/* v113-android.41: each memo entry's program shape (rsx_fp_decompiler.h rsx_fp_shape). A program
 * written since it was sized -- nearly every draw: the game patches constants into its fragment
 * programs between draws -- is the same program when its instruction slots still equal the
 * shape's copy: then its size, texture units, structural hash and constant slots are the
 * shape's, and only the constants' values are read. That stands in for three walks of the
 * program (rsx_fp_program_size_mask here, rsx_fp_collect_constants and rsx_fp_structural_hash in
 * eng_pipeline_get: 6.5 + 1.5 + 1.4% of the render thread in the .38 profile). size 0 = no shape
 * (longer than RSX_FP_SHAPE_MAX_BYTES, or not this entry's program). RACACIT_FP_SHAPE=0: off. */
static rsx_fp_shape s_fps[ENG_FPM_SETS * 2u];
static int s_fp_shape_on = -1;
static u64 s_fp_shape_kept, s_fp_shape_walks;
/* 0.2.0.6, RSX_ENG_STATS: why a walk -- [0] another register than the memo slot's (a new or evicted program
 * address), [1] same register, shape differs, [2] same register, no shape (longer than RSX_FP_SHAPE_MAX_BYTES or
 * none built), [3] same register, no write-watch epoch -- and the bytes walked. */
static u64 s_fp_walk_why[4], s_fp_walk_bytes;
#define ENG_FP_HASH_SEED 1469598103934665603ull
/* 0.2.0.20: shapes found by content. Nearly every walk left (~18k a second at the galacton_ship spawn
 * view, 0.2.0.12 RSX_ENG_STATS) is "another register": a program at an address the memo has no way for,
 * yet one of the title's own programs, whose shape some way already holds. Each set here lists, newest
 * first, the ways (s_fps index + 1) whose shapes begin with an instruction slot that hashes to it. A
 * program at a new address whose first slot matches a listed shape's, and whose instruction slots all
 * equal that shape's (rsx_fp_shape_same: the test the kept path already trusts, by bytes alone, not by
 * address), has that shape's size, texture units, hash and constant slots -- the shape is copied into
 * the memo way instead of walking the program and building a shape from it. A listed way that has
 * since taken another program only fails the comparison. RACACIT_FP_CONTENT=0: off; =2: every find is
 * also walked and hashed, mismatches counted (and the walk used). */
#define ENG_FPK_SETS 1024u
#define ENG_FPK_WAYS 4u
static u32 s_fpk[ENG_FPK_SETS * ENG_FPK_WAYS];
static int s_fp_content_on = -1;
static u64 s_fpk_tries, s_fpk_hits, s_fpk_bad;
static inline u32 eng_fpk_set(const u8* slot0)
{
    u64 a, b; memcpy(&a, slot0, 8); memcpy(&b, slot0 + 8, 8);
    u64 h = (a * 0x9E3779B97F4A7C15ull) ^ (b + 0x632BE59BD9B4E019ull);
    h *= 0xC2B2AE3D27D4EB4Full;
    return (u32)(h >> 54);   /* 10 bits: ENG_FPK_SETS */
}
/* 0.2.0.21: a program register whose walk found no end (rsx_fp_program_size_mask returned 0 after reading
 * all ENG_FP_MAX_BYTES = 64 KB) was walked again at every ask, since only programs with a size were
 * remembered. In the 0.2.0.20 profiles the walk still took ~2.4% of the walker with ~1,000 walks a second
 * left: ~20 us a walk, the cost of 64 KB, not of the ~800 bytes a real program has. Such a register is now
 * remembered as "no program" (eng_fp_memo.neg = bytes the walk read) until any of those bytes is written
 * (rsx_ww_written_since, as for a program with a size); the draw gets what the walk gave it: no program
 * (the built-in pair, eng_pipeline). RACACIT_FP_NEG=0: off. RSX_ENG_STATS counts them and prints the first
 * few registers with the program's first bytes. */
static int s_eng_stats_on;   /* RSX_ENG_STATS (tentative: defined with the stage report below) */
static int s_fp_neg_on = -1;
static u64 s_fp_zero_walks, s_fp_neg_hits;
static int s_fp_zero_logged;

/* 0.2.0.25: the program register's memo set and both ways' shape headers, asked for when the game sets
 * the program (rsx_dsp_fp_hint), some way ahead of the draw: at 25k draws a frame each draw's first look
 * at them waited on memory (the set's line, then the shape's size: ~3% of the walker in the 0.2.0.23
 * profile; s_fps is 8.6 MB). The draw's lookup is as before. RACACIT_FP_HINT=0: off. */
static void eng_fp_hint(u32 reg)
{
    if (!reg) return;
    const u32 set = (reg * 0x9E3779B1u) >> 21;   /* as eng_guest_programs_run */
    __builtin_prefetch(&s_fpm[set * 2u], 0, 3);
    const char* const a = (const char*)&s_fps[set * 2u];
    const char* const b = (const char*)&s_fps[set * 2u + 1u];
    __builtin_prefetch(a, 0, 3); __builtin_prefetch(a + 64, 0, 3);
    __builtin_prefetch(b, 0, 3); __builtin_prefetch(b + 64, 0, 3);
}

/* The shape at s_fps[idx] is the newest of its set. */
static inline void eng_fpk_note(u32 set, u32 idx)
{
    u32* const w = &s_fpk[set * ENG_FPK_WAYS];
    const u32 v = idx + 1u;
    u32 k = 0;
    while (k < ENG_FPK_WAYS - 1u && w[k] != v) k++;
    for (; k > 0; k--) w[k] = w[k - 1u];
    w[0] = v;
}
/* The shape of the program eng_guest_programs last returned, if it has one. */
static const rsx_fp_shape* eng_fp_shape_cur(const u8* fp_uc, u32 fp_size)
{
    if (!s_fpm_cur || !fp_size || s_fpm_cur->ptr != fp_uc || s_fpm_cur->size != fp_size) return NULL;
    const rsx_fp_shape* const sh = &s_fps[s_fpm_cur - s_fpm];
    return sh->size == fp_size ? sh : NULL;
}

static int eng_guest_programs_run(const u8** out_vp, u32* out_vp_instrs,
                                  const u8** out_fp, u32* out_fp_size);
/* 0.2.0.10: one draw asks three times (vertex layout, texture units, pipeline), and each ask checked
 * the fragment program's pages again (rsx_ww_written_since) -- 6% of the render thread between
 * eng_guest_programs and that check at 25k draws a frame. Inside sink_end the first answer stands for
 * the draw: no register can change in between, and a program rewritten mid-draw is a race the game
 * does not make (the next draw sees it). Outside a draw every ask is answered afresh.
 * RACACIT_GP_ONCE=0: every ask, as before. */
static int s_gp_in_draw, s_gp_ok, s_gp_ret, s_gp_on = -1;
static const u8* s_gp_vp; static const u8* s_gp_fp; static u32 s_gp_vpi, s_gp_fps;
static int eng_guest_programs(const u8** out_vp, u32* out_vp_instrs,
                              const u8** out_fp, u32* out_fp_size)
{
    if (s_gp_in_draw && s_gp_ok) {
        if (out_vp) *out_vp = s_gp_vp;
        if (out_vp_instrs) *out_vp_instrs = s_gp_vpi;
        if (out_fp) *out_fp = s_gp_fp;
        if (out_fp_size) *out_fp_size = s_gp_fps;
        return s_gp_ret;
    }
    const u8* vp = NULL; const u8* fp = NULL; u32 vpi = 0, fps = 0;
    const int r = eng_guest_programs_run(&vp, &vpi, &fp, &fps);
    if (__builtin_expect(s_gp_on < 0, 0)) { const char* e = getenv("RACACIT_GP_ONCE"); s_gp_on = !(e && *e == '0'); }
    if (s_gp_in_draw && s_gp_on) { s_gp_vp = vp; s_gp_vpi = vpi; s_gp_fp = fp; s_gp_fps = fps; s_gp_ret = r; s_gp_ok = 1; }
    if (out_vp) *out_vp = vp;
    if (out_vp_instrs) *out_vp_instrs = vpi;
    if (out_fp) *out_fp = fp;
    if (out_fp_size) *out_fp_size = fps;
    return r;
}
static int eng_guest_programs_run(const u8** out_vp, u32* out_vp_instrs,
                                  const u8** out_fp, u32* out_fp_size)
{
    const u8* vp_uc = NULL;
    u32 vp_instrs = 0;
    const u32 start = rsx_dsp_vp_start(&g.rsx);
    if (start < RSX_DSP_VP_INSTR) {
        vp_uc = (const u8*)(g.rsx.vp + start * 4);
        /* The program only changes with an upload: size it once per
         * (upload generation, start slot), not on every draw. */
        if (g.vp_cache_gen != g.rsx.vp_gen + 1u || g.vp_cache_start != start) {
            g.vp_cache_instrs = rsx_vp_program_size_instrs(
                vp_uc, (RSX_DSP_VP_INSTR - start) * 16u);
            g.vp_cache_hash = 0;
            g.vp_cache_gen = g.rsx.vp_gen + 1u;
            g.vp_cache_start = start;
        }
        vp_instrs = g.vp_cache_instrs;
    }

    /* A zero SET_SHADER_PROGRAM is "none", not "the program at offset 0": the
     * register carries the location in its low two bits, so a real program can
     * never read back as zero. */
    const u8* fp_uc = NULL;
    u32 fp_size = 0;
    const u32 fp_reg = rsx_dsp_reg(&g.rsx, 0x08E4);
    if (fp_reg) {
        const u32 fpm_set = (fp_reg * 0x9E3779B1u) >> 21;   /* 11 bits: ENG_FPM_SETS */
        eng_fp_memo* const fpm_w = &s_fpm[fpm_set * 2u];
        eng_fp_memo* const m = fpm_w[0].reg == fp_reg ? &fpm_w[0] : fpm_w[1].reg == fp_reg ? &fpm_w[1] : &fpm_w[s_fpm_lru[fpm_set] & 1u];
        s_fpm_lru[fpm_set] = m == &fpm_w[0] ? 1u : 0u;   /* this way is the newest now */
        /* The same program register, and none of the program's bytes written
         * since it was sized (rsx_writewatch.h): the same program. Titles patch
         * constants into their fragment programs between draws, and those
         * writes are exactly what makes this re-read. */
        if (s_fpc.valid && s_fpc.reg == fp_reg && s_fpc.ptr &&
            !rsx_ww_written_since(s_fpc.ptr, s_fpc.size, s_fpc.epoch)) {
            fp_uc = s_fpc.ptr; fp_size = s_fpc.size;
        } else if (m->reg == fp_reg && m->neg && m->ptr && !rsx_ww_written_since(m->ptr, m->neg, m->epoch)) {
            /* No program here, as when it was walked: what the walk gave (eng_fp_memo.neg). */
            fp_uc = m->ptr; fp_size = 0;
            s_fpc.valid = 0;
            s_fpc.reg = fp_reg; s_fpc.ptr = fp_uc; s_fpc.size = 0; s_fpc.epoch = m->epoch;
            s_fpc.serial++;
            s_fpc_mask = 0xFFFFu; s_fpc_mask_serial = 0u;
            s_fpm_cur = NULL;
            s_fp_neg_hits++;
        } else if (m->reg == fp_reg && !m->neg && m->ptr && !rsx_ww_written_since(m->ptr, m->size, m->epoch)) {
            s_fpm_cur = m;
            fp_uc = m->ptr; fp_size = m->size;
            s_fpc.valid = 1;
            s_fpc.reg = fp_reg; s_fpc.ptr = fp_uc; s_fpc.size = fp_size; s_fpc.epoch = m->epoch;
            s_fpc.serial++;
        } else {
            const u32 epoch = rsx_ww_on() ? rsx_ww_epoch() : 0u;
            u32 fp_loc = 0;
            const u32 fp_off = rsx_dsp_fragment_program(&g.rsx, &fp_loc);
            u32 fp_mask = 0xFFFFu;
            if (__builtin_expect(s_fp_shape_on < 0, 0)) { const char* e = getenv("RACACIT_FP_SHAPE"); s_fp_shape_on = !(e && *e == '0'); }
            rsx_fp_shape* const sh = &s_fps[m - s_fpm];
            int kept = 0;
            /* This register's program as it was sized, written since: only its constants? */
            if (s_fp_shape_on && epoch && m->reg == fp_reg && m->ptr && sh->size && sh->size == m->size) {
                fp_uc = eng_guest_ptr(NULL, fp_loc, fp_off, sh->size);
                if (fp_uc && fp_uc == m->ptr && rsx_fp_shape_same(sh, fp_uc)) {
                    fp_size = sh->size; fp_mask = sh->tex_mask; kept = 1; s_fp_shape_kept++;
                }
            }
            /* Another of the title's programs, already shaped by some way? */
            if (__builtin_expect(s_fp_content_on < 0, 0)) {
                const char* e = getenv("RACACIT_FP_CONTENT");
                s_fp_content_on = !e || !*e ? 1 : *e == '0' ? 0 : *e == '2' ? 2 : 1;
            }
            if (!kept && s_fp_shape_on && s_fp_content_on && epoch) {
                const u8* const p16 = eng_guest_ptr(NULL, fp_loc, fp_off, 16);
                if (p16) {
                    const u32 set = eng_fpk_set(p16);
                    s_fpk_tries++;
                    for (u32 k = 0; k < ENG_FPK_WAYS && !kept; k++) {
                        const u32 v = s_fpk[set * ENG_FPK_WAYS + k];
                        if (!v) break;
                        const rsx_fp_shape* const c = &s_fps[v - 1u];
                        if (!c->size || memcmp(c->code, p16, 16)) continue;
                        const u8* const p = eng_guest_ptr(NULL, fp_loc, fp_off, c->size);
                        if (!p || !rsx_fp_shape_same(c, p)) continue;
                        if (s_fp_content_on == 2) {
                            u32 m2 = 0xFFFFu;
                            const u32 s2 = rsx_fp_program_size_mask(p, ENG_FP_MAX_BYTES, &m2);
                            if (s2 != c->size || m2 != c->tex_mask ||
                                rsx_fp_structural_hash(p, s2, ENG_FP_HASH_SEED) != c->hash) { s_fpk_bad++; break; }
                        }
                        fp_uc = p; fp_size = c->size; fp_mask = c->tex_mask; kept = 2; s_fpk_hits++;
                        if (c != sh) {
                            sh->n_const = c->n_const; sh->tex_mask = c->tex_mask; sh->hash = c->hash;
                            memcpy(sh->is_const, c->is_const, sizeof sh->is_const);
                            memcpy(sh->code, c->code, c->size);
                            sh->size = c->size;
                        }
                        eng_fpk_note(set, (u32)(sh - s_fps));
                    }
                }
            }
            if (!kept) {
                s_fp_shape_walks++;
                s_fp_walk_why[m->reg != fp_reg || !m->ptr ? 0 : !epoch ? 3 : (sh->size && sh->size == m->size) ? 1 : 2]++;
                fp_uc = eng_guest_ptr(NULL, fp_loc, fp_off, 16);
                /* Its texture units in the same walk (eng_fp_tex_mask used to walk it again). */
                fp_size = fp_uc ? rsx_fp_program_size_mask(fp_uc, ENG_FP_MAX_BYTES, &fp_mask) : 0;
                if (fp_size) fp_uc = eng_guest_ptr(NULL, fp_loc, fp_off, fp_size);
                s_fp_walk_bytes += fp_size;
                if (!fp_uc) fp_size = 0;
                if (!fp_size && fp_uc) {
                    s_fp_zero_walks++;
                    if (__builtin_expect(s_eng_stats_on, 0) && s_fp_zero_logged < 8) {
                        s_fp_zero_logged++;
                        fprintf(stderr, "[rsx engine] fragment program with no end in %u bytes: register %08X (location %u offset %08X), "
                                "first words %08X %08X %08X %08X%c", ENG_FP_MAX_BYTES, fp_reg, fp_loc, fp_off,
                                rsx_fp_read_word(fp_uc), rsx_fp_read_word(fp_uc + 4), rsx_fp_read_word(fp_uc + 8),
                                rsx_fp_read_word(fp_uc + 12), 10);
                    }
                }
            }
            s_fpc.valid = epoch != 0 && fp_size != 0;
            s_fpc.reg = fp_reg; s_fpc.ptr = fp_uc; s_fpc.size = fp_size; s_fpc.epoch = epoch;
            s_fpc.serial++;
            s_fpc_mask = fp_mask; s_fpc_mask_serial = fp_size ? s_fpc.serial : 0u;
            s_fpm_cur = NULL;
            if (__builtin_expect(s_fp_neg_on < 0, 0)) { const char* e = getenv("RACACIT_FP_NEG"); s_fp_neg_on = !(e && *e == '0'); }
            if (!fp_size && fp_uc && epoch && !kept && s_fp_neg_on) {
                /* Walked to ENG_FP_MAX_BYTES and found no end (fp_uc is the 16-byte pointer the walk began at). */
                m->reg = fp_reg; m->ptr = fp_uc; m->size = 0; m->neg = ENG_FP_MAX_BYTES; m->epoch = epoch;
                m->mask = 0xFFFFu; m->mask_ok = 0;
                sh->size = 0;
            }
            if (s_fpc.valid) {
                s_fpm_cur = m;
                m->reg = fp_reg; m->ptr = fp_uc; m->size = fp_size; m->epoch = epoch; m->neg = 0;
                m->mask = fp_mask; m->mask_ok = 1;
                if (!kept) {
                    /* A shape for the next write, unless the title wrote the program while it was
                     * being read (the walk above and the copy then disagree). */
                    sh->size = 0;
                    if (s_fp_shape_on && fp_size <= RSX_FP_SHAPE_MAX_BYTES &&
                        rsx_fp_shape_build(fp_uc, fp_size, ENG_FP_HASH_SEED, sh) && sh->tex_mask != fp_mask)
                        sh->size = 0;
                    if (sh->size && s_fp_content_on) eng_fpk_note(eng_fpk_set(sh->code), (u32)(sh - s_fps));
                }
            }
        }
    }

    if (out_vp) *out_vp = vp_uc;
    if (out_vp_instrs) *out_vp_instrs = vp_instrs;
    if (out_fp) *out_fp = fp_uc;
    if (out_fp_size) *out_fp_size = fp_size;
    return vp_instrs && fp_size;
}

/* The layout the active vertex program actually reads. An uncertain analysis
 * falls back to all sixteen registers (rsx_live_draw.c:3625-3643). */
static void eng_vertex_layout(rsx_vertex_layout_plan* layout)
{
    u32 mask = 0xFFFFu;
    const u8* uc = NULL;
    u32 instrs = 0;
    if (eng_guest_programs(&uc, &instrs, NULL, NULL)) {
        /* What the vertex program reads changes only with an upload. */
        static u32 c_gen, c_start, c_mask;
        if (c_gen != g.vp_cache_gen || c_start != g.vp_cache_start) {
            rsx_vp_input_analysis analysis = { 0xFFFFu, 0 };
            c_mask = 0xFFFFu;
            if (rsx_vp_analyze_inputs(uc, instrs * 16u, &analysis) == (int)instrs &&
                analysis.exact && analysis.input_mask)
                c_mask = analysis.input_mask;
            c_gen = g.vp_cache_gen; c_start = g.vp_cache_start;
        }
        mask = c_mask;
    }
    rsx_vertex_layout_plan_init(layout, mask);
}

/* What a draw runs before a title has loaded programs of its own.
 *
 * The reference engine has no fallback and drops such a draw, because a title
 * always has both programs resident by the time it draws anything. A general
 * toolkit does not get to assume that: the host harness's fixed-function modes
 * are exactly this case, and so is the first frame of a title that clears and
 * flips before its first SET_TRANSFORM_PROGRAM. It is written in the same HLSL
 * shape the decompilers emit -- ATTRn inputs, the COLOR0/TEXCOORD varyings, the
 * VPConst block and the viewport epilogue -- so it goes through the one
 * pipeline_create the backend already implements rather than needing a second
 * entry point for a built-in shader.
 *
 * Vertex constant rows 0..3 are the transform when the guest programmed them
 * and identity when it did not: an all-zero matrix would collapse every vertex
 * onto the origin. */
static const char* const kEngFixedVS =
"struct VSInput {\n"
"    float4 a0:ATTR0;  float4 a1:ATTR1;  float4 a2:ATTR2;  float4 a3:ATTR3;\n"
"    float4 a4:ATTR4;  float4 a5:ATTR5;  float4 a6:ATTR6;  float4 a7:ATTR7;\n"
"    float4 a8:ATTR8;  float4 a9:ATTR9;  float4 a10:ATTR10; float4 a11:ATTR11;\n"
"    float4 a12:ATTR12; float4 a13:ATTR13; float4 a14:ATTR14; float4 a15:ATTR15;\n"
"};\n"
"struct VSOutput {\n"
"    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
"    float4 fog:FOG;\n"
"    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
"    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
"    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n"
"};\n"
"cbuffer VPConst : register(b0) {\n"
"    float4 vp_c[512];\n"
"    float4 vp_posscale;\n"
"    float4 vp_posoffset;\n"
"};\n"
"VSOutput main(VSInput input) {\n"
"    float4 _p = float4(dot(vp_c[0], input.a0), dot(vp_c[1], input.a0),\n"
"                       dot(vp_c[2], input.a0), dot(vp_c[3], input.a0));\n"
"    float _m = dot(abs(vp_c[0]), 1.0) + dot(abs(vp_c[1]), 1.0)\n"
"             + dot(abs(vp_c[2]), 1.0) + dot(abs(vp_c[3]), 1.0);\n"
"    if (_m == 0.0) _p = input.a0;\n"
"    VSOutput Out;\n"
"    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
"    Out.col0 = input.a3; Out.col1 = float4(0,0,0,1); Out.fog = (float4)0;\n"
"    Out.t0 = input.a8; Out.t1 = (float4)0; Out.t2 = (float4)0; Out.t3 = (float4)0;\n"
"    Out.t4 = (float4)0; Out.t5 = (float4)0; Out.t6 = (float4)0; Out.t7 = (float4)0;\n"
"    Out.t8 = (float4)0; Out.t9 = (float4)0;\n"
"    return Out;\n"
"}\n";

static const char* const kEngFixedPS =
"struct PSInput {\n"
"    float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1;\n"
"    float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
"    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7;\n"
"};\n"
"float4 main(PSInput input) : SV_TARGET { return input.col0; }\n";

/* The texture units a translated pixel program samples. Every sampling call
 * the decompiler emits names its unit's sampler, rsx_samp[N], whatever the
 * texture's own spelling (rsx_tex[N] or, with a cube unit, rsx_texN); the
 * declaration's rsx_samp[16] is out of range and so not counted. */
static u32 eng_sampled_units(const char* ps)
{
    u32 mask = 0;
    for (const char* q = ps; (q = strstr(q, "rsx_samp[")) != NULL; q += 9) {
        const unsigned long u = strtoul(q + 9, NULL, 10);
        if (u < RSX_BE_MAX_TEXTURES) mask |= 1u << u;
    }
    return mask;
}

/* The table is full: retire the least recently used quarter of it -- never
 * a pipeline used in the last ~5 s -- release their backend objects and
 * rebuild the index. A long session across many levels meets far more
 * program and state combinations than the table holds; without this every
 * new one after the 8192nd failed and its draws vanished for good. Returns
 * how many were retired. */
static int eng_pipeline_cmp_u32(const void* a, const void* b)
{
    const u32 x = *(const u32*)a, y = *(const u32*)b;
    return x < y ? -1 : x > y;
}
static u32 eng_pipeline_evict(void)
{
    const u32 n = g.n_pipelines, recent = 300u;
    static u32 ages[ENG_MAX_PIPELINES];
    for (u32 i = 0; i < n; i++) ages[i] = g.pipelines[i].used;
    qsort(ages, n, sizeof ages[0], eng_pipeline_cmp_u32);
    const u32 cutoff = ages[n / 4u];                 /* the oldest quarter's newest use */
    u32 keep = 0, gone = 0;
    for (u32 i = 0; i < n; i++) {
        const eng_pipeline p = g.pipelines[i];
        if (p.used <= cutoff && g.frames - p.used > recent) {
            if (p.handle) g.be->pipeline_release(g.be->user, p.handle);
            gone++;
        } else {
            g.pipelines[keep++] = p;
        }
    }
    g.n_pipelines = keep;
    memset(g.pipe_index, 0, sizeof g.pipe_index);
    for (u32 i = 0; i < keep; i++) {
        const u64 k = g.pipelines[i].key;
        for (u32 h = (u32)(k ^ (k >> 29)) & (ENG_PIPE_INDEX - 1u);; h = (h + 1u) & (ENG_PIPE_INDEX - 1u))
            if (!g.pipe_index[h]) { g.pipe_index[h] = i + 1u; break; }
    }
    static u32 said;
    if (said++ < 16)
        fprintf(stderr, "[rsx engine] pipeline table full: retired %u not used for a while (%u kept)%c", gone, keep, 10);
    return gone;
}

/* The pipeline for this draw, built once per distinct key. A negative result
 * is cached too (handle 0), so a program pair that will not translate is not
 * retried on every draw of every frame. `out_tex_used` gets the units the
 * pixel program samples: all of them for the built-in pair, which keeps
 * every enabled unit bound as before. */
/* Up to 16 comma-separated hex hashes from an environment variable. */
static u32 eng_parse_hash_list(const char* name, u64 out[16])
{
    const char* e = getenv(name);
    u32 n = 0;
    while (e && *e && n < 16) {
        char* end;
        const u64 v = strtoull(e, &end, 16);
        if (end == e) break;
        if (v) out[n++] = v;
        if (*end != ',') break;
        e = end + 1;
    }
    return n;
}

/* The per-draw fragment-program debug knobs; nonzero drops the draw.
 *
 * RSX_ENGINE_SKIP_FP=<hex>[,<hex>...] drops every draw through those
 * fragment programs: which pass paints a wrong smear, halo or black band is
 * found by removing passes one at a time.
 *
 * RSX_ENGINE_REGDUMP_FP=<hex>[,<hex>...] prints the non-zero words of the
 * whole RSX register file at the first draw through each of those programs,
 * so the state of a broken pass can be diffed register by register against a
 * working one -- which state it sets that the engine does not honour. */
static int eng_debug_fp(u64 fp_hash, u32 pipeline)
{
    static int init;
    static u64 skip[16], dump[16];
    static u32 n_skip, n_dump, dumped;
    if (!init) {
        init = 1;
        n_skip = eng_parse_hash_list("RSX_ENGINE_SKIP_FP", skip);
        n_dump = eng_parse_hash_list("RSX_ENGINE_REGDUMP_FP", dump);
    }
    for (u32 i = 0; i < n_dump; i++) {
        if (dump[i] != fp_hash || (dumped & (1u << i))) continue;
        dumped |= 1u << i;
        fprintf(stderr, "[rsx regdump] fp %016llx pipe %u frame %u begin\n",
                (unsigned long long)fp_hash, pipeline, g.frames);
        for (u32 r = 0; r < RSX_DSP_NUM_REGS; r++)
            if (g.rsx.regs[r])
                fprintf(stderr, "[rsx regdump] 0x%04X = 0x%08X\n", r * 4u, g.rsx.regs[r]);
        fprintf(stderr, "[rsx regdump] fp %016llx end\n", (unsigned long long)fp_hash);
    }
    for (u32 i = 0; i < n_skip; i++)
        if (skip[i] == fp_hash) return 1;
    return 0;
}

/* User clip planes. NV4097_SET_USER_CLIP_PLANE_CONTROL (0x1478) holds one
 * 4-bit op per plane (bits 0..23, planes 0..5): 0 disabled, 1 ENABLE_LT, 2
 * ENABLE_GE. The vertex program writes the six distances into o[5].yzw and
 * o[6].yzw (o[5].x is fog, o[6].x the point size). As RPCS3 does
 * (fill_user_clip_data + the VP reg_table): GE keeps d >= 0 (factor +1), LT
 * keeps d <= 0 (factor -1), a disabled plane never clips. A planar
 * reflection clips its mirrored scene at the mirror plane this way; ignored,
 * everything behind the plane was drawn into the reflection.
 * Returns the op per plane, two bits each (0 = no plane enabled), the form
 * rsx_vp_apply_user_clip takes. PS3RECOMP_ENG_USER_CLIP=0 ignores the
 * register (the old behaviour). */
static u32 eng_user_clip_key(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_USER_CLIP"); on = e ? atoi(e) : 1; }
    if (!on) return 0;
    const u32 ctl = rsx_dsp_reg(&g.rsx, 0x1478u);
    u32 key = 0;
    for (u32 p = 0; p < 6; p++) {
        const u32 op = (ctl >> (p * 4u)) & 0xFu;
        if (op == 1u || op == 2u) key |= op << (p * 2u);
    }
    return key;
}

/* A guest fragment program's name for the debug knobs: its structural hash
 * (inline constants excluded) seeded with the FNV offset basis, the value
 * RSX_FP_DEBUG matches in the decompiler. Unlike a backend pipeline handle it
 * does not depend on the order programs are first drawn in, so a program
 * found in one run is named the same in the next. 0 for the built-in one. */
static u64 eng_fp_debug_hash(const u8* fp_uc, u32 fp_size)
{
    return fp_uc && fp_size
        ? rsx_fp_structural_hash(fp_uc, fp_size, 1469598103934665603ull) : 0;
}

/* The depth-bounds test (SET_DEPTH_BOUNDS_TEST_ENABLE 0x0380, MIN 0x0384,
 * MAX 0x0388) on a backend without one (no set_depth_bounds: Metal). A
 * fragment survives only where the depth ALREADY STORED at its pixel lies in
 * [min, max]; the fragment's own depth plays no part. Deferred renderers
 * bound their light volumes and per-cascade shadow passes with it; ignored,
 * those passes reach every pixel their geometry covers. The fragment program
 * does the test instead: a float copy of the depth buffer, taken before the
 * draw (so a bounded draw that also writes depth is tested against the
 * depth before it, as one draw on the hardware is), goes on a texture unit
 * the program does not sample, and rsx_fp_apply_depth_bounds reads it at the
 * pixel and discards. The bounds go in the float4 after fp_alpha. A bound of
 * [0, 1] is no bound. s_dbz says what eng_pipeline_get, the texture binding
 * and the constants need for the current draw.
 * PS3RECOMP_ENG_DEPTH_BOUNDS=0: the test is ignored there, as before. */
static struct { u32 unit; u32 copy; float mn, mx; } s_dbz;   /* unit + 1, or 0 */

static int eng_depth_bounds_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("PS3RECOMP_ENG_DEPTH_BOUNDS");
        on = !(e && *e && atoi(e) == 0);
    }
    return on;
}

static void eng_depth_bounds_prepare(u32 zslot, const rsx_be_render_state* rs)
{
    s_dbz.unit = 0; s_dbz.copy = 0;
    /* RACiT: not with the dynamic texture modes, whose fp_texp block takes
     * the slots after fp_alpha that fp_dbounds would. */
    if (eng_dyn_tex()) return;
    if (g.be->set_depth_bounds || !g.be->depth_snapshot || !rs->depth_bounds_test ||
        zslot == ENG_INVALID || !eng_depth_bounds_on())
        return;
    float mn, mx;
    { const u32 a = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MIN), b = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MAX);
      memcpy(&mn, &a, 4); memcpy(&mx, &b, 4); }
    /* Saturated into the depth range, as the hardware does (RPCS3
     * clamp_depth_bounds_value); NaN reads as 0. */
    mn = mn > 0.0f ? (mn < 1.0f ? mn : 1.0f) : 0.0f;
    mx = mx > 0.0f ? (mx < 1.0f ? mx : 1.0f) : 0.0f;
    if (mn <= 0.0f && mx >= 1.0f) return;
    const u8* vp_uc = NULL; const u8* fp_uc = NULL; u32 vp_instrs = 0, fp_size = 0;
    if (!eng_guest_programs(&vp_uc, &vp_instrs, &fp_uc, &fp_size)) return;
    /* A unit the program neither samples nor has declared as a cube or a
     * volume (rsx_fp_apply_depth_bounds reads it as a Texture2D). */
    const u32 busy = rsx_fp_texture_units(fp_uc, fp_size) | eng_cube_mask() | eng_volume_mask();
    int unit = -1;
    for (int u = RSX_BE_MAX_TEXTURES - 1; u >= 0 && unit < 0; u--)
        if (!((busy >> u) & 1u)) unit = u;
    eng_zdepth* z = &g.zdepths[zslot];
    if (unit < 0 || !z->handle) {
        static u32 said;
        if (PS3_LOG_FIRST(said, 4))
            fprintf(stderr, "[rsx engine] depth bounds %.4f..%.4f not applied: %s\n",
                    mn, mx, unit < 0 ? "no free texture unit" : "no depth target");
        return;
    }
    if (!z->dbz_copy || z->dbz_serial != z->depth_serial || z->dbz_w != z->w || z->dbz_h != z->h) {
        const u32 tex = g.be->depth_snapshot(g.be->user, z->handle, z->w, z->h);
        if (!tex) return;
        if (z->dbz_copy && z->dbz_copy != tex && g.be->texture_release)
            g.be->texture_release(g.be->user, z->dbz_copy);
        z->dbz_copy = tex; z->dbz_w = z->w; z->dbz_h = z->h;
        z->dbz_serial = z->depth_serial;
    }
    s_dbz.unit = (u32)unit + 1u; s_dbz.copy = z->dbz_copy;
    s_dbz.mn = mn; s_dbz.mx = mx;
}

static u64 s_pstage[5];   /* programs, masks, constants, key, lookup */
/* RSX_FP_DYNAMIC_TEX=0 bakes the texture modes into the programs again. */
static int eng_dyn_tex(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RSX_FP_DYNAMIC_TEX"); on = !(e && *e == '0'); }
    return on;
}
/* The texture-derived modes of the draw eng_pipeline_get last saw: what
 * fp_texp in the fragment constants carries when they are dynamic. */
static u32 s_tm_unnorm, s_tm_biased, s_tm_cube, s_tm_t3d;
static u64 s_tm_gamma, s_tm_signed;
static u32 s_tm_dim[RSX_DSP_NUM_TEXTURES][2];
/* 0.2.0.25: moves whenever an input of the fp_texp block may have (s_tm_* above, s_tex_sub, s_tex_reint,
 * s_tex_srgb_src, s_tex_sstore): the block is built again only then (sink_end_draw, RACACIT_TEXP_MEMO). */
static u32 s_texp_serial;
static u64 s_texp_hits, s_texp_bad;   /* RSX_ENG_STATS: blocks copied from the memo; verify mismatches */
#define PSTAGE(i) do { const u64 _n = eng_rdtsc(); s_pstage[i] += _n - _pt; _pt = _n; } while (0)
static u64 s_last_pipe_key;   /* the key eng_pipeline_get last resolved (RSX_ENG_PROBE) */
static u32 s_last_pipe_wpos_x;   /* and its eng_pipeline.wpos_x (the 2x pass's fp_texp) */

/* Fragment programs (by structural hash) that do more with WPOS than use it
 * as a texture coordinate (rsx_fp_wpos_tex_scan < 0). In the 2x pass at its
 * sample grid such a program gets the grid in its text (wpos_grid), a
 * pipeline of its own, compiled the first time; every other program keeps
 * its shipped text there. Open addressing, never emptied: a program's text
 * is a function of its structure. add 1: record; returns whether it is in. */
#define ENG_WPOS_TEXT_SLOTS 512u
static int eng_wpos_text_fp(u64 fhash, int add)
{
    static u64 set[ENG_WPOS_TEXT_SLOTS];
    static u32 n;
    if (!fhash) return 0;
    for (u32 i = (u32)(fhash ^ (fhash >> 31)) & (ENG_WPOS_TEXT_SLOTS - 1u), k = 0; k < ENG_WPOS_TEXT_SLOTS;
         i = (i + 1u) & (ENG_WPOS_TEXT_SLOTS - 1u), k++) {
        if (set[i] == fhash) return 1;
        if (!set[i]) {
            if (!add || n >= ENG_WPOS_TEXT_SLOTS * 3u / 4u) return 0;
            set[i] = fhash; n++;
            fprintf(stderr, "[msaa] fragment program %016llx uses WPOS beyond a texture coordinate:"
                            " its own text in the 2x pass (%u so far)%c", (unsigned long long)fhash, n, 10);
            return 1;
        }
    }
    return 0;
}
static int s_srgb_draw;       /* the draw eng_pipeline_get last saw packs its colour as sRGB */
static u32 eng_vs(const rsx_vertex_layout_plan* l);   /* RSX_VTX_HALF: the stride the backend sees */
/* Per thread (see rsx_draw_engine.h): the walker and the backend worker each set
 * these around their own pipeline_create calls. */
_Thread_local const rsx_prog_inputs* rsx_draw_engine_cur_prog;
_Thread_local const u8* rsx_draw_engine_cur_vp;
_Thread_local const u8* rsx_draw_engine_cur_fp;

/* The shader text eng_pipeline_get builds, from its inputs alone (the shader
 * prepare calls it again for recorded programs). The same calls in the same
 * order as before it was split out: the text must not change, it is the
 * pipeline cache's key. */
void rsx_draw_engine_gen_hlsl(const rsx_prog_inputs* in, const u8* vp_uc, const u8* fp_uc,
                              char* vs, u32 vs_size, char* ps, u32 ps_size,
                              int* vi_out, int* fi_out, u32* nconst, u32* dbz_bit_out)
{
    int vi = 1, fi = 1;
    u32 dbz_bit = 0;
    *nconst = 0;
    if (in->fixed) {
        snprintf(vs, vs_size, "%s", kEngFixedVS);
        snprintf(ps, ps_size, "%s", kEngFixedPS);
        *vi_out = vi; *fi_out = fi;
        if (dbz_bit_out) *dbz_bit_out = 0;
        return;
    }
    const int dyn_tex = in->dyn_tex != 0;
    const u32 cube_mask = in->cube_mask, vol_mask = in->vol_mask, dbz = in->dbz;
    rsx_vp_set_branch_bits(in->branch_bits);
    vi = rsx_vp_decompile_compact_ex(vp_uc, in->vp_bytes, in->vtex_mask, in->layout_mask, vs, vs_size);
    if (vi > 0 && in->ucp && rsx_vp_apply_user_clip(vs, vs_size, in->ucp) < 0) {
        vi = -1;
        static u32 said;
        if (PS3_LOG_FIRST(said, 8))
            fprintf(stderr, "[rsx engine] user clip planes 0x%06X: vertex program text not in the"
                            " decompiler's form, draw skipped\n", in->ucp);
    }
    rsx_vp_set_branch_bits(0);
    rsx_fp_shadow_mask = in->shadow_mask;
    rsx_fp_biased_mask = dyn_tex ? 0u : in->biased_mask;
    rsx_fp_gamma_mask = dyn_tex ? 0u : in->gamma_mask;
    rsx_fp_dynamic_tex = dyn_tex;
    rsx_fp_tex3d_mask = dyn_tex ? in->t3d : 0u;
    rsx_fp_srgb_out = (int)in->srgb_out;
    memcpy(rsx_fp_shadow_func, in->shadow_func, sizeof in->shadow_func);
    /* RACiT's globals-driven modes; upstream's per-call shadow/gamma/expand
     * descriptors stay off (NULL), the volume mask is upstream's. */
    fi = rsx_fp_decompile_buffered_shadow_color_expand_vol_ex(fp_uc, in->fp_bytes, in->fp_ctrl, cube_mask, vol_mask,
            NULL, NULL, NULL, ps, ps_size, nconst);
    rsx_fp_shadow_mask = 0;
    rsx_fp_biased_mask = 0;
    rsx_fp_gamma_mask = 0;
    rsx_fp_dynamic_tex = 0;
    rsx_fp_tex3d_mask = 0;
    rsx_fp_srgb_out = 0;
    if (fi > 0 && (in->wpos_grid[0] > 1u || in->wpos_grid[1] > 1u) &&
        rsx_fp_apply_wpos_grid(ps, ps_size, in->wpos_grid[0], in->wpos_grid[1]) < 0)
        fi = -1;
    if (fi > 0 && in->alpha_test &&
        rsx_fp_apply_alpha_test_buffered(ps, ps_size, in->alpha_func) < 0)
        fi = -1;
    if (fi > 0 && dbz) {
        if (rsx_fp_apply_depth_bounds(ps, ps_size, dbz - 1u) > 0) {
            dbz_bit = 1u << (dbz - 1u);   /* read with Load: no rsx_samp[] names it */
        } else {
            static u32 said;   /* drawn unbounded rather than dropped */
            if (PS3_LOG_FIRST(said, 8))
                fprintf(stderr, "[rsx engine] depth bounds not applied to a fragment program"
                                " (unexpected text)\n");
        }
    }
    if (fi > 0 && dyn_tex) {
        /* Every 2D unit scales its coordinates by fp_texp: (1,1) unless
         * it is unnormalised, whatever it is bound to this draw. */
        if (rsx_fp_apply_unnorm_scale(ps, ps_size, 0xFFFFu & ~cube_mask,
                                      NULL, cube_mask, vol_mask) < 0)
            fi = -1;
    } else if (fi > 0 && in->unnorm_mask) {
        if (rsx_fp_apply_unnorm_scale(ps, ps_size, in->unnorm_mask,
                                      (const u32 (*)[3])in->unnorm_dim, cube_mask, vol_mask) < 0)
            fi = -1;
    }
    *vi_out = vi; *fi_out = fi;
    if (dbz_bit_out) *dbz_bit_out = dbz_bit;
}

/* 0.2.0.10: 97% of the draws at 25k a frame use the pipeline of the draw before (RSX_ENG_STATS "draws
 * like the one before"). When every input of the key below is what it was then -- programs (vertex
 * upload generation and start, branch bits, fragment structure hash), shader control, the texture and
 * vertex-texture register generations the masks come from, the sRGB-write bit, target format and
 * count, input layout and render state -- that pipeline is the answer, without the masks, the key or
 * the lookup; the slot must still hold it (eviction compacts the table). The fragment constants are
 * still read whenever the program was written. RACACIT_PIPE_REUSE=0: off; =2: verify (every reuse is
 * also looked up the long way and compared, "[rsx engine] pipeline reuse"). */
/* 0.2.0.25: tgen (tex_gen_all) moves with any texture register, though the key below takes only the masks
 * derived from them: 97% of the draws used the pipeline of the one before, 87% were reused (0.2.0.23
 * RSX_ENG_STATS). The signature now holds those masks instead -- cube, 3D, vertex-texture, shadow and its
 * compare functions, and without the dynamic texture modes a hash of the unnormalised / biased / gamma
 * masks and dimensions (ndyn) -- computed incrementally before the reuse (eng_tex_masks_get).
 * RACACIT_PIPE_SIG_MASKS=0: tex_gen_all, as before. */
/* 2026-12-23, found while porting this to the PC build: four inputs of the key were not in the signature -- the
 * clip planes (SET_USER_CLIP_PLANE_CONTROL), the depth-bounds unit, the volume mask and the target's antialiasing
 * grid. A draw differing from the one before in nothing else took its pipeline: clipped by its planes, or not. */
typedef struct { u32 fixed, vp_gen, vp_start, bbits, fp_ctrl, tgen, vgen, srgb_reg, rt_fmt, rt_count, lmask, lstride, ucp, dbz, vol, aa;
                 u64 fhash; u32 cube, t3d, vtex, shadow; u64 ndyn; u8 func[16]; u64 rawk; rsx_be_render_state rs; } eng_pipe_sig;
static int s_pr_masks_on = -1;
static struct { int valid; eng_pipe_sig sig; u32 slot, handle, fixed_out; u8 loops; u64 key;
                u16 tex_used; u64 fp_hash; } s_pr;   /* tex_used, fp_hash: v130 (eng_pipeline) */
static int s_pr_on = -1;
static u64 s_pr_hits, s_pr_checked, s_pr_bad;
static u32 eng_pipeline_get_long(const rsx_vertex_layout_plan* layout,
                                 const rsx_be_render_state* rs,
                                 rsx_be_format rt_fmt, u32 rt_count, int* out_fixed,
                                 u32* out_tex_used, u64* out_fp_hash, const eng_pipe_sig* sig, int reuse_ok);
static u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,
                            const rsx_be_render_state* rs,
                            rsx_be_format rt_fmt, u32 rt_count, int* out_fixed,
                            u32* out_tex_used, u64* out_fp_hash)
{
    return eng_pipeline_get_long(layout, rs, rt_fmt, rt_count, out_fixed, out_tex_used, out_fp_hash, NULL, 1);
}
static u32 eng_pipeline_get_long(const rsx_vertex_layout_plan* layout,
                                 const rsx_be_render_state* rs,
                                 rsx_be_format rt_fmt, u32 rt_count, int* out_fixed,
                                 u32* out_tex_used, u64* out_fp_hash, const eng_pipe_sig* sig_in, int reuse_ok)
{
    u64 _pt = eng_rdtsc();
    *out_fixed = 1;
    s_cur_pipe_loops = 0;
    *out_tex_used = 0;
    *out_fp_hash = 0;
    const u8* vp_uc = NULL;
    const u8* fp_uc = NULL;
    u32 vp_instrs = 0, fp_size = 0;
    /* No resident program pair means the built-in one; see kEngFixedVS. */
    const int fixed = !eng_guest_programs(&vp_uc, &vp_instrs, &fp_uc, &fp_size);
    PSTAGE(0);

    const u32 fp_ctrl  = rsx_dsp_shader_control(&g.rsx);
    /* The fragment program's constants (whenever it was written) and its structure hash: needed by
     * the reuse below as much as by the key. (Moved up from the key in 0.2.0.10; same calls.) */
    static u32 c_serial; static int c_ok; static u64 c_fhash;
    const int fp_same = !fixed && c_ok && c_serial == s_fpc.serial && s_fpc.valid && fp_uc == s_fpc.ptr;
    /* (v113-android.41) with a shape, the constants come from its slots and the hash from it. */
    const rsx_fp_shape* const fp_shape = (!fixed && !fp_same) ? eng_fp_shape_cur(fp_uc, fp_size) : NULL;
    if (!fp_same) {
        g.fp_constants.count = 0;   /* not the 32 KB block: consumers read `count` */
        c_ok = 0;
        if (fp_shape) rsx_fp_shape_constants(fp_shape, fp_uc, &g.fp_constants);
        else if (!fixed && rsx_fp_collect_constants(fp_uc, fp_size, &g.fp_constants) < 0)
            return 0;
    }
    if (!fixed && !fp_same) {
        c_fhash = fp_shape ? fp_shape->hash : rsx_fp_structural_hash(fp_uc, fp_size, ENG_FP_HASH_SEED);
        if (!c_fhash) return 0;
        c_serial = s_fpc.serial; c_ok = s_fpc.valid && fp_uc == s_fpc.ptr;
    }
    /* The texture-derived masks change only with texture registers: kept
     * until a texture or vertex-texture register takes a new value. (0.2.0.25: before the reuse below,
     * whose signature holds them; s_tm_* are set from them on every path.) */
    static struct { int valid; u32 tgen, vgen, cube, vtex, unnorm, shadow, biased, t3d; u64 gamma, sgn, ndyn;
                    u32 dim[RSX_DSP_NUM_TEXTURES][2]; u8 func[16]; } mc;
    const int dyn_tex = eng_dyn_tex();
    if (!mc.valid || mc.tgen != g.rsx.tex_gen_all || mc.vgen != g.rsx.vtex_gen) {
        eng_tex_masks tm;
        eng_tex_masks_get(&tm);   /* 0.2.0.23: only the units whose registers moved are decoded */
        mc.cube = tm.cube;
        mc.t3d = tm.t3d & ~mc.cube;
        mc.vtex = eng_vtex_mask();
        memcpy(mc.dim, tm.dim, sizeof mc.dim);
        mc.unnorm = tm.unnorm;
        memcpy(mc.func, tm.func, sizeof mc.func);
        mc.shadow = tm.shadow;
        mc.biased = tm.biased;
        mc.gamma = tm.gamma;
        mc.sgn = tm.sgn;
        mc.ndyn = 0;
        if (!dyn_tex) {   /* what the key takes of these without the dynamic modes */
            mc.ndyn = eng_fnv1a(&mc.unnorm, sizeof mc.unnorm, 0x6E64796Eull);
            if (mc.unnorm) mc.ndyn = eng_fnv1a(mc.dim, sizeof mc.dim, mc.ndyn);
            mc.ndyn = eng_fnv1a(&mc.biased, sizeof mc.biased, mc.ndyn);
            mc.ndyn = eng_fnv1a(&mc.gamma, sizeof mc.gamma, mc.ndyn) | 1u;
        }
        mc.tgen = g.rsx.tex_gen_all; mc.vgen = g.rsx.vtex_gen; mc.valid = 1;
        s_tm_unnorm = mc.unnorm; s_tm_biased = mc.biased; s_tm_gamma = mc.gamma; s_tm_cube = mc.cube; s_tm_signed = mc.sgn;
        s_tm_t3d = dyn_tex ? mc.t3d : 0u;
        memcpy(s_tm_dim, mc.dim, sizeof s_tm_dim);
        s_texp_serial++;
    }
    PSTAGE(1);
    /* Upstream additions kept beside RACiT's masks: volumes (a backend with
     * texture_create_3d), user clip planes, emulated depth bounds. */
    const u32 vol_mask = eng_volume_mask();
    const u32 ucp = fixed ? 0 : eng_user_clip_key();
    const u32 dbz = fixed ? 0 : s_dbz.unit;   /* eng_depth_bounds_prepare: unit + 1 */
    const u32 aa_grid = eng_aa_grid();        /* used for WPOS below */
    eng_pipe_sig sig;
    if (__builtin_expect(s_pr_on < 0, 0)) {
        const char* e = getenv("RACACIT_PIPE_REUSE");
        s_pr_on = !e ? 1 : *e == '0' ? 0 : *e == '2' ? 2 : 1;
        fprintf(stderr, "[rsx engine] pipeline reuse between draws: %s%c", s_pr_on == 2 ? "verify" : s_pr_on ? "on" : "off", 10);
        e = getenv("RACACIT_PIPE_SIG_MASKS"); s_pr_masks_on = !(e && *e == '0');
    }
    if (s_pr_on && !sig_in) {
        memset(&sig, 0, sizeof sig);
        sig.fixed = (u32)fixed; sig.vp_gen = g.vp_cache_gen; sig.vp_start = g.vp_cache_start;
        sig.bbits = rsx_dsp_reg(&g.rsx, 0x1FF8u); sig.fp_ctrl = fp_ctrl; sig.vgen = g.rsx.vtex_gen;
        if (s_pr_masks_on) {
            sig.cube = mc.cube; sig.t3d = mc.t3d; sig.vtex = mc.vtex; sig.shadow = mc.shadow; sig.ndyn = mc.ndyn;
            memcpy(sig.func, mc.func, sizeof sig.func);
        } else sig.tgen = g.rsx.tex_gen_all;
        sig.srgb_reg = rsx_dsp_reg(&g.rsx, 0x1FECu); sig.rt_fmt = (u32)rt_fmt; sig.rt_count = rt_count;
        sig.ucp = ucp; sig.dbz = dbz; sig.vol = vol_mask; sig.aa = aa_grid;
        sig.lmask = layout->mask; sig.lstride = layout->stride; sig.fhash = fixed ? 0u : c_fhash; sig.rs = *rs;
        if (layout->raw)
            sig.rawk = eng_fnv1a(layout->raw_stride, layout->count * sizeof layout->raw_stride[0],
                                 eng_fnv1a(layout->raw_code, layout->count, 0x726177ull)) | 1u;
        if (reuse_ok && s_pr.valid && !memcmp(&sig, &s_pr.sig, sizeof sig) && s_pr.slot < g.n_pipelines &&
            g.pipelines[s_pr.slot].key == s_pr.key && g.pipelines[s_pr.slot].handle == s_pr.handle) {
            if (__builtin_expect(s_pr_on == 2, 0)) {
                int fx = 1;
                const u32 h = eng_pipeline_get_long(layout, rs, rt_fmt, rt_count, &fx, out_tex_used, out_fp_hash, &sig, 0);
                s_pr_checked++;
                if (h != s_pr.handle || (u32)fx != s_pr.fixed_out || s_cur_pipe_loops != s_pr.loops) {
                    if (s_pr_bad++ < 8)
                        fprintf(stderr, "[rsx engine] pipeline reuse MISMATCH frame %u: %u vs %u (fixed %d vs %u)%c",
                                g.frames, h, s_pr.handle, fx, s_pr.fixed_out, 10);
                }
                *out_fixed = fx;
                return h;   /* verify: the long answer is the one used */
            }
            g.pipelines[s_pr.slot].used = g.frames;
            s_last_pipe_key = s_pr.key;
            *out_fixed = (int)s_pr.fixed_out;
            s_cur_pipe_loops = s_pr.loops;
            *out_tex_used = s_pr.tex_used; *out_fp_hash = s_pr.fp_hash;
            s_pr_hits++;
            return s_pr.handle;
        }
    }
    const u32 cube_mask = mc.cube;
    const u32 vtex_mask = mc.vtex;
    u32 unnorm_dim[RSX_DSP_NUM_TEXTURES][2];
    memcpy(unnorm_dim, mc.dim, sizeof unnorm_dim);
    const u32 unnorm_mask = mc.unnorm;
    u8 shadow_func[16];
    memcpy(shadow_func, mc.func, sizeof shadow_func);
    const u32 shadow_mask = mc.shadow;
    const u32 biased_mask = mc.biased;
    const u64 gamma_mask = mc.gamma;
    /* SET_SHADER_PACKER (0x1FEC) bit 0: colour outputs are written as sRGB
     * (the RSX's sRGB-write, libgcm's fragment program gamma). A Crack in
     * Time sets it for its colour passes and clears it for the G-buffer, and
     * reads the colour back through gamma-flagged texture units, so the two
     * halves only work together. RSX_FP_SRGB_OUT=0 disables it. */
    static int s_srgb_env = -1;
    if (s_srgb_env < 0) { const char* e = getenv("RSX_FP_SRGB_OUT"); s_srgb_env = !(e && *e == '0'); }
    /* As RPCS3 has it: only 8-bit targets are packed as sRGB, and never a
     * program exporting 32-bit registers (SHADER_CONTROL 0x40) -- A Crack in
     * Time's depth-to-colour copy, whose bytes are depth, not colour. */
    const int srgb_out = s_srgb_env && (rsx_dsp_reg(&g.rsx, 0x1FECu) & 1u) &&
                         rt_fmt == RSX_BE_FMT_R8G8B8A8 && !(fp_ctrl & 0x40u) ? 1 : 0;
    s_srgb_draw = srgb_out;
    PSTAGE(1);
    /* (the fragment constants and structure hash: above, before the reuse) */
    PSTAGE(2);

    /* An antialiased target is held at its sample grid (eng_aa_grid); WPOS
     * must still count pixels. Rows: fp_alpha.y, for every program. The 2x
     * pass's columns: fp_texp for a program that reads WPOS only as a texture
     * coordinate, else the grid in the program's text (rsx_fp_apply_wpos_grid),
     * decided below once the structural hash is known (eng_wpos_text_fp). */
    const int aa_wide = ENG_AA_X(aa_grid) > ENG_AA_Y(aa_grid);
    u32 wpos_grid[2] = { 1u, 1u };
    int wpos_scaled = 0;

    /* Identity: the vertex program's own bytes, the fragment program's
     * STRUCTURE (its inline constants are hoisted into the buffered block, so
     * a constant change must not be a new pipeline), the export-width bit of
     * SHADER_CONTROL, the cube and vertex-texture masks, the input layout,
     * and the structural render state. */
    u64 key = 1469598103934665603ull;
    u32 branch_bits = 0;
    if (fixed) {
        static const u32 fixed_tag = 0x4E464958u;   /* "XIFN" */
        key = eng_fnv1a(&fixed_tag, sizeof fixed_tag, key);
    } else {
        if (!g.vp_cache_hash) {
            g.vp_cache_hash = eng_fnv1a(vp_uc, vp_instrs * 16u, 1469598103934665603ull) | 1u;
            g.vp_uses_bbits = rsx_vp_uses_branch_bits(vp_uc, vp_instrs * 16u);
        }
        key = eng_fnv1a(&g.vp_cache_hash, sizeof g.vp_cache_hash, key);
        if (g.vp_uses_bbits) {
            branch_bits = rsx_dsp_reg(&g.rsx, 0x1FF8u);     /* TRANSFORM_BRANCH_BITS */
            key = eng_fnv1a(&branch_bits, sizeof branch_bits, key ^ 0xB8B8ull);
        }
        key = eng_fnv1a(&c_fhash, sizeof c_fhash, key);
        const u32 fp_ctrl_key = fp_ctrl & 0x4Eu;   /* export width + depth export */
        key = eng_fnv1a(&fp_ctrl_key, sizeof fp_ctrl_key, key);
        key = eng_fnv1a(&cube_mask, sizeof cube_mask, key);
        if (vol_mask) key = eng_fnv1a(&vol_mask, sizeof vol_mask, key);
        key = eng_fnv1a(&vtex_mask, sizeof vtex_mask, key);
        if (ucp) key = eng_fnv1a(&ucp, sizeof ucp, key);
        if (dbz) { const u32 tag = 0x5A424400u | dbz; key = eng_fnv1a(&tag, sizeof tag, key); }
        if (aa_wide && eng_wpos_text_fp(c_fhash, 0)) {
            wpos_scaled = 1;
            wpos_grid[0] = ENG_AA_X(aa_grid); wpos_grid[1] = ENG_AA_Y(aa_grid);
        }
        if (wpos_scaled) key = eng_fnv1a(wpos_grid, sizeof wpos_grid, key);
        if (dyn_tex) {
            static const u32 dyn_tag = 0x44594E54u;   /* "TNYD": a different program text */
            key = eng_fnv1a(&dyn_tag, sizeof dyn_tag, key);
            if (mc.t3d) key = eng_fnv1a(&mc.t3d, sizeof mc.t3d, key ^ 0x3D3Dull);
        } else {
            if (unnorm_mask) {
                key = eng_fnv1a(&unnorm_mask, sizeof unnorm_mask, key);
                key = eng_fnv1a(unnorm_dim, sizeof unnorm_dim, key);
            }
            if (biased_mask) key = eng_fnv1a(&biased_mask, sizeof biased_mask, key ^ 0xB1A5ull);
            if (gamma_mask) key = eng_fnv1a(&gamma_mask, sizeof gamma_mask, key ^ 0x6A33ull);
        }
        if (srgb_out) key = eng_fnv1a(&srgb_out, sizeof srgb_out, key ^ 0x5267ull);
        if (shadow_mask) {
            key = eng_fnv1a(&shadow_mask, sizeof shadow_mask, key);
            key = eng_fnv1a(shadow_func, sizeof shadow_func, key);
        }
    }
    key = eng_fnv1a(&layout->mask, sizeof layout->mask, key);
    key = eng_fnv1a(&layout->stride, sizeof layout->stride, key);
    if (layout->raw) {   /* 0.2.0.29: a raw layout is another vertex program and vertex input */
        key = eng_fnv1a(layout->raw_code, layout->count, key ^ 0x726177ull);
        key = eng_fnv1a(layout->raw_stride, layout->count * sizeof layout->raw_stride[0], key);
    }
    key = eng_fnv1a(&rt_fmt, sizeof rt_fmt, key);
    /* How many colour attachments the pass will have is pipeline identity:
     * a host API matches the two against each other. */
    key = eng_fnv1a(&rt_count, sizeof rt_count, key);
    key = rsx_draw_engine_hash_render_state(rs, key);

    PSTAGE(3);
    /* Open-addressed index (RACiT; rebuilt by eng_pipeline_evict). */
    for (u32 h = (u32)(key ^ (key >> 29)) & (ENG_PIPE_INDEX - 1u);; h = (h + 1u) & (ENG_PIPE_INDEX - 1u)) {
        const u32 slot = g.pipe_index[h];
        if (!slot) break;
        if (g.pipelines[slot - 1u].key == key) {
            PSTAGE(4);
            g.pipelines[slot - 1u].used = g.frames;
            s_last_pipe_key = key;
            s_last_pipe_wpos_x = g.pipelines[slot - 1u].wpos_x;
            *out_fixed = g.pipelines[slot - 1u].fixed;
            *out_tex_used = g.pipelines[slot - 1u].tex_used;
            *out_fp_hash = g.pipelines[slot - 1u].fp_hash;
            s_cur_pipe_loops = g.pipelines[slot - 1u].loops;
            if (s_pr_on && !sig_in) {   /* the answer for the next draw with these inputs */
                s_pr.sig = sig; s_pr.slot = slot - 1u; s_pr.handle = g.pipelines[slot - 1u].handle;
                s_pr.fixed_out = (u32)g.pipelines[slot - 1u].fixed; s_pr.loops = g.pipelines[slot - 1u].loops;
                s_pr.tex_used = g.pipelines[slot - 1u].tex_used; s_pr.fp_hash = g.pipelines[slot - 1u].fp_hash;
                s_pr.key = key; s_pr.valid = 1;
            }
            return g.pipelines[slot - 1u].handle;
        }
    }
    if (g.n_pipelines >= ENG_MAX_PIPELINES && !eng_pipeline_evict()) return 0;

    u32 handle = 0;
    int vi = 1, fi = 1;
    u32 nconst = 0;
    u32 dbz_bit = 0;
    const u64 hp0_ = eng_hf_tsc();
    static rsx_prog_inputs pin;
    memset(&pin, 0, sizeof pin);
    pin.version = RSX_PROG_INPUTS_VERSION;
    pin.fixed = fixed ? 1u : 0u;
    if (!fixed) {
        pin.vp_bytes = vp_instrs * 16u; pin.fp_bytes = fp_size;
        pin.vtex_mask = vtex_mask; pin.layout_mask = layout->mask; pin.branch_bits = branch_bits;
        pin.fp_ctrl = fp_ctrl; pin.cube_mask = cube_mask; pin.shadow_mask = shadow_mask;
        pin.biased_mask = biased_mask; pin.dyn_tex = dyn_tex ? 1u : 0u; pin.t3d = mc.t3d;
        pin.srgb_out = srgb_out ? 1u : 0u; pin.gamma_mask = gamma_mask;
        pin.alpha_test = rs->alpha_test_enable ? 1u : 0u; pin.alpha_func = rs->alpha_func;
        pin.unnorm_mask = unnorm_mask;
        for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
            pin.unnorm_dim[u][0] = unnorm_dim[u][0]; pin.unnorm_dim[u][1] = unnorm_dim[u][1];
            pin.unnorm_dim[u][2] = 1u;
            if (!dyn_tex && (unnorm_mask & (1u << u))) {
                rsx_dsp_texture t3;
                rsx_dsp_get_texture(&g.rsx, u, &t3);
                pin.unnorm_dim[u][2] = t3.depth ? t3.depth : 1u;
            }
        }
        memcpy(pin.shadow_func, shadow_func, sizeof pin.shadow_func);
        pin.vol_mask = vol_mask; pin.ucp = ucp; pin.dbz = dbz;
        if (wpos_scaled) { pin.wpos_grid[0] = wpos_grid[0]; pin.wpos_grid[1] = wpos_grid[1]; }
    }
    if (layout->raw && !fixed)   /* 0.2.0.29: the vertex program decodes its raw inputs (by attribute) */
        for (u32 s_ = 0; s_ < layout->count; s_++) rsx_vp_raw_code[layout->attrs[s_] & 15u] = layout->raw_code[s_];
    rsx_draw_engine_gen_hlsl(&pin, vp_uc, fp_uc, s_vs_hlsl, sizeof s_vs_hlsl,
                             s_ps_hlsl, sizeof s_ps_hlsl, &vi, &fi, &nconst, &dbz_bit);
    memset(rsx_vp_raw_code, 0, sizeof rsx_vp_raw_code);
    const u8 pipe_loops = (u8)(!fixed && vi > 0 && rsx_vp_last_loops);
    if (!fixed && fi > 0 && nconst != g.fp_constants.count) fi = -1;
    /* RSX_FP_DEBUG_KEY=<hex pipeline key>: that pipeline's fragment program
     * returns its inputs instead of its colour, in 24-pixel screen stripes:
     * TEXCOORD1.xy (fract), unit 0 sampled there (rgb), COLOR0.rgb, and
     * (TEXCOORD0.w, COLOR0.a, unit 0 alpha). Which input breaks a draw, in
     * one picture. */
    static u64 s_dk = 1;
    int od_used = 0;
    {
      static u64 s_dkl[32]; static int s_ndk;
      if (s_dk == 1) { const char* k = getenv("RSX_FP_DEBUG_KEY"); s_dk = 0;
                       for (const char* q = k; q && *q && s_ndk < 32; ) { char* e; const u64 v = strtoull(q, &e, 16);
                           if (e == q) break; s_dkl[s_ndk++] = v; s_dk = v; q = (*e == ',') ? e + 1 : e; } }
      int dk_hit = 0; for (int i = 0; i < s_ndk; i++) if (s_dkl[i] == key) dk_hit = 1;
      if (s_dk && dk_hit && fi > 0) {
          char* at = NULL;
          for (char* q = strstr(s_ps_hlsl, "return _rsx_out;"); q; q = strstr(q + 1, "return _rsx_out;")) at = q;
          static const char dbg[] =
              "{ uint _st = ((uint)(input.position.x / 24.0)) % 4u;\n"
              "  float4 _t = rsx_tex[0].Sample(rsx_samp[0], input.tc1.xy);\n"
              "  _rsx_out = _st == 0u ? float4(frac(input.tc1.xy), 0.0, 1.0) : _st == 1u ? float4(_t.rgb, 1.0) :\n"
              "             _st == 2u ? float4(input.col0.rgb, 1.0) : float4(input.tc0.w, input.col0.a, _t.a, 1.0); }\n";
          const size_t used = strlen(s_ps_hlsl), dl = sizeof dbg - 1;
          if (at && used + dl + 1 < sizeof s_ps_hlsl) {
              memmove(at + dl, at, used - (size_t)(at - s_ps_hlsl) + 1);
              memcpy(at, dbg, dl);
              fprintf(stderr, "[rsx engine] RSX_FP_DEBUG_KEY: pipeline %016llx shows its inputs%c", (unsigned long long)key, 10);
          }
      } }
    /* RSX_ENG_PIPE_LIMIT=<n>: pipelines created after the n-th are treated as
     * failed (their draws dropped, and logged below) -- to bisect which pass
     * breaks a picture. RSX_ENG_PIPE_ONLYSKIP=<n> drops just the n-th. */
    static long s_plimit = -2, s_pskip = -2;
    if (s_plimit == -2) { const char* e = getenv("RSX_ENG_PIPE_LIMIT"); s_plimit = e ? atol(e) : -1;
                          const char* k = getenv("RSX_ENG_PIPE_ONLYSKIP"); s_pskip = k ? atol(k) : -1; }
    /* RSX_ENG_PIPE_SKIPFILE=<file>: drop the pipelines whose keys (hex, one
     * per line, as the log prints them) are listed. Creation order changes
     * from run to run; the key does not. */
    static u64 s_skip[512]; static int s_nskip = -1;
    if (s_nskip < 0) {
        s_nskip = 0;
        const char* sf = getenv("RSX_ENG_PIPE_SKIPFILE");
        FILE* f = (sf && *sf) ? fopen(sf, "r") : NULL;
        if (f) { char ln[64];
                 while (s_nskip < 512 && fgets(ln, sizeof ln, f)) {
                     u64 k = strtoull(ln, 0, 16); if (k) s_skip[s_nskip++] = k; }
                 fclose(f); }
    }
    int key_drop = 0;
    for (int i = 0; i < s_nskip; i++) if (s_skip[i] == key) { key_drop = 1; break; }
    const int dbg_drop = (s_plimit >= 0 && (long)g.n_pipelines >= s_plimit) ||
                         (s_pskip >= 0 && (long)g.n_pipelines == s_pskip) || key_drop;
    /* RSX_ENG_PS_OVERRIDE=<dir>: <dir>/<key>_ps.hlsl, when it exists, is
     * compiled instead of the translated pixel shader of that pipeline -- an
     * edited RSX_ENG_HLSL_DUMP file, to test which term of a shader breaks a
     * picture without changing the translator. */
    { static const char* od = (const char*)-1;
      if (od == (const char*)-1) od = getenv("RSX_ENG_PS_OVERRIDE");
      if (od && *od && fi > 0) {
          char path[1024]; snprintf(path, sizeof path, "%s/%016llx_ps.hlsl", od, (unsigned long long)key);
          FILE* f = fopen(path, "rb");
          if (f) { const size_t n = fread(s_ps_hlsl, 1, sizeof s_ps_hlsl - 1, f); fclose(f); s_ps_hlsl[n] = 0; od_used = 1;
                   fprintf(stderr, "[rsx engine] RSX_ENG_PS_OVERRIDE: pipeline %016llx uses %s (%u bytes)%c",
                           (unsigned long long)key, path, (unsigned)n, 10); } } }
    if (vi > 0 && fi > 0 && !dbg_drop) {
        /* What the text came from, for the backend's program record -- not
         * when a debug override changed the text. */
        const int plain = !s_dk && !od_used && !layout->raw;   /* raw (0.2.0.29): not recorded for the shader prepare */
        rsx_draw_engine_cur_prog = plain ? &pin : NULL;
        rsx_draw_engine_cur_vp = fixed ? NULL : vp_uc;
        rsx_draw_engine_cur_fp = fixed ? NULL : fp_uc;
        handle = g.be->pipeline_create(g.be->user, s_vs_hlsl, s_ps_hlsl, rs,
                                       layout, eng_vs(layout), rt_fmt, rt_count);
        rsx_draw_engine_cur_prog = NULL; rsx_draw_engine_cur_vp = rsx_draw_engine_cur_fp = NULL;
    }
    const u64 fp_hash = fixed ? 0 : eng_fp_debug_hash(fp_uc, fp_size);
    /* RSX_ENGINE_SHADER_DUMP=<existing dir>: each new pipeline's two programs
     * as <dir>/pipe<handle>.vs.hlsl and .ps.hlsl, the handle being the one
     * RSX_ENGINE_PASS_DUMP's index names, and a guest fragment program's own
     * ucode as .fp.bin with its address and debug hash (the value
     * RSX_FP_DEBUG, RSX_ENGINE_SKIP_FP and RSX_ENGINE_REGDUMP_FP take) in
     * .fp.txt. A failed pipeline is pipe0. */
    {
        const char* dir = getenv("RSX_ENGINE_SHADER_DUMP");
        if (dir && *dir) {
            char path[1024];
            FILE* f;
            snprintf(path, sizeof path, "%s/pipe%u.vs.hlsl", dir, handle);
            if ((f = fopen(path, "w"))) { fputs(s_vs_hlsl, f); fclose(f); }
            snprintf(path, sizeof path, "%s/pipe%u.ps.hlsl", dir, handle);
            if ((f = fopen(path, "w"))) { fputs(s_ps_hlsl, f); fclose(f); }
            if (!fixed && fp_uc && fp_size) {
                u32 fp_loc = 0;
                const u32 fp_off = rsx_dsp_fragment_program(&g.rsx, &fp_loc);
                snprintf(path, sizeof path, "%s/pipe%u.fp.bin", dir, handle);
                if ((f = fopen(path, "wb"))) { fwrite(fp_uc, 1, fp_size, f); fclose(f); }
                snprintf(path, sizeof path, "%s/pipe%u.fp.txt", dir, handle);
                if ((f = fopen(path, "w"))) {
                    fprintf(f, "location %u offset 0x%08X size %u ctrl 0x%08X\n"
                               "fp %016llx\n",
                            fp_loc, fp_off, fp_size, fp_ctrl,
                            (unsigned long long)fp_hash);
                    fclose(f);
                }
            }
        }
    }
    s_hf.pipes++; s_hf.pipe_cyc += eng_hf_tsc() - hp0_;
    /* The first 32 pipelines, and every failure (its own cap): a failed pair
     * drops every draw that uses it, silently, for the rest of the run -- in
     * A Crack in Time the level's resolve/composite passes, so the scene was
     * rendered and never reached the display. */
    { static u32 logs = 0, fails = 0;
      if (logs < 32 || (!handle && fails < 64)) {
        logs++; if (!handle) fails++;
        fprintf(stderr, "[rsx engine] pipeline #%u %016llx: %s vp %d (%u instrs), fp %d (%u bytes, ctrl 0x%X),"
                        " %u/%u constants, rt fmt %d x%u, vtx mask 0x%X stride %u -> %s\n",
                g.n_pipelines, (unsigned long long)key, fixed ? "built-in" : "guest",
                vi, vp_instrs, fi, fp_size, fp_ctrl, nconst, g.fp_constants.count,
                (int)rt_fmt, rt_count, (unsigned)layout->mask, (unsigned)layout->stride,
                handle ? "ok" : "FAILED (draw dropped)"); } }
    /* RSX_ENG_PIPE_LOG=1: every pipeline built, with each part of its key, to
     * see which part keeps producing new ones. */
    { static int pl = -1; if (pl < 0) { const char* e = getenv("RSX_ENG_PIPE_LOG"); pl = e && *e && *e != '0'; }
      if (pl) {
        char dims[160]; int dn = 0; dims[0] = 0;
        for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES && dn < 140; u++)
            if (unnorm_mask & (1u << u)) dn += snprintf(dims + dn, sizeof dims - dn, " %u:%ux%u", u, unnorm_dim[u][0], unnorm_dim[u][1]);
        u32 sf = 0; for (u32 u = 0; u < 16; u++) if (shadow_mask & (1u << u)) sf = sf * 8u + shadow_func[u];
        fprintf(stderr, "[pipe+] rsf at%u/%X bl%u %X/%X/%X/%X/%X/%X z%u/%u/%X cu%u/%X/%X cm%X st%u/%u %X %X/%X %X/%X/%X b%X/%X/%X/%X%c",
                rs->alpha_test_enable, rs->alpha_func, rs->blend_enable, rs->sf_rgb, rs->df_rgb, rs->sf_a, rs->df_a,
                rs->eq_rgb, rs->eq_a, rs->depth_test, rs->depth_write, rs->depth_func, rs->cull_enable, rs->cull_face,
                rs->front_face, rs->color_mask, rs->stencil_enable, rs->stencil_two_sided, rs->s_func, rs->s_func_mask,
                rs->s_write_mask, rs->s_fail, rs->s_zfail, rs->s_zpass, rs->bs_func, rs->bs_fail, rs->bs_zfail, rs->bs_zpass, 10);
        fprintf(stderr, "[pipe+] #%u %016llx vp %016llx bb %08X fp %016llx ctl %X cube %X vtex %X un %X%s sh %X/%X bi %X ga %llX srgb %d lay %X/%u rt %d x%u rs %016llx %s%c",
                g.n_pipelines, (unsigned long long)key, (unsigned long long)(fixed ? 0 : g.vp_cache_hash), branch_bits,
                (unsigned long long)(fixed ? 0 : c_fhash), fp_ctrl & 0x4Eu, cube_mask, vtex_mask, unnorm_mask, dims,
                shadow_mask, sf, biased_mask, (unsigned long long)gamma_mask, srgb_out,
                (unsigned)layout->mask, (unsigned)layout->stride, (int)rt_fmt, rt_count,
                (unsigned long long)rsx_draw_engine_hash_render_state(rs, 1469598103934665603ull),
                handle ? "ok" : "FAILED", 10);
      } }

    /* RSX_ENG_HLSL_DUMP=<dir>: the shaders of every pipeline built, as
     * p<index>_<key>_vs/_ps.hlsl, to read what a traced draw ran. */
    { static const char* hd = (const char*)-1; static u32 nd = 0;
      if (hd == (const char*)-1) hd = getenv("RSX_ENG_HLSL_DUMP");
      if (hd && *hd && nd < 4000) {
          nd++;
          char path[1024];
          snprintf(path, sizeof path, "%s/p%04u_%016llx_ps.hlsl", hd, g.n_pipelines, (unsigned long long)key);
          FILE* f = fopen(path, "wb"); if (f) { fprintf(f, "// ctrl 0x%08X%c", fp_ctrl, 10); fputs(s_ps_hlsl, f); fclose(f); }
          snprintf(path, sizeof path, "%s/p%04u_%016llx_vs.hlsl", hd, g.n_pipelines, (unsigned long long)key);
          f = fopen(path, "wb"); if (f) { fputs(s_vs_hlsl, f); fclose(f); }
      } }
    for (u32 h = (u32)(key ^ (key >> 29)) & (ENG_PIPE_INDEX - 1u);; h = (h + 1u) & (ENG_PIPE_INDEX - 1u))
        if (!g.pipe_index[h]) { g.pipe_index[h] = g.n_pipelines + 1u; break; }
    s_last_pipe_key = key;
    g.pipelines[g.n_pipelines].key = key;
    g.pipelines[g.n_pipelines].fp_hash = fp_hash;
    g.pipelines[g.n_pipelines].handle = handle;
    g.pipelines[g.n_pipelines].fixed = (u8)fixed;
    g.pipelines[g.n_pipelines].loops = pipe_loops;
    g.pipelines[g.n_pipelines].tex_used =
        (u16)(fixed ? 0xFFFFu : (eng_sampled_units(s_ps_hlsl) | dbz_bit));
    *out_tex_used = g.pipelines[g.n_pipelines].tex_used;
    *out_fp_hash = fp_hash;
    g.pipelines[g.n_pipelines].used = g.frames;
    /* Which units read at WPOS, for the 2x pass's fp_texp (sink_end). Read
     * off the text, which it does not change. A program with the grid in its
     * text already counts pixels: nothing to scale. */
    { u32 wx = 0;
      if (!fixed && fi > 0 && !wpos_scaled && rsx_fp_wpos_tex_scan(s_ps_hlsl, &wx) < 0) {
          wx = 0;
          eng_wpos_text_fp(c_fhash, 1);
      }
      g.pipelines[g.n_pipelines].wpos_x = wx;
      s_last_pipe_wpos_x = wx; }
    g.n_pipelines++;
    *out_fixed = fixed;
    s_cur_pipe_loops = pipe_loops;
    return handle;
}

/* [vp-loop] (see s_lpf): this draw's loop constants, from the block the GPU gets (g.vp_cb). */
static void eng_loop_probe(void)
{
    const float* c = (const float*)g.vp_cb;
    const float y = c[80 * 4 + 1], z = c[80 * 4 + 2], step = c[398 * 4 + 0], start = c[399 * 4 + 1];
    float rounds; int odd = 0;
    if (!__builtin_isfinite(y) || !__builtin_isfinite(z) || !__builtin_isfinite(step) || !__builtin_isfinite(start)) {
        rounds = 1e30f; odd = 1;
    } else if ((y >= start || z > start) && step <= 0.0f) {
        rounds = 1e30f; odd = 1;
    } else {
        const float q1 = y >= start ? (y - start) / step : -1.0f;   /* while i <= y */
        const float q2 = z > start ? (z - start) / step : 0.0f;     /* while i < z */
        if (q1 > 1e6f || q2 > 1e6f) { rounds = 1e30f; odd = 1; }
        else {
            const float n1 = q1 >= 0.0f ? (float)(int)q1 + 1.0f : 0.0f;
            const float n2 = (float)(int)q2 + ((float)(int)q2 < q2 ? 1.0f : 0.0f);
            rounds = n1 + n2;
            if (rounds > 64.0f) odd = 1;
        }
    }
    eng_loop_frame* f = &s_lpf[g.frames & 3u];
    if (f->frame != g.frames || !f->draws) {
        memset(f, 0, sizeof *f);
        f->frame = g.frames; f->min_step = step; f->max_y = y; f->max_z = z; f->min_start = start; f->max_rounds = rounds;
    }
    f->draws++;
    if (step < f->min_step) f->min_step = step;
    if (y > f->max_y) f->max_y = y;
    if (z > f->max_z) f->max_z = z;
    if (start < f->min_start) f->min_start = start;
    if (rounds > f->max_rounds) f->max_rounds = rounds;
    if (odd) {
        f->odd++;
        static u32 n;
        n++;
        if (n <= 16 || (n & (n - 1)) == 0)
            fprintf(stderr, "[vp-loop] frame %u pipeline %016llx: c[80].y %g .z %g, step c[398].x %g, start c[399].y %g -> %s%g rounds (%u such draws so far)%c",
                    g.frames, (unsigned long long)s_last_pipe_key, y, z, step, start,
                    rounds >= 1e30f ? "unbounded, " : "", rounds >= 1e30f ? 0.0f : rounds, n, 10);
    }
}

/* ---- draw accumulation --------------------------------------------------- */

static void dc_reset(void)
{
    dc.n_arr = dc.n_idx = dc.n_packets = 0;
    dc.n_refs = dc.n_source_refs = dc.n_verts = dc.n_cuts = 0;
    dc.refs_remapped = 0;
    dc.raw_want = dc.raw = 0;
    dc.fetch_ok = 1;
    dc.inl = NULL;
    dc.inl_bytes = 0;
    dc.n_immediate = 0;
}

static int dc_push_ref(u32 vertex_id, u32 base_index)
{
    if (dc.n_refs >= dc.cap_refs) {
        const u32 next = dc.cap_refs ? dc.cap_refs * 2u : 4096u;
        rsx_vertex_ref* r = (rsx_vertex_ref*)realloc(dc.refs,
                                                     (size_t)next * sizeof(*r));
        if (!r) return 0;
        dc.refs = r;
        dc.cap_refs = next;
    }
    dc.refs[dc.n_refs].vertex_id = vertex_id;
    dc.refs[dc.n_refs].base_index = base_index;
    dc.n_refs++;
    return 1;
}

/* Room for `more` references past dc.n_refs, grown as dc_push_ref grows. */
static int dc_reserve_refs(u32 more)
{
    const u64 want = (u64)dc.n_refs + more;
    if (want <= dc.cap_refs) return 1;
    if (want > 0xFFFFFFFFull) return 0;
    u64 next = dc.cap_refs ? dc.cap_refs : 4096u;
    while (next < want) next *= 2u;
    if (next > 0xFFFFFFFFull) next = want;
    rsx_vertex_ref* r = (rsx_vertex_ref*)realloc(dc.refs, (size_t)next * sizeof(*r));
    if (!r) return 0;
    dc.refs = r;
    dc.cap_refs = (u32)next;
    return 1;
}

/* A run of big-endian indices appended as references in one pass: the
 * capacity is reserved up front and the loop works on locals, which the
 * per-index dc_push_ref (reloading dc after every store) could not. A
 * restart sentinel still cuts the strip where it stands. */
static int dc_push_index_run(const u8* run, u32 count, int is_u32, u32 base_index,
                             int restart_en, u32 restart_val)
{
    if (!dc_reserve_refs(count)) return 0;
    rsx_vertex_ref* out = dc.refs;
    u32 n = dc.n_refs;
    if (is_u32) {
        for (u32 i = 0; i < count; i++) {
            const u8* p = run + (size_t)i * 4u;
            const u32 index = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
            if (restart_en && index == restart_val) {
                dc.n_refs = n;
                if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts, n)) return 0;
                continue;
            }
            out[n].vertex_id = index; out[n].base_index = base_index; n++;
        }
    } else if (!restart_en) {
        for (u32 i = 0; i < count; i++) {
            out[n + i].vertex_id = (u32)((run[2u * i] << 8) | run[2u * i + 1u]);
            out[n + i].base_index = base_index;
        }
        n += count;
    } else {
        for (u32 i = 0; i < count; i++) {
            const u32 index = (u32)((run[2u * i] << 8) | run[2u * i + 1u]);
            if (index == restart_val) {
                dc.n_refs = n;
                if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts, n)) return 0;
                continue;
            }
            out[n].vertex_id = index; out[n].base_index = base_index; n++;
        }
    }
    dc.n_refs = n;
    return 1;
}

static int dc_reserve_verts(u64 bytes)
{
    if (bytes <= dc.verts_cap) return 1;
    u64 next = dc.verts_cap ? dc.verts_cap : (1u << 20);
    while (next < bytes) next *= 2u;
    u8* v = (u8*)realloc(dc.verts, (size_t)next);
    if (!v) return 0;
    dc.verts = v;
    dc.verts_cap = next;
    return 1;
}

static int dc_reserve_indices(u32 count)
{
    if (count <= g.index_cap) return 1;
    u32 next = g.index_cap ? g.index_cap : 4096u;
    while (next < count) next *= 2u;
    u32* p = (u32*)realloc(g.indices, (size_t)next * sizeof(u32));
    if (!p) return 0;
    g.indices = p;
    g.index_cap = next;
    return 1;
}

/* Turn this group's batches into a reference list, recording a CUT rather
 * than fetching a phantom vertex wherever the restart sentinel appears, then
 * collapse repeated references and fetch each unique vertex once.
 * rsx_live_draw.c's fetch_batches_hoisted (4165-4292). */
/* ---- RSX_VTX_HALF=1 (v121-android.60, an experiment) -------------------------
 * Every converted vertex is one float4 per input slot (16 B a slot: 160 B for the
 * 10-slot uber programs), read by the GPU twice on a tiler (binning and drawing).
 * With the switch on, slot 0 (the position) stays float4 and every other slot is
 * packed to half4 right after conversion (in place: 8 B a slot), and the backend
 * reads those slots as R16G16B16A16_SFLOAT. The packed stride is 16 + 8 * (slots - 1). */
static int eng_vtx_half(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RSX_VTX_HALF"); on = e && *e == '1'; }
    return on;
}
static u32 eng_vs(const rsx_vertex_layout_plan* l)
{
    if (l->raw) return 16u;   /* 0.2.0.29: a raw draw's bytes are counted in 16s (eng_raw_build) */
    return (eng_vtx_half() && l->count > 1u && l->stride == 16u * l->count) ? 16u + 8u * (l->count - 1u) : l->stride;
}
static void eng_vpack(u8* v, u32 n, const rsx_vertex_layout_plan* l)
{
    const u32 cs = eng_vs(l), os = l->stride;
    if (cs == os) return;
    for (u32 i = 0; i < n; i++) {
        const u8* src = v + (size_t)i * os;
        u8* dst = v + (size_t)i * cs;
        float tmp[4];
        memcpy(tmp, src, 16); memcpy(dst, tmp, 16);
        for (u32 s = 1; s < l->count; s++) {
            memcpy(tmp, src + 16u * s, 16);
            _Float16 h[4] = { (_Float16)tmp[0], (_Float16)tmp[1], (_Float16)tmp[2], (_Float16)tmp[3] };
            memcpy(dst + 16u + 8u * (s - 1u), h, 8);
        }
    }
}

/* ---- RACACIT_VTX_RAW=1 (0.2.0.29, off by default): the GPU decodes the guest's vertex bytes ------
 * A draw converted on a miss had every attribute of every unique vertex turned into a float4 here
 * (rsx_vertex_fetch_many), its references deduplicated (rsx_vertex_remap_build) and the result -- 2-4
 * times the guest bytes -- copied into the backend's queue: 13% of the walker at the galacton_ship
 * spawn view, mostly geometry the title writes every frame. With the switch, such a draw instead
 * carries the guest bytes of its element span as they are (each merged guest range copied from 16 bytes
 * below its start, so the copy keeps the guest's alignment, then 16 bytes of padding), its indices are
 * the elements less the span's first, and each slot is read from its own binding as unsigned integers
 * and decoded by the vertex program (rsx_vp_raw_code). Only formats whose decoding there gives the very
 * bits the CPU conversion gives: float, half (with this file's flush of zero-exponent halves), uint8,
 * sint16, unorm8 (a table of the CPU's quotients) -- the same mesh may be drawn the other way in another
 * pass (a cached or vertex-block draw), and a depth-equal pass must see the same positions. Draws using
 * snorm16 or cmp32, an instanced attribute, a misaligned array or a sparse span stay converted. Geometry
 * the cache keeps (state 2) is converted as before (eng_geom_get_run). */
#ifndef ENG_GEOM_RANGES
#define ENG_GEOM_RANGES  16u
#endif
static u32 eng_geom_ranges(u8* rloc, u32* roff, u32* rlen);
static int s_vtx_raw = -1;
/* RSX_ENG_STATS: [0] raw draws, [1] their bytes, [2] what float4 would have taken over their spans,
 * refused for [3] a format, [4] an instanced attribute / unequal spans, [5] alignment, [6] a sparse or
 * large span, [7] a range or guest pointer. */
static u64 s_raw_st[8];
static int eng_vtx_raw(void)
{
    if (__builtin_expect(s_vtx_raw < 0, 0)) {
        const char* e = getenv("RACACIT_VTX_RAW");
        s_vtx_raw = e && *e == '1' && g.be && g.be->set_raw_offsets;
        if (s_vtx_raw) fprintf(stderr, "[rsx engine] raw vertices: geometry converted on a miss goes as the guest's bytes, decoded by the GPU%c", 10);
    }
    return s_vtx_raw;
}
static int eng_raw_build(const rsx_vertex_layout_plan* layout)
{
    const u32 n = layout->count;
    if (!n || n > RSX_DSP_NUM_VERTEX_ATTR) return 0;
    /* The built-in pair (no guest program) reads float4 inputs: only a guest vertex program decodes. */
    { const u8* vp_ = NULL; u32 vi_ = 0;
      if (!eng_guest_programs(&vp_, &vi_, NULL, NULL) || !vp_) { s_raw_st[4]++; return 0; } }
    dc.layout = *layout;
    rsx_vertex_fetch_plan_init(&dc.fetch_plan, &g.rsx, layout, eng_guest_ptr, NULL);
    rsx_vertex_fetch_plan_set_inline(&dc.fetch_plan, &g.rsx, NULL, 0);
    rsx_vertex_fetch_plan_prepare(&dc.fetch_plan, dc.refs, dc.n_refs);
    const rsx_vertex_fetch_plan* fp = &dc.fetch_plan;
    u32 first = 0, last = 0;
    for (u32 s = 0; s < n; s++) {
        const rsx_vertex_fetch_attr* f = &fp->attr[layout->attrs[s]];
        const u32 type = f->desc.type, size = f->desc.size;
        /* 0.2.0.30: snorm16 and cmp32 too (the program's quotients are exact: rsx_vp_decompiler.c rsx_qdiv). */
        const u32 cs = (type == RSX_VTX_TYPE_FLOAT || type == RSX_VTX_TYPE_CMP32) ? 4u :
                       (type == RSX_VTX_TYPE_HALF || type == RSX_VTX_TYPE_SINT16 || type == RSX_VTX_TYPE_SNORM16) ? 2u :
                       (type == RSX_VTX_TYPE_UNORM8 || type == RSX_VTX_TYPE_UINT8) ? 1u : 0u;
        const u64 a0 = (u64)fp->base_offset + f->desc.offset;
        int why = 0;
        if (!cs || size < 1u || size > 4u) why = 3;
        else if (f->desc.frequency > 1u) why = 4;
        else if (!f->stable_base) why = 7;
        else if ((a0 % cs) || (f->stride % cs)) why = 5;
        /* Three 8- or 16-bit components are read as four (no three-component format of those is required for
         * vertex buffers); the extra component is the next bytes of the copy, or of its 16 bytes of padding
         * (0.2.0.31: stride-0 half3 attributes were refused for it, ~3,000 draws per 10 s). */
        else if (s && (f->stable_first != first || f->stable_last != last)) why = 4;
        if (why) {
            s_raw_st[why]++;
            /* The first few refusals of each kind, with what made them (0.2.0.30). */
            static u32 logged[8];
            if (logged[why] < 6u) {
                logged[why]++;
                fprintf(stderr, "[rsx engine] raw vertices refused (%s): slot %u attr %u type %u size %u stride %u offset 0x%llX "
                        "freq %u span %u..%u (slot 0: %u..%u)%c",
                        why == 3 ? "format" : why == 4 ? "instanced or spans" : why == 5 ? "alignment" : "no span",
                        s, layout->attrs[s], type, size, f->stride, (unsigned long long)a0, f->desc.frequency,
                        f->stable_first, f->stable_last, first, last, 10);
            }
            return 0;
        }
        if (s == 0) { first = f->stable_first; last = f->stable_last; }
        dc.raw_code[s] = (u8)(type | (size << 4));
        dc.raw_stride[s] = (u16)f->stride;
    }
    u8 rloc[ENG_GEOM_RANGES]; u32 roff[ENG_GEOM_RANGES], rlen[ENG_GEOM_RANGES], pos[ENG_GEOM_RANGES], st[ENG_GEOM_RANGES];
    const u32 nr = eng_geom_ranges(rloc, roff, rlen);
    if (!nr) { s_raw_st[7]++; return 0; }
    u64 total = 0;
    for (u32 i = 0; i < nr; i++) {
        st[i] = roff[i] & ~15u;
        const u64 len = (u64)roff[i] + rlen[i] - st[i];
        pos[i] = (u32)total;
        total += (len + 16u + 15u) & ~15ull;
    }
    const u64 span = (u64)last - first + 1u;
    if (total > (4u << 20) || span > (u64)dc.n_refs * 4u + 4096u) { s_raw_st[6]++; return 0; }
    if (!dc_reserve_verts(total)) return 0;
    for (u32 i = 0; i < nr; i++) {
        const u32 len = roff[i] + rlen[i] - st[i];
        const u8* src = eng_guest_ptr(NULL, rloc[i], st[i], len);
        if (!src) { s_raw_st[7]++; return 0; }
        memcpy(dc.verts + pos[i], src, len);
        memset(dc.verts + pos[i] + len, 0, (size_t)(((len + 16u + 15u) & ~15u) - len));
    }
    for (u32 s = 0; s < n; s++) {
        const rsx_vertex_fetch_attr* f = &fp->attr[layout->attrs[s]];
        const u64 a = (u64)fp->base_offset + f->desc.offset + (u64)first * f->stride;
        u32 i = 0;
        while (i < nr && !(rloc[i] == (u8)f->desc.location && a >= roff[i] && a < (u64)roff[i] + rlen[i])) i++;
        if (i == nr) { s_raw_st[7]++; return 0; }
        dc.raw_off[s] = pos[i] + (u32)(a - st[i]);
    }
    rsx_vertex_remap* rm = &dc.ref_remap;
    if (dc.n_refs > rm->occurrence_capacity) {
        u32* o = (u32*)realloc(rm->occurrence_to_unique, (size_t)dc.n_refs * sizeof(u32));
        if (!o) return 0;
        rm->occurrence_to_unique = o; rm->occurrence_capacity = dc.n_refs;
    }
    for (u32 o = 0; o < dc.n_refs; o++)
        rm->occurrence_to_unique[o] = ((dc.refs[o].vertex_id + dc.refs[o].base_index) & 0x000FFFFFu) - first;
    dc.refs_remapped = 1;
    dc.n_verts = (u32)(total / 16u);
    dc.raw = 1;
    s_raw_st[0]++; s_raw_st[1] += total; s_raw_st[2] += span * layout->stride;
    return 1;
}

static void dc_fetch(const rsx_vertex_layout_plan* layout, int allow_remap)
{
    if (dc.n_immediate) {
        dc.n_source_refs = dc.n_immediate;
        if (!dc_reserve_verts((u64)dc.n_immediate * layout->stride)) {
            dc.fetch_ok = 0;
            return;
        }
        for (u32 v = 0; v < dc.n_immediate; v++)
            for (u32 slot = 0; slot < layout->count; slot++)
                memcpy(dc.verts + (u64)v * layout->stride + slot * 16u,
                       dc.immediate[v][layout->attrs[slot]], 16u);
        dc.n_verts = dc.n_immediate;
        return;
    }
    for (u32 b = 0; b < dc.n_arr && dc.fetch_ok; b++)
        for (u32 i = 0; i < dc.arr[b].count && dc.fetch_ok; i++)
            if (!dc_push_ref(dc.arr[b].first + i, 0)) dc.fetch_ok = 0;

    if (dc.n_idx && dc.fetch_ok) {
        const u32 base_index = rsx_dsp_vertex_data_base_index(&g.rsx);
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const int restart_en = rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32);
        const u32 restart_val = rsx_dsp_restart_index(&g.rsx);
        /* The index array's location field is a DMA selector, not the
         * rsx_dsp location enum: 0 selects local memory. */
        const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;

        for (u32 b = 0; b < dc.n_idx && dc.fetch_ok; b++) {
            const u32 first = dc.idx[b].first, count = dc.idx[b].count;
            const u64 start = (u64)ia.offset + (u64)first * esz;
            const u64 bytes = (u64)count * esz;
            const u8* run = NULL;
            if (count && start <= 0xFFFFFFFFull && bytes <= 0xFFFFFFFFull &&
                start + bytes <= 0x100000000ull)
                run = eng_fetch_ptr(NULL, ia_loc, (u32)start, (u32)bytes);
            if (run) {
                if (!dc_push_index_run(run, count, ia.is_u32, base_index, restart_en, restart_val))
                    dc.fetch_ok = 0;
                continue;
            }
            for (u32 i = 0; i < count && dc.fetch_ok; i++) {
                const u8* p = run ? run + (size_t)i * esz
                    : eng_fetch_ptr(NULL, ia_loc, ia.offset + (first + i) * esz, esz);
                if (!p) { dc.fetch_ok = 0; break; }
                const u32 index = ia.is_u32
                    ? (((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3])
                    : (u32)((p[0] << 8) | p[1]);
                if (restart_en && index == restart_val) {
                    if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts,
                                              dc.n_refs))
                        dc.fetch_ok = 0;
                    continue;
                }
                if (!dc_push_ref(index, base_index)) dc.fetch_ok = 0;
            }
        }
    }
    if (!dc.fetch_ok) return;

    dc.n_source_refs = dc.n_refs;
    /* 0.2.0.29: the guest's bytes instead, when the caller allows it and the draw qualifies. */
    if (dc.raw_want && allow_remap && !dc.inl && dc.n_refs && eng_raw_build(layout)) return;
    /* Only a topology this engine rebuilds through an index buffer may share
     * repeated references. A line strip or a point list is drawn in the order
     * it arrived, so collapsing duplicates would reorder it. */
    if (allow_remap && dc.n_refs > 1) {
        u32 unique = dc.n_refs;
        if (rsx_vertex_remap_build(&dc.ref_remap, dc.refs, dc.n_refs, &unique)) {
            dc.refs_remapped = unique < dc.n_refs;
            dc.n_refs = unique;
        }
    }

    dc.layout = *layout;
    rsx_vertex_fetch_plan_init(&dc.fetch_plan, &g.rsx, layout, eng_fetch_ptr, NULL);
    rsx_vertex_fetch_plan_set_inline(&dc.fetch_plan, &g.rsx, dc.inl, dc.inl_bytes);
    rsx_vertex_fetch_plan_prepare(&dc.fetch_plan, dc.refs, dc.n_refs);
    if (!dc_reserve_verts((u64)dc.n_refs * layout->stride)) {
        dc.fetch_ok = 0;
        return;
    }
    if (layout->stride) {
        if (!rsx_vertex_fetch_many(&dc.fetch_plan, dc.refs, dc.n_refs, dc.verts)) {
            dc.fetch_ok = 0;
            return;
        }
        eng_vpack(dc.verts, dc.n_refs, layout);
    } else {
        for (u32 i = 0; i < dc.n_refs; i++)
            if (!rsx_vertex_fetch_one(&dc.fetch_plan, &dc.refs[i], NULL)) {
                dc.fetch_ok = 0;
                return;
            }
    }
    dc.n_verts = dc.n_refs;
}

/* ---- geometry cache ------------------------------------------------------ */

/* What a draw hands the backend: converted vertices (one float4 per input
 * slot) and, for a rebuilt topology, the triangle-list indices. */
typedef struct {
    const u8*  verts;
    const u32* indices;     /* NULL = not indexed */
    u32 n_upload;           /* vertices uploaded */
    u32 n_draw;             /* indices (or vertices) drawn */
    u32 gpu;                /* backend geometry block holding all of it (0 = none) */
    int vb;                 /* gpu holds the vertices only (a vertex block); indices are ours */
    int vofs;               /* vb: the indices are elements; block vertex = index + vofs */
    int gpu_indexed;        /* gpu holds indices too (`indices` may be NULL: no CPU copy) */
    /* 0.2.0.29 (RACACIT_VTX_RAW, eng_raw_build): verts are the guest's own bytes, n_upload * 16 of
     * them; slot s starts at raw_off[s], raw_stride[s] bytes a vertex, decoded by the vertex program
     * by raw_code[s]. 0 = one float4 a slot, as before. */
    int raw;
    u8  raw_code[RSX_DSP_NUM_VERTEX_ATTR];
    u16 raw_stride[RSX_DSP_NUM_VERTEX_ATTR];
    u32 raw_off[RSX_DSP_NUM_VERTEX_ATTR];
} eng_geom;


/* A draw is converted once and reused while the guest bytes it was built
 * from are unchanged. Identity is the draw's DESCRIPTION (layout, attribute
 * formats and offsets, batches, index array); validity is a hash of the raw
 * index bytes and the vertex byte ranges the conversion actually read. An
 * entry only stores data on its second identical sighting, so geometry the
 * guest rewrites every frame (skinning, particles) costs one hash, not a
 * copy. In A Crack in Time the per-vertex conversion was half the render
 * thread's time per draw. */
#define ENG_GEOM_SETS    16384u
#define ENG_GEOM_WAYS    4u
#define ENG_GEOM_RANGES  16u
#define ENG_GEOM_BUDGET  (384ull << 20)
typedef struct {
    u64 key, content;
    u32 frame;
    u8  state;              /* 0 empty, 1 seen (no data), 2 data */
    u8  n_ranges;
    u8  rloc[ENG_GEOM_RANGES];
    u32 roff[ENG_GEOM_RANGES], rlen[ENG_GEOM_RANGES];
    u8* verts; u32 vbytes, n_upload;
    u32* indices; u32 n_draw;
    u32 ww_epoch;           /* rsx_ww epoch its content was last checked in (0 = never) */
    u32 gpu;                /* its backend geometry block (rsx_draw_backend.geom_upload), 0 = none */
    u32 next;               /* 0.2.0.11: index + 1 of the entry the next draw used after it last time (0 = none) */
    u64 icontent;           /* the index bytes' part of `content` (0 = unknown) */
    u32 held;               /* bytes it counts against ENG_GEOM_BUDGET */
    u8  indexed;            /* drawn with indices (held by `gpu` once that is set) */
    u8  churn;              /* changed sightings in a row (state 1), up to 255 */
    u8  drops;              /* 0.2.0.11: kept (state 2) and lost again within 16 frames, in a row, up to 3 */
    u8  same;               /* 0.2.0.11: unchanged sightings in a row on the vertex-block route, up to 255 */
    u32 checked;            /* no write watch: g.frames + 1 of its last content match */
    u32 stored;             /* 0.2.0.11: g.frames when it was last kept (state 2) */
} eng_geom_entry;
/* The four 0.2.0.11 fields sit in what was padding: the entry stays 232 bytes. */
typedef char eng_geom_entry_size_kept[sizeof(void*) != 8 || sizeof(eng_geom_entry) == 232 ? 1 : -1];
static eng_geom_entry* s_geom;          /* ENG_GEOM_SETS * ENG_GEOM_WAYS */
/* The ways' keys on their own, state ? key : 0 (keys are never 0), a set to one 32-byte half of
 * a cache line: the lookup reads these instead of the 4 x ~230-byte entries, four lines out of
 * a 15 MB table -- mostly main-memory misses, one draw after another (the probe line alone was
 * 3.9% of the render thread in the .35 profile; 97% of draws are hits that stop at it). Every
 * key or state change goes through eng_geom_tag. v113-android.37. */
/* v113-android.41: the ways' frame stamps beside their keys, a set to one 64-byte line. A draw whose
 * key is new (ring-buffered geometry: 5-8,000 a second in the Fongoid battle) picked the way to
 * replace by reading `state` and `frame` of all four entries -- the same four main-memory lines the
 * tags were made to avoid (rsx_draw_engine.c:3801/3850, 3.5% of the render thread in the .38
 * profile). eng_geom_victim reads this line only; every frame stamp goes through eng_geom_stamp. */
typedef struct { u64 tag[ENG_GEOM_WAYS]; u32 fr[ENG_GEOM_WAYS]; u32 seen[4]; } eng_geom_meta;   /* seen: 0.2.0.55, below */
static eng_geom_meta* s_geom_meta;      /* ENG_GEOM_SETS */
typedef char eng_geom_meta_is_one_line[sizeof(eng_geom_meta) == 64 ? 1 : -1];
static inline void eng_geom_tag(const eng_geom_entry* e)
{
    const size_t i = (size_t)(e - s_geom);
    s_geom_meta[i / ENG_GEOM_WAYS].tag[i % ENG_GEOM_WAYS] = e->state ? e->key : 0u;
}
static inline void eng_geom_stamp(eng_geom_entry* e)
{
    const size_t i = (size_t)(e - s_geom);
    e->frame = g.frames;
    s_geom_meta[i / ENG_GEOM_WAYS].fr[i % ENG_GEOM_WAYS] = g.frames;
}
/* The way a new key takes: the first empty one, else the one used longest ago (the first of equals),
 * as the loops over the entries chose it. */
static inline eng_geom_entry* eng_geom_victim(eng_geom_entry* set)
{
    const eng_geom_meta* const m = &s_geom_meta[(size_t)(set - s_geom) / ENG_GEOM_WAYS];
    u32 b = 0;
    for (u32 w = 0; w < ENG_GEOM_WAYS; w++) {
        if (!m->tag[w]) return &set[w];
        if (m->fr[w] < m->fr[b]) b = w;
    }
    return &set[b];
}
/* 0.2.0.55: a key's first sighting is remembered in its set's tag line -- four 32-bit fingerprints in
 * what was padding -- instead of taking a way of its own. Axiom City's spawn view (0.2.0.54, Thor) draws
 * ~16k a frame at 1.49 us each against 0.87 at the galacton_ship spawn view; many are ring-buffered (a
 * new index offset, so a new key, every frame, never seen again), and each one read and wrote a way of
 * the 15 MB table (the victim's state read, rsx_draw_engine.c:6319 then, was 27 ns a draw alone),
 * sometimes pushing a kept entry out, and broke the next-entry chain (eng_geom_follow) at every such
 * draw. A key seen again while its fingerprint is in the line takes its way then, hashed as its second
 * sighting was before, so what is kept, and when, is unchanged. RACACIT_GEOM_SEEN=0: every first
 * sighting takes a way, as before. */
static int s_gseen_on = -1;
static u64 s_gseen[2];          /* first sightings kept to the line, keys seen again from it */
static inline int eng_geom_seen_again(u64 key)
{
    u32* const sn = s_geom_meta[(size_t)(key & (ENG_GEOM_SETS - 1u))].seen;
    const u32 f = (u32)(key >> 32) | 1u;      /* the set index is the low bits; 0 = empty */
    for (u32 i = 0; i < 4u; i++)
        if (sn[i] == f) { sn[i] = 0; s_gseen[1]++; return 1; }
    sn[3] = sn[2]; sn[2] = sn[1]; sn[1] = sn[0]; sn[0] = f;
    s_gseen[0]++;
    return 0;
}
static u64 s_geom_bytes, s_geom_sweep_frame, s_geom_swept;
static u64 s_geom_hits, s_geom_misses, s_geom_uncached;
static u64 s_geom_miss_new, s_geom_miss_changed, s_geom_miss_promote, s_geom_miss_nocontent, s_geom_miss_bytes;
static u64 s_geom_churn_skips;   /* changed sightings not hashed (eng_geom_get) */
static int s_geom_on = -1;
/* 0.2.0.11, RSX_ENG_STATS: where geometry content is hashed -- [site][calls, bytes]: 0 a kept entry's check
 * (whole draw), 1 its check with the vertices unwritten (indices only), 2 the vertex-block route's "seen
 * unchanged?" check, 3 the ordinary route's sighting -- and what the ordinary route converts, by why it
 * missed (new, changed, promoted, not hashed, no content); kept entries lost again soon after; the
 * next-entry prefetch's guesses. eng_geom_content / eng_geom_icontent add their bytes to s_gc_bytes. */
static int s_eng_stats_on;       /* RSX_ENG_STATS (defined with the stage report below) */
static u64 s_gc_bytes, s_ghash[4][2], s_gconv[5];
static u64 s_geom_lost, s_geom_lost_soon, s_geom_held_back, s_gpf[2];

static u64 eng_geom_key(const rsx_vertex_layout_plan* layout, u32 prim, int rebuild)
{
    if (dc.inl) return 0;                   /* the FIFO stream is the data */
    u32 hdr[6] = { prim, (u32)rebuild, layout->mask, layout->stride,
                   rsx_dsp_vertex_data_base_offset(&g.rsx), rsx_dsp_reg(&g.rsx, 0x1FC0) };
    u64 h = eng_hash_bytes(hdr, sizeof hdr, 0x6E67656F6Dull);
    for (u32 slot = 0; slot < layout->count; slot++) {
        struct { rsx_dsp_vertex_attr d; float def[4]; } a;
        memset(&a, 0, sizeof a);
        rsx_dsp_get_vertex_attr(&g.rsx, layout->attrs[slot], &a.d);
        rsx_dsp_vertex_default(&g.rsx, layout->attrs[slot], a.def);
        h = eng_hash_bytes(&a, sizeof a, h);
    }
    h = eng_hash_bytes(dc.arr, (size_t)dc.n_arr * sizeof dc.arr[0], h ^ dc.n_arr);
    if (dc.n_idx) {
        rsx_dsp_index_array ia; memset(&ia, 0, sizeof ia);
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 ix[6] = { ia.offset, ia.location, ia.is_u32,
                            rsx_dsp_vertex_data_base_index(&g.rsx),
                            (u32)rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32),
                            rsx_dsp_restart_index(&g.rsx) };
        h = eng_hash_bytes(ix, sizeof ix, h);
        h = eng_hash_bytes(dc.idx, (size_t)dc.n_idx * sizeof dc.idx[0], h ^ dc.n_idx);
    }
    return h | 1u;
}

/* The raw bytes behind a draw: its index runs, then the given vertex ranges.
 * 0 = some range is not readable (never cached). */
/* The index runs' hash on its own, as eng_geom_content starts it (0 =
 * unreadable). The title rewrites its index buffers every frame, so a draw's
 * index pages are nearly always "written" while its vertices are not:
 * comparing this alone saves hashing the vertex ranges. */
static u64 s_geom_last_ih;
static u64 eng_geom_icontent(void)
{
    u64 h = 0x636F6E74656E74ull;
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    const u32 esz = ia.is_u32 ? 4u : 2u;
    const u32 loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    for (u32 b = 0; b < dc.n_idx; b++) {
        if (!dc.idx[b].count) continue;
        const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz;
        const u64 bytes = (u64)dc.idx[b].count * esz;
        if (start + bytes > 0x100000000ull) return 0;
        const u8* p = eng_guest_ptr(NULL, loc, (u32)start, (u32)bytes);
        if (!p) return 0;
        h = bytes >= 256 ? eng_hash_long(p, (size_t)bytes, h) : eng_hash_bytes(p, (size_t)bytes, h);
        s_gc_bytes += bytes;
    }
    return h | 1u;
}

static u64 eng_geom_content(u32 n_ranges, const u8* rloc, const u32* roff, const u32* rlen)
{
    u64 h = 0x636F6E74656E74ull;
    s_geom_last_ih = 0;
    /* 0.2.0.20: the vertex ranges' first lines asked for before the index runs are read (eng_pf_head). */
    const u8* vptr[ENG_GEOM_RANGES];
    const int pre = n_ranges <= ENG_GEOM_RANGES && eng_hpf_on();
    if (pre)
        for (u32 i = 0; i < n_ranges; i++) {
            vptr[i] = eng_guest_ptr(NULL, rloc[i], roff[i], rlen[i]);
            if (vptr[i]) eng_pf_head(vptr[i], rlen[i] < 256u ? rlen[i] : 256u);
        }
    if (dc.n_idx) {
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const u32 loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
        for (u32 b = 0; b < dc.n_idx; b++) {
            if (!dc.idx[b].count) continue;
            const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz;
            const u64 bytes = (u64)dc.idx[b].count * esz;
            if (start + bytes > 0x100000000ull) return 0;
            const u8* p = eng_guest_ptr(NULL, loc, (u32)start, (u32)bytes);
            if (!p) return 0;
            h = bytes >= 256 ? eng_hash_long(p, (size_t)bytes, h) : eng_hash_bytes(p, (size_t)bytes, h);
            s_gc_bytes += bytes;
        }
        s_geom_last_ih = h | 1u;
    }
    for (u32 i = 0; i < n_ranges; i++) {
        const u8* p = pre ? vptr[i] : eng_guest_ptr(NULL, rloc[i], roff[i], rlen[i]);
        if (!p) return 0;
        h = rlen[i] >= 256 ? eng_hash_long(p, rlen[i], h) : eng_hash_bytes(p, rlen[i], h);
        s_gc_bytes += rlen[i];
    }
    return h | 1u;
}
/* 0.2.0.12, RSX_ENG_STATS only: are the ordinary route's first sightings (a key never seen: ~4,700 draws
 * and ~180 MB of conversion a second at the galacton_ship spawn view) bytes it converted before at
 * another address? eng_geom_content hashes the bytes alone, not where they are; a direct-mapped table
 * of the last 4096 such hashes says how often one comes back -- what a content-keyed cache could take.
 * [0] probed, [1] seen before, [2] conversion bytes of those. */
static u64 s_gnp_tab[4096], s_gnp[3];
static void eng_geom_newprobe(u32 nr, const u8* rloc, const u32* roff, const u32* rlen, u64 conv_bytes)
{
    const u64 h = eng_geom_content(nr, rloc, roff, rlen);
    if (!h) return;
    s_gnp[0]++;
    u64* const slot = &s_gnp_tab[(h >> 17) & 4095u];
    if (*slot == h) { s_gnp[1]++; s_gnp[2] += conv_bytes; }
    *slot = h;
}
/* The same, counted for RSX_ENG_STATS under the call site (s_ghash). */
static inline u64 eng_geom_content_at(int site, u32 n_ranges, const u8* rloc, const u32* roff, const u32* rlen)
{
    const u64 before = s_gc_bytes;
    const u64 h = eng_geom_content(n_ranges, rloc, roff, rlen);
    if (__builtin_expect(s_eng_stats_on, 0)) { s_ghash[site][0]++; s_ghash[site][1] += s_gc_bytes - before; }
    return h;
}
static inline u64 eng_geom_icontent_at(int site)
{
    const u64 before = s_gc_bytes;
    const u64 h = eng_geom_icontent();
    if (__builtin_expect(s_eng_stats_on, 0)) { s_ghash[site][0]++; s_ghash[site][1] += s_gc_bytes - before; }
    return h;
}

/* 0.2.0.25, RSX_ENG_STATS only: why a kept entry was hashed -- the host pages of its index runs (ci) and
 * vertex ranges (cv) by write-watch state (rsx_ww_census), read after eng_geom_unwritten has armed what it
 * could: [1] written since the entry's check (faulted, armed again), [2] hot (left writable), [3] open.
 * s_kc[kind][same]: 0 neither, 1 hot pages only, 2 written pages only, 3 both; same = the bytes were. */
static u64 s_kc[4][2], s_kcp[2][5];
static void eng_geom_census(const eng_geom_entry* e, unsigned ci[5], unsigned cv[5])
{
    if (dc.n_idx) {
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const u32 loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
        for (u32 b = 0; b < dc.n_idx; b++) {
            if (!dc.idx[b].count) continue;
            const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz;
            const u64 bytes = (u64)dc.idx[b].count * esz;
            if (start + bytes > 0x100000000ull) continue;
            const u8* p = eng_guest_ptr(NULL, loc, (u32)start, (u32)bytes);
            if (p) rsx_ww_census(p, (u32)bytes, e->ww_epoch, ci);
        }
    }
    for (u32 i = 0; i < e->n_ranges; i++) {
        const u8* p = eng_guest_ptr(NULL, e->rloc[i], e->roff[i], e->rlen[i]);
        if (p) rsx_ww_census(p, e->rlen[i], e->ww_epoch, cv);
    }
}

/* The entry's vertex ranges alone unwritten since it was last checked. */
static int eng_geom_vunwritten(const eng_geom_entry* e)
{
    if (!e->ww_epoch || !rsx_ww_on()) return 0;
    for (u32 i = 0; i < e->n_ranges; i++) {
        const u8* p = eng_guest_ptr(NULL, e->rloc[i], e->roff[i], e->rlen[i]);
        if (!p || rsx_ww_written_since(p, e->rlen[i], e->ww_epoch)) return 0;
    }
    return 1;
}

/* The draw's index runs and the entry's vertex ranges all unwritten since
 * the entry was last checked (rsx_writewatch.h): its content is unchanged
 * without hashing a byte. 0 = cannot tell, hash it. */
static int eng_geom_unwritten(eng_geom_entry* e)
{
    if (!e->ww_epoch || !rsx_ww_on()) return 0;
    /* Writes are stamped once per poll: checked clean in this very epoch,
     * nothing can have been written since. Most hits are draws the frame
     * before already validated, and the range walk below (a pointer resolve
     * and a page scan per range, all cold memory) was ~30% of a draw. */
    const u32 now = rsx_ww_epoch();
    if (e->ww_epoch == now) return 1;
    if (dc.n_idx) {
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const u32 loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
        for (u32 b = 0; b < dc.n_idx; b++) {
            if (!dc.idx[b].count) continue;
            const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz;
            const u64 bytes = (u64)dc.idx[b].count * esz;
            if (start + bytes > 0x100000000ull) return 0;
            const u8* p = eng_guest_ptr(NULL, loc, (u32)start, (u32)bytes);
            if (!p || rsx_ww_written_since(p, (u32)bytes, e->ww_epoch)) return 0;
        }
    }
    for (u32 i = 0; i < e->n_ranges; i++) {
        const u8* p = eng_guest_ptr(NULL, e->rloc[i], e->roff[i], e->rlen[i]);
        if (!p || rsx_ww_written_since(p, e->rlen[i], e->ww_epoch)) return 0;
    }
    e->ww_epoch = now;
    return 1;
}

/* The vertex byte ranges the last dc_fetch read, overlapping ranges of one
 * location merged (interleaved attributes share one). 0 = not describable. */
static u32 eng_geom_ranges(u8* rloc, u32* roff, u32* rlen)
{
    u32 n = 0;
    const rsx_vertex_fetch_plan* fp = &dc.fetch_plan;
    for (u32 slot = 0; slot < dc.layout.count; slot++) {
        const rsx_vertex_fetch_attr* f = &fp->attr[dc.layout.attrs[slot]];
        if (!f->desc.type || !f->desc.size) continue;       /* constant default */
        if (!f->stable_base) return 0;
        const u64 off = (u64)fp->base_offset + f->desc.offset + (u64)f->stable_first * f->stride;
        const u64 len = (u64)(f->stable_last - f->stable_first) * f->stride + f->elem_size;
        if (off + len > 0x100000000ull) return 0;
        u32 i = 0;
        for (; i < n; i++) {
            if (rloc[i] != (u8)f->desc.location) continue;
            const u64 lo = roff[i], hi = (u64)roff[i] + rlen[i];
            if (off > hi || off + len < lo) continue;
            const u64 nlo = off < lo ? off : lo, nhi = off + len > hi ? off + len : hi;
            roff[i] = (u32)nlo; rlen[i] = (u32)(nhi - nlo);
            break;
        }
        if (i == n) {
            if (n == ENG_GEOM_RANGES) return 0;
            rloc[n] = (u8)f->desc.location; roff[n] = (u32)off; rlen[n] = (u32)len; n++;
        }
    }
    return n ? n : 0;
}

/* Convert this draw's vertices and build its indices (the uncached path).
 * Returns 0, or the ENG_DROP code of why the draw cannot be drawn. */
static int eng_geom_build(const rsx_vertex_layout_plan* layout, u32 prim, int rebuild, eng_geom* o)
{
    dc_fetch(layout, rebuild);
    if (!dc.n_verts || !dc.fetch_ok) return dc.n_verts ? 3 : 2;
    int indexed = 0;
    u32 n_draw = dc.n_source_refs;
    if (rebuild) {
        if (!eng_topology_rebuild(prim, dc.refs_remapped, &indexed)) return 4;
        n_draw = indexed
            ? rsx_draw_engine_topology_index_count(prim, dc.n_source_refs, dc.cuts, dc.n_cuts)
            : dc.n_source_refs - dc.n_source_refs % 3u;
    }
    if (!n_draw) return 5;
    if (indexed) {
        if (!dc_reserve_indices(n_draw)) return 5;
        rsx_draw_engine_write_topology_indices(
            prim, dc.n_source_refs, dc.cuts, dc.n_cuts,
            dc.refs_remapped ? dc.ref_remap.occurrence_to_unique : NULL, g.indices);
    }
    o->gpu = 0;
    o->verts = dc.verts;
    o->indices = indexed ? g.indices : NULL;
    o->n_upload = indexed ? dc.n_verts : n_draw;
    o->n_draw = n_draw;
    o->raw = dc.raw && indexed;
    if (dc.raw && !indexed) return 5;   /* (cannot happen: a raw build is always indexed) */
    if (o->raw) {
        memcpy(o->raw_code, dc.raw_code, sizeof o->raw_code);
        memcpy(o->raw_stride, dc.raw_stride, sizeof o->raw_stride);
        memcpy(o->raw_off, dc.raw_off, sizeof o->raw_off);
    }
    return 0;
}

static void eng_geom_free(eng_geom_entry* e)
{
    s_geom_bytes -= e->held;
    e->held = 0;
    if (e->gpu && g.be && g.be->geom_release) g.be->geom_release(g.be->user, e->gpu);
    e->gpu = 0;
    free(e->verts); free(e->indices);
    e->verts = NULL; e->indices = NULL; e->vbytes = 0; e->n_draw = 0; e->indexed = 0;
}

/* Promotion starts with converted data that remains valid until this draw
 * returns. geom_upload copies it into backend-owned storage before returning,
 * so a successful GPU cache needs no temporary CPU allocation or duplicate
 * copy. Keep the ordinary CPU cache when the backend cannot cache this draw. */
static int eng_geom_store(eng_geom_entry* e, const eng_geom* o, u32 vbytes)
{
    const u32 ibytes = o->indices ? o->n_draw * 4u : 0u;
    e->gpu = g.be->geom_upload && g.be->draw_cached
        ? g.be->geom_upload(g.be->user, o->verts, vbytes, o->indices, ibytes, o->n_upload ? vbytes / o->n_upload : 0u) : 0u;
    if (!e->gpu) {
        e->verts = (u8*)malloc(vbytes);
        e->indices = o->indices ? (u32*)malloc(ibytes) : NULL;
        if (!e->verts || (o->indices && !e->indices)) {
            free(e->verts); free(e->indices);
            e->verts = NULL; e->indices = NULL;
            return 0;
        }
        memcpy(e->verts, o->verts, vbytes);
        if (ibytes) memcpy(e->indices, o->indices, ibytes);
    }
    e->vbytes = vbytes; e->n_upload = o->n_upload; e->n_draw = o->n_draw;
    e->indexed = o->indices != NULL;
    e->held = vbytes + ibytes;
    s_geom_bytes += e->held;
    e->state = 2;
    e->stored = g.frames;
    return 1;
}

/* ---- vertex blocks -------------------------------------------------------
 * The route of an indexed draw whose full key missed. A Crack in Time culls
 * on the SPU and writes each mesh's surviving indices into a ring every
 * frame, so while the camera moves most draws arrive with new index bytes at
 * a new offset over the very same vertices -- and the key above, which
 * covers both, missed for over half the draws of a frame (Krell, running:
 * ~1100 of ~2000), each converted from scratch. A block is keyed by the
 * vertex streams alone and holds every vertex of the element span its draws
 * have referenced, converted once and kept on the GPU; a draw then only reads
 * its indices and rebases them onto the block. The vertex bytes a draw uses
 * are checked against the write watch; a block whose bytes were written is
 * converted again. RSX_ENG_VBLOCK=0 turns it off; =2 sends every draw it
 * can take its way, full-key hits too (a check that blocks draw the same). */
#define ENG_VB_SETS     4096u
#define ENG_VB_WAYS     4u
#define ENG_VB_MAX_SPAN (1u << 18)
#define ENG_VB_BUDGET   (96ull << 20)
/* content/checked: with no write watch (macOS), the block's vertex bytes are
 * hashed when it is built and compared again at most once a frame -- the
 * rule textures follow -- instead of the watch's "written since". */
typedef struct { u64 key; u32 lo, hi, gpu, epoch, frame, bytes; u8* cpu; u64 content; u32 checked; u8 rc; } eng_vb_entry;
static eng_vb_entry* s_vb;
static int s_vb_on = -1;
/* 0.2.0.11: a block whose vertex bytes were written is rebuilt (converted and uploaded again). The title
 * may write the very same bytes again (a mesh copied out every frame unchanged). With the write watch
 * on, a block keeps the hash of its bytes, and a written block whose bytes hash the same is used as it
 * is; four changed rechecks in a row and it is rechecked one frame in 32 only (rc). RSX_ENG_STATS counts
 * the written-but-same blocks either way. Thor, galacton_ship spawn view (0.2.0.11): 6.5k of ~22k
 * rebuilds a second were the same bytes; RSX_ENG_VERIFY=4 checked every reuse against a fresh
 * conversion, 0 mismatches; walker -2.5% a draw with the next-entry prefetch and the churn rule.
 * On by default from 0.2.0.12; RACACIT_VB_RECHECK=0: rebuild every written block, as before. */
static int s_vb_rc_on = -1;
static u64 s_vb_same, s_vb_rc_hits;
static u32* s_vb_occ; static u32 s_vb_occ_cap;
static u8* s_vb_verts; static u64 s_vb_verts_cap;
static rsx_vertex_ref* s_vb_refs; static u32 s_vb_refs_cap;
static u64 s_vb_held, s_vb_sweep_frame;
static u64 s_vbst[5];   /* RSX_ENG_STATS: eligible, scan, ranges+content, block, sightings */
static u64 s_vb_hits, s_vb_builds, s_vb_grows, s_vb_dirty, s_vb_fallback, s_vb_conv_bytes;

static int eng_vb_eligible(const rsx_vertex_layout_plan* layout, int rebuild)
{
    if (s_vb_on < 0) {
        const char* e = getenv("RSX_ENG_VBLOCK");
        s_vb_on = (e && *e == '2' ? 2 : !(e && *e == '0')) && g.be->draw_cached_vi && g.be->geom_upload && g.be->geom_release;
        if (s_vb_on && e && *e == '2') s_vb_on = 2;
        if (s_vb_on) s_vb = (eng_vb_entry*)calloc(ENG_VB_SETS * ENG_VB_WAYS, sizeof *s_vb);
        if (!s_vb) s_vb_on = 0;
    }
    if (!s_vb_on || dc.inl || !dc.n_idx || dc.n_arr || !rebuild || !layout->stride || !layout->count) return 0;
    for (u32 slot = 0; slot < layout->count; slot++) {
        rsx_dsp_vertex_attr d;
        rsx_dsp_get_vertex_attr(&g.rsx, layout->attrs[slot], &d);
        if (d.type && d.size && d.frequency > 1) return 0;     /* instanced: elements are not indices */
    }
    return 1;
}

/* The draw's indices as vertex elements into s_vb_occ, restart cuts into
 * dc.cuts, and the span they cover. 0 = not readable here. */
static u32 eng_vb_scan(u32* out_lo, u32* out_hi)
{
    const u32 base_index = rsx_dsp_vertex_data_base_index(&g.rsx);
    rsx_dsp_index_array ia;
    rsx_dsp_get_index_array(&g.rsx, &ia);
    const u32 esz = ia.is_u32 ? 4u : 2u;
    const int restart_en = rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32);
    const u32 restart_val = rsx_dsp_restart_index(&g.rsx);
    const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
    u64 total = 0;
    for (u32 b = 0; b < dc.n_idx; b++) total += dc.idx[b].count;
    if (!total || total > 0x4000000u) return 0;
    if (total > s_vb_occ_cap) {
        u32 next = s_vb_occ_cap ? s_vb_occ_cap : 4096u;
        while (next < total) next *= 2u;
        u32* p = (u32*)realloc(s_vb_occ, (size_t)next * 4u);
        if (!p) return 0;
        s_vb_occ = p; s_vb_occ_cap = next;
    }
    u32 n = 0, lo = 0xFFFFFFFFu, hi = 0;
    dc.n_cuts = 0;
    #define VB_ONE(I) do { \
            const u32 index_ = esz == 4u \
                ? (((u32)p[4 * (I)] << 24) | ((u32)p[4 * (I) + 1] << 16) | ((u32)p[4 * (I) + 2] << 8) | p[4 * (I) + 3]) \
                : (u32)((p[2 * (I)] << 8) | p[2 * (I) + 1]); \
            if (restart_en && index_ == restart_val) { \
                if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts, n)) return 0; \
            } else { \
                const u32 e_ = (index_ + base_index) & 0x000FFFFFu; \
                s_vb_occ[n++] = e_; \
                if (e_ < lo) lo = e_; \
                if (e_ > hi) hi = e_; \
            } } while (0)
    for (u32 b = 0; b < dc.n_idx; b++) {
        const u32 count = dc.idx[b].count;
        if (!count) continue;
        const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz;
        const u64 bytes = (u64)count * esz;
        if (start + bytes > 0x100000000ull) return 0;
        const u8* p = eng_guest_ptr(NULL, ia_loc, (u32)start, (u32)bytes);
        if (!p) return 0;
        const int pf = eng_hpf_on();   /* 0.2.0.20: the run's first lines at once, then 512 bytes ahead */
        if (pf) eng_pf_head(p, (size_t)bytes);
        u32 i = 0;
#if defined(__AVX2__)
        /* Sixteen 16-bit (eight 32-bit) indices a step: byte-swapped, based,
         * masked, min/max'd. A step with the restart index in it goes one
         * at a time. */
        {
            const __m256i vbase = _mm256_set1_epi32((int)base_index), vmask = _mm256_set1_epi32(0x000FFFFF);
            __m256i vlo = _mm256_set1_epi32(-1), vhi = _mm256_setzero_si256();
            if (esz == 2u) {
                const __m256i sw = _mm256_setr_epi8(1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14,
                                                    1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14);
                const int rchk = restart_en && restart_val <= 0xFFFFu;
                const __m256i rv = _mm256_set1_epi16((short)restart_val);
                for (; i + 16u <= count; i += 16u) {
                    const __m256i x = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(p + 2u * i)), sw);
                    if (rchk) {
                        const __m256i m = _mm256_cmpeq_epi16(x, rv);
                        if (!_mm256_testz_si256(m, m)) { for (u32 k = 0; k < 16u; k++) VB_ONE(i + k); continue; }
                    }
                    const __m256i a = _mm256_and_si256(_mm256_add_epi32(_mm256_cvtepu16_epi32(_mm256_castsi256_si128(x)), vbase), vmask);
                    const __m256i c = _mm256_and_si256(_mm256_add_epi32(_mm256_cvtepu16_epi32(_mm256_extracti128_si256(x, 1)), vbase), vmask);
                    _mm256_storeu_si256((__m256i*)(s_vb_occ + n), a);
                    _mm256_storeu_si256((__m256i*)(s_vb_occ + n + 8u), c);
                    n += 16u;
                    vlo = _mm256_min_epu32(vlo, _mm256_min_epu32(a, c));
                    vhi = _mm256_max_epu32(vhi, _mm256_max_epu32(a, c));
                }
            } else {
                const __m256i sw = _mm256_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12,
                                                    3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12);
                const __m256i rv = _mm256_set1_epi32((int)restart_val);
                for (; i + 8u <= count; i += 8u) {
                    const __m256i x = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(p + 4u * i)), sw);
                    if (restart_en) {
                        const __m256i m = _mm256_cmpeq_epi32(x, rv);
                        if (!_mm256_testz_si256(m, m)) { for (u32 k = 0; k < 8u; k++) VB_ONE(i + k); continue; }
                    }
                    const __m256i a = _mm256_and_si256(_mm256_add_epi32(x, vbase), vmask);
                    _mm256_storeu_si256((__m256i*)(s_vb_occ + n), a);
                    n += 8u;
                    vlo = _mm256_min_epu32(vlo, a);
                    vhi = _mm256_max_epu32(vhi, a);
                }
            }
            u32 l8[8], h8[8];
            _mm256_storeu_si256((__m256i*)l8, vlo); _mm256_storeu_si256((__m256i*)h8, vhi);
            for (u32 k = 0; k < 8u; k++) { if (l8[k] < lo) lo = l8[k]; if (h8[k] > hi) hi = h8[k]; }
        }
#elif defined(__aarch64__) && !defined(ENG_VB_NO_SIMD)
        /* The same, eight 16-bit (four 32-bit) indices a step. */
        {
            const uint32x4_t vbase = vdupq_n_u32(base_index), vmask = vdupq_n_u32(0x000FFFFFu);
            uint32x4_t vlo = vdupq_n_u32(0xFFFFFFFFu), vhi = vdupq_n_u32(0);
            if (esz == 2u) {
                const int rchk = restart_en && restart_val <= 0xFFFFu;
                const uint16x8_t rv = vdupq_n_u16((u16)restart_val);
                for (; i + 8u <= count; i += 8u) {
                    if (pf && !(i & 31u) && 2u * i + 512u < bytes) __builtin_prefetch(p + 2u * i + 512u, 0, 3);
                    const uint16x8_t x = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(p + 2u * i)));
                    if (rchk && vmaxvq_u16(vceqq_u16(x, rv))) { for (u32 k = 0; k < 8u; k++) VB_ONE(i + k); continue; }
                    const uint32x4_t a = vandq_u32(vaddq_u32(vmovl_u16(vget_low_u16(x)), vbase), vmask);
                    const uint32x4_t b = vandq_u32(vaddq_u32(vmovl_high_u16(x), vbase), vmask);
                    vst1q_u32(s_vb_occ + n, a);
                    vst1q_u32(s_vb_occ + n + 4u, b);
                    n += 8u;
                    vlo = vminq_u32(vlo, vminq_u32(a, b));
                    vhi = vmaxq_u32(vhi, vmaxq_u32(a, b));
                }
            } else {
                const uint32x4_t rv = vdupq_n_u32(restart_val);
                for (; i + 4u <= count; i += 4u) {
                    if (pf && !(i & 15u) && 4u * i + 512u < bytes) __builtin_prefetch(p + 4u * i + 512u, 0, 3);
                    const uint32x4_t x = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 4u * i)));
                    if (restart_en && vmaxvq_u32(vceqq_u32(x, rv))) { for (u32 k = 0; k < 4u; k++) VB_ONE(i + k); continue; }
                    const uint32x4_t a = vandq_u32(vaddq_u32(x, vbase), vmask);
                    vst1q_u32(s_vb_occ + n, a);
                    n += 4u;
                    vlo = vminq_u32(vlo, a);
                    vhi = vmaxq_u32(vhi, a);
                }
            }
            { const u32 l = vminvq_u32(vlo), h = vmaxvq_u32(vhi); if (l < lo) lo = l; if (h > hi) hi = h; }
        }
#endif
        for (; i < count; i++) VB_ONE(i);
    }
    #undef VB_ONE
    *out_lo = lo; *out_hi = hi;
    return n;
}

static int eng_vb_type_ok(u32 type) { return type >= RSX_VTX_TYPE_SNORM16 && type <= RSX_VTX_TYPE_UINT8; }

static u64 eng_vb_key(const rsx_vertex_layout_plan* layout)
{
    const u32 hdr[4] = { layout->mask, layout->stride, rsx_dsp_vertex_data_base_offset(&g.rsx), layout->count };
    u64 h = eng_hash_bytes(hdr, sizeof hdr, 0x76626C6F636Bull);
    for (u32 slot = 0; slot < layout->count; slot++) {
        struct { rsx_dsp_vertex_attr d; float def[4]; } a;
        memset(&a, 0, sizeof a);
        rsx_dsp_get_vertex_attr(&g.rsx, layout->attrs[slot], &a.d);
        /* The default only reaches a vertex for an attribute with no stream
         * (or one the decoder cannot read): a per-object constant colour in
         * it does not make the streamed attributes another block. */
        if (!a.d.type || !a.d.size || !eng_vb_type_ok(a.d.type))
            rsx_dsp_vertex_default(&g.rsx, layout->attrs[slot], a.def);
        h = eng_hash_bytes(&a, sizeof a, h);
    }
    return h | 1u;
}

/* The vertex byte ranges elements [a, b] read, merged as eng_geom_ranges
 * merges them (the same ranges, so the same content hash). With `epoch`,
 * also: none of them written since. 0 = unreadable, or written. */
static u32 eng_vb_ranges(const rsx_vertex_layout_plan* layout, u32 a, u32 b,
                         u8* rloc, u32* roff, u32* rlen, int check, u32 epoch)
{
    u32 n = 0;
    const u32 base = rsx_dsp_vertex_data_base_offset(&g.rsx);
    for (u32 slot = 0; slot < layout->count; slot++) {
        rsx_dsp_vertex_attr d;
        rsx_dsp_get_vertex_attr(&g.rsx, layout->attrs[slot], &d);
        if (!d.type || !d.size) continue;
        const u32 esz = rsx_vertex_attrib_size(d.type, d.size);
        const u32 stride = d.stride;                 /* 0: every vertex reads the one element */
        const u64 off = (u64)base + d.offset + (u64)a * stride;
        const u64 len = (u64)(b - a) * stride + esz;
        if (!esz || off + len > 0x100000000ull) return 0;
        const u8* p = eng_guest_ptr(NULL, d.location, (u32)off, (u32)len);
        if (!p) return 0;
        if (check && rsx_ww_written_since(p, (u32)len, epoch)) return 0;
        u32 i = 0;
        for (; i < n; i++) {
            if (rloc[i] != (u8)d.location) continue;
            const u64 rlo = roff[i], rhi = (u64)roff[i] + rlen[i];
            if (off > rhi || off + len < rlo) continue;
            const u64 nlo = off < rlo ? off : rlo, nhi = off + len > rhi ? off + len : rhi;
            roff[i] = (u32)nlo; rlen[i] = (u32)(nhi - nlo);
            break;
        }
        if (i == n) {
            if (n == ENG_GEOM_RANGES) return 0;
            rloc[n] = (u8)d.location; roff[n] = (u32)off; rlen[n] = (u32)len; n++;
        }
    }
    return n;
}

/* The vertex bytes of the n ranges, as one hash (no index bytes: a block
 * outlives the draws whose indices it served). */
static u64 eng_vb_content(u32 n, const u8* rloc, const u32* roff, const u32* rlen)
{
    u64 h = 0x76626C6B636E74ull;
    const u8* vptr[ENG_GEOM_RANGES];
    const int pre = n <= ENG_GEOM_RANGES && eng_hpf_on();   /* 0.2.0.20: every range's head first */
    if (pre)
        for (u32 i = 0; i < n; i++) {
            vptr[i] = eng_guest_ptr(NULL, rloc[i], roff[i], rlen[i]);
            if (vptr[i]) eng_pf_head(vptr[i], rlen[i] < 256u ? rlen[i] : 256u);
        }
    for (u32 i = 0; i < n; i++) {
        const u8* p = pre ? vptr[i] : eng_guest_ptr(NULL, rloc[i], roff[i], rlen[i]);
        if (!p) return 0;
        h = eng_hash_long(p, rlen[i], h ^ ((u64)rloc[i] << 32 | roff[i]));
    }
    return h | 1u;
}

/* No write watch: is the whole block [lo, hi] still what it was built from?
 * Hashed at most once a frame. */
static int eng_vb_unchanged(const rsx_vertex_layout_plan* layout, eng_vb_entry* e)
{
    if (e->checked == g.frames + 1u) return 1;
    u8 rloc[ENG_GEOM_RANGES]; u32 roff[ENG_GEOM_RANGES], rlen[ENG_GEOM_RANGES];
    const u32 n = eng_vb_ranges(layout, e->lo, e->hi, rloc, roff, rlen, 0, 0);
    if (!n || eng_vb_content(n, rloc, roff, rlen) != e->content) return 0;
    e->checked = g.frames + 1u;
    return 1;
}

static void eng_vb_drop(eng_vb_entry* e)
{
    if (e->gpu) g.be->geom_release(g.be->user, e->gpu);
    s_vb_held -= e->bytes;
    free(e->cpu); e->cpu = NULL;
    e->gpu = 0; e->bytes = 0; e->key = 0;
}

/* Every vertex of elements [lo, hi] into s_vb_verts. */
static int eng_vb_convert(const rsx_vertex_layout_plan* layout, u32 lo, u32 hi)
{
    const u32 nv = hi - lo + 1u;
    if (nv > s_vb_refs_cap) {
        u32 next = s_vb_refs_cap ? s_vb_refs_cap : 4096u;
        while (next < nv) next *= 2u;
        rsx_vertex_ref* r = (rsx_vertex_ref*)realloc(s_vb_refs, (size_t)next * sizeof *r);
        if (!r) return 0;
        s_vb_refs = r; s_vb_refs_cap = next;
    }
    for (u32 i = 0; i < nv; i++) { s_vb_refs[i].vertex_id = lo + i; s_vb_refs[i].base_index = 0; }
    const u64 bytes = (u64)nv * layout->stride;
    if (bytes > s_vb_verts_cap) {
        u64 next = s_vb_verts_cap ? s_vb_verts_cap : (1u << 20);
        while (next < bytes) next *= 2u;
        u8* v = (u8*)realloc(s_vb_verts, (size_t)next);
        if (!v) return 0;
        s_vb_verts = v; s_vb_verts_cap = next;
    }
    static rsx_vertex_fetch_plan plan;
    rsx_vertex_fetch_plan_init(&plan, &g.rsx, layout, eng_guest_ptr, NULL);
    rsx_vertex_fetch_plan_prepare(&plan, s_vb_refs, nv);
    if (!rsx_vertex_fetch_many(&plan, s_vb_refs, nv, s_vb_verts)) return 0;
    eng_vpack(s_vb_verts, nv, layout);
    return 1;
}

/* 0.2.0.56, RACACIT_VB_AHEAD (default on; 0 = off): the two main-memory reads of this route, asked for before the
 * work that does not need them: the index run's first lines while the draw's block key is hashed, the block's set
 * while the indices are read. Each stood alone before (0.19 and 0.21 ms a frame in Axiom City, 0.2.0.54). The key
 * is hashed either way; a prefetch changes no result. */
static int s_vb_ahead = -1;
static u64 eng_vb_ahead(const rsx_vertex_layout_plan* layout)
{
    if (__builtin_expect(s_vb_ahead < 0, 0)) { const char* v = getenv("RACACIT_VB_AHEAD"); s_vb_ahead = !(v && *v == '0'); }
    if (!s_vb_ahead) return eng_vb_key(layout);
    for (u32 b = 0; b < dc.n_idx; b++) {
        if (!dc.idx[b].count) continue;
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const u64 start = (u64)ia.offset + (u64)dc.idx[b].first * esz, bytes = (u64)dc.idx[b].count * esz;
        const u8* p = start + bytes > 0x100000000ull ? NULL
                    : eng_guest_ptr(NULL, ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL, (u32)start, (u32)bytes);
        if (p) eng_pf_head(p, bytes < 256u ? (size_t)bytes : 256u);
        break;                                    /* the first run; the scan asks for each run's own */
    }
    const u64 key = eng_vb_key(layout);
    const char* const set = (const char*)(s_vb + (size_t)(key & (ENG_VB_SETS - 1u)) * ENG_VB_WAYS);
    __builtin_prefetch(set, 0, 3);
    __builtin_prefetch(set + 64, 0, 3);
    __builtin_prefetch(set + 128, 0, 3);
    return key;
}

/* 0 = drawn from a block (o filled), > 0 the ENG_DROP code, -1 = not here:
 * the caller converts it the ordinary way. s_vb_occ / dc.cuts hold the
 * draw's elements and cuts (eng_vb_scan). */
static int eng_vb_get(const rsx_vertex_layout_plan* layout, u64 key, u32 prim, u32 n_occ, u32 a, u32 b, eng_geom* o)
{
    eng_vb_entry* set = s_vb + (size_t)(key & (ENG_VB_SETS - 1u)) * ENG_VB_WAYS;
    eng_vb_entry* e = NULL;
    for (u32 w = 0; w < ENG_VB_WAYS; w++) if (set[w].key == key) { e = &set[w]; break; }
    u8 rloc[ENG_GEOM_RANGES]; u32 roff[ENG_GEOM_RANGES], rlen[ENG_GEOM_RANGES];
    if (__builtin_expect(s_vb_rc_on < 0, 0)) { const char* v = getenv("RACACIT_VB_RECHECK"); s_vb_rc_on = !(v && *v == '0'); }
    int hit = e && e->lo <= a && b <= e->hi &&
              (rsx_ww_on() ? eng_vb_ranges(layout, a, b, rloc, roff, rlen, 1, e->epoch) != 0
                           : eng_vb_unchanged(layout, e));
    /* Written since it was built: the same bytes again? (RACACIT_VB_RECHECK, above) */
    if (!hit && e && e->lo <= a && b <= e->hi && e->content && rsx_ww_on() &&
        (s_vb_rc_on ? (e->rc < 4u || !(g.frames & 31u)) : s_eng_stats_on)) {
        const u32 now = rsx_ww_epoch();
        const u32 n = eng_vb_ranges(layout, e->lo, e->hi, rloc, roff, rlen, 0, 0);
        const int same = n && eng_vb_content(n, rloc, roff, rlen) == e->content;
        if (same) s_vb_same++;
        if (s_vb_rc_on) {
            if (same) { e->epoch = now; e->rc = 0; hit = 1; s_vb_rc_hits++; }
            else if (e->rc < 255u) e->rc++;
        }
    }
    if (hit && eng_verify(4) && e->cpu && eng_vb_convert(layout, a, b)) {
        const u32 st = eng_vs(layout), nb = (b - a + 1u) * st;
        if (memcmp(e->cpu + (size_t)(a - e->lo) * st, s_vb_verts, nb) != 0) {
            u32 first = 0; while (first < nb && e->cpu[(size_t)(a - e->lo) * st + first] == s_vb_verts[first]) first++;
            if (eng_verify_say("vb"))
                fprintf(stderr, "[verify] vertex block %016llX [%u,%u] reused for [%u,%u]: vertex %u slot %u differs from a fresh conversion (frame %u, epoch %u)%c",
                        (unsigned long long)key, e->lo, e->hi, a, b, a + first / st, (first % st) / 16u, g.frames, e->epoch, 10);
            hit = 0;
        }
    }
    if (hit)
        s_vb_hits++;
    else {
        u32 lo = a, hi = b;
        if (e) {
            const u32 ulo = e->lo < a ? e->lo : a, uhi = e->hi > b ? e->hi : b;
            if (uhi - ulo < ENG_VB_MAX_SPAN) { lo = ulo; hi = uhi; }
            if (e->lo <= a && b <= e->hi) s_vb_dirty++; else s_vb_grows++;
        }
        if (hi - lo >= ENG_VB_MAX_SPAN) return -1;
        const u32 now = rsx_ww_epoch();
        const u32 nr = eng_vb_ranges(layout, lo, hi, rloc, roff, rlen, 0, 0);
        if (!nr) return -1;
        /* With the write watch the hash is only for the recheck (or its RSX_ENG_STATS count). */
        const u64 content = rsx_ww_on() && !s_vb_rc_on && !s_eng_stats_on ? 0 : eng_vb_content(nr, rloc, roff, rlen);
        if (!rsx_ww_on() && !content) return -1;
        if (!eng_vb_convert(layout, lo, hi)) return -1;
        const u32 vbytes = (hi - lo + 1u) * eng_vs(layout);
        u32 cls = 256u; while (cls < vbytes && cls < 0x80000000u) cls <<= 1;   /* what the heap rounds it to */
        /* Over budget: let go of the blocks no frame has used lately. */
        if (s_vb_held + cls > ENG_VB_BUDGET && s_vb_sweep_frame != g.frames) {
            s_vb_sweep_frame = g.frames;
            for (u32 i = 0; i < ENG_VB_SETS * ENG_VB_WAYS; i++)
                if (s_vb[i].key && s_vb[i].frame + 60u < g.frames && &s_vb[i] != e) eng_vb_drop(&s_vb[i]);
        }
        if (s_vb_held + cls > ENG_VB_BUDGET) return -1;
        const u32 gpu = g.be->geom_upload(g.be->user, s_vb_verts, vbytes, NULL, 0, eng_vs(layout));
        if (!gpu) return -1;
        const int same_key = e != NULL;     /* a rebuild keeps its recheck count */
        if (!e) {
            e = &set[0];
            for (u32 w = 0; w < ENG_VB_WAYS; w++) {
                if (!set[w].key) { e = &set[w]; break; }
                if (set[w].frame < e->frame) e = &set[w];
            }
        }
        if (e->key) eng_vb_drop(e);
        e->key = key; e->lo = lo; e->hi = hi; e->gpu = gpu; e->epoch = now; e->bytes = cls;
        e->content = content; e->checked = g.frames + 1u;
        if (!same_key) e->rc = 0;
        if (eng_verify(4)) { e->cpu = (u8*)malloc(vbytes); if (e->cpu) memcpy(e->cpu, s_vb_verts, vbytes); }
        s_vb_held += cls;
        s_vb_builds++; s_vb_conv_bytes += vbytes;
    }
    e->frame = g.frames;

    /* The indices stay elements: the draw's base vertex takes the block's
     * first element off on the GPU. */
    const u32 n_draw = rsx_draw_engine_topology_index_count(prim, n_occ, dc.cuts, dc.n_cuts);
    if (!n_draw) return 5;
    if (prim == RSX_PRIMITIVE_TRIANGLES) o->indices = s_vb_occ;       /* already the list */
    else {
        if (!dc_reserve_indices(n_draw)) return 5;
        rsx_draw_engine_write_topology_indices(prim, n_occ, dc.cuts, dc.n_cuts, s_vb_occ, g.indices);
        o->indices = g.indices;
    }
    o->verts = NULL;
    o->n_upload = e->hi - e->lo + 1u;
    o->n_draw = n_draw;
    o->gpu = e->gpu;
    o->vb = 1;
    o->vofs = -(int)e->lo;
    return 0;
}

/* RSX_ENG_GEOM_CACHE=0 turns the cache off (every draw converted, as before). */
/* RSX_ENG_STATS: the fetch stage split -- layout plan, key, hit check, build. */
static u64 s_gstage[4];
static u64 s_gk;                 /* the key eng_geom_get_run looked up (0 = not cacheable) */
/* 0.2.0.11: RACACIT_GEOM_VBCHURN=0 turns off the vertex-block route's churn rule (below);
 * RACACIT_GEOM_HYST=1 turns on its promotion hold-back for entries kept and lost again (eng_geom_need). */
static int s_gvbc_on = -1, s_ghyst_on = -1;
/* Unchanged sightings an entry needs before the vertex-block route lets it be kept whole again, after
 * `drops` times in a row it was kept and lost within 16 frames: none, then 4, 8, 16. A kept draw whose
 * indices or vertices keep changing every other frame went kept -> lost -> kept: each keep converted
 * the whole draw again and uploaded it, while its vertex block (the route it is on in between) only
 * reads its indices. Measured at the galacton_ship spawn view (0.2.0.11): it cut "kept and lost" from
 * ~7,100 to ~1,000 a second, but held back ~49,000 sightings a second onto the block route, whose
 * blocks were then rebuilt three times as often (490 MB/s converted); with the recheck the walker
 * still came out 1% worse a draw than without the hold-back. Off by default since 0.2.0.12. */
static inline u32 eng_geom_need(const eng_geom_entry* e) { return e->drops ? 2u << e->drops : 0u; }
static int eng_geom_get_run(const rsx_vertex_layout_plan* layout, u32 prim, int rebuild, eng_geom* o)
{
    u64 _gt = eng_rdtsc();
    o->vb = 0; o->gpu_indexed = 0;
    s_gk = 0;
    if (__builtin_expect(s_gvbc_on < 0, 0)) {
        const char* v = getenv("RACACIT_GEOM_VBCHURN"); s_gvbc_on = !(v && *v == '0');
        v = getenv("RACACIT_GEOM_HYST"); s_ghyst_on = v && *v == '1';
        v = getenv("RACACIT_GEOM_SEEN"); s_gseen_on = !(v && *v == '0');
    }
    if (s_geom_on < 0) {
        const char* e = getenv("RSX_ENG_GEOM_CACHE");
        s_geom_on = !(e && *e == '0');
        if (s_geom_on) s_geom = (eng_geom_entry*)calloc(ENG_GEOM_SETS * ENG_GEOM_WAYS, sizeof *s_geom);
        if (s_geom) {
            void* t = NULL;
            if (posix_memalign(&t, 64, (size_t)ENG_GEOM_SETS * sizeof *s_geom_meta) == 0 && t) {
                s_geom_meta = (eng_geom_meta*)t;
                memset(s_geom_meta, 0, (size_t)ENG_GEOM_SETS * sizeof *s_geom_meta);
            } else { free(s_geom); s_geom = NULL; }
        }
        if (!s_geom) s_geom_on = 0;
    }
    const u64 key = s_geom_on ? eng_geom_key(layout, prim, rebuild) : 0;
    { const u64 n_ = eng_rdtsc(); s_gstage[1] += n_ - _gt; _gt = n_; }
    if (!key) { s_geom_uncached++; const int r_ = eng_geom_build(layout, prim, rebuild, o);
                s_gstage[3] += eng_rdtsc() - _gt; return r_; }
    s_gk = key;

    eng_geom_entry* set = s_geom + (size_t)(key & (ENG_GEOM_SETS - 1u)) * ENG_GEOM_WAYS;
    eng_geom_entry* e = NULL;
    { const u64* const tag = s_geom_meta[(size_t)(key & (ENG_GEOM_SETS - 1u))].tag;
      for (u32 w = 0; w < ENG_GEOM_WAYS; w++) if (tag[w] == key) { e = &set[w]; break; } }   /* key != 0 here */
    if (s_vb_on == 2 && eng_vb_eligible(layout, rebuild)) e = NULL;
    if (e && e->state == 2) {
        int same = eng_geom_unwritten(e);
        /* No write watch (macOS): an entry already matched by content this
         * frame is not hashed again for its next draws (a shadow pass and
         * the main pass, say) -- the once-a-frame rule textures follow. */
        if (!same && !rsx_ww_on() && e->checked == g.frames + 1u) {
            same = 1;
            /* RSX_ENG_VERIFY=2: still hash it, and say if the game rewrote it within the frame. */
            if (eng_verify(2) && eng_geom_content_at(0, e->n_ranges, e->rloc, e->roff, e->rlen) != e->content) {
                same = 0;
                if (eng_verify_say("geomframe"))
                    fprintf(stderr, "[verify] geometry key %016llX rewritten within frame %u after its check%c",
                            (unsigned long long)key, g.frames, 10);
            }
        } else if (same && eng_verify(2) &&
            eng_geom_content_at(0, e->n_ranges, e->rloc, e->roff, e->rlen) != e->content) {
            same = 0;
            if (eng_verify_say("geom"))
                fprintf(stderr, "[verify] geometry key %016llX (%u ranges, first %u:0x%08X +%u) changed with no write seen (frame %u)%c",
                        (unsigned long long)key, e->n_ranges, e->n_ranges ? e->rloc[0] : 0u,
                        e->n_ranges ? e->roff[0] : 0u, e->n_ranges ? e->rlen[0] : 0u, g.frames, 10);
        }
        if (same) s_geom_ww_skips++;
        else {
            const u32 ww_now = rsx_ww_on() ? rsx_ww_epoch() : 0u;
            unsigned ci[5] = { 0 }, cv[5] = { 0 };
            const int census = __builtin_expect(s_eng_stats_on, 0) && ww_now && e->ww_epoch;
            if (census) eng_geom_census(e, ci, cv);
            if (e->icontent && dc.n_idx && !eng_verify(2) && eng_geom_vunwritten(e)) {
                same = eng_geom_icontent_at(1) == e->icontent;      /* only the indices can differ */
            } else {
                same = eng_geom_content_at(0, e->n_ranges, e->rloc, e->roff, e->rlen) == e->content;
                if (same) e->icontent = s_geom_last_ih;
            }
            if (census) {
                const int hot = ci[2] + cv[2] != 0, wr = ci[1] + ci[3] + cv[1] + cv[3] != 0;
                s_kc[(hot ? 1 : 0) | (wr ? 2 : 0)][same ? 1 : 0]++;
                for (int k = 0; k < 5; k++) { s_kcp[0][k] += ci[k]; s_kcp[1][k] += cv[k]; }
            }
            if (same) { e->ww_epoch = ww_now; e->checked = g.frames + 1u; }
        }
        if (!same) {
            /* Kept, and lost again soon: the next keep waits for more unchanged sightings (eng_geom_need). */
            const int soon = g.frames - e->stored < 16u;
            if (soon) { if (e->drops < 3u) e->drops++; } else e->drops = 0;
            e->same = 0;
            s_geom_lost++; s_geom_lost_soon += (u64)soon;
            goto geom_miss;
        }
        eng_geom_stamp(e);
        s_geom_hits++;
        s_gstage[2] += eng_rdtsc() - _gt;
        o->verts = e->verts; o->indices = e->indices;
        o->n_upload = e->n_upload; o->n_draw = e->n_draw;
        o->gpu = e->gpu;
        o->gpu_indexed = e->gpu && e->indexed && g.be->draw_cached;
        return 0;
    }

geom_miss:
    s_geom_misses++;
    { const u64 n_ = eng_rdtsc(); s_gstage[2] += n_ - _gt; _gt = n_; }
    u64 _vt = eng_rdtsc();
    #define VBST(i) do { const u64 n_ = eng_rdtsc(); s_vbst[i] += n_ - _vt; _vt = n_; } while (0)
    const int vb_ok = eng_vb_eligible(layout, rebuild);
    VBST(0);
    if (vb_ok) {
        u32 a = 0, b = 0;
        const u64 vkey = eng_vb_ahead(layout);
        const u32 n_occ = eng_vb_scan(&a, &b);
        VBST(1);
        u8 rloc[ENG_GEOM_RANGES]; u32 roff[ENG_GEOM_RANGES], rlen[ENG_GEOM_RANGES];
        const u32 nr = n_occ ? eng_vb_ranges(layout, a, b, rloc, roff, rlen, 0, 0) : 0;
        /* The full-key entry's sightings go on as on the ordinary route, and
         * a draw seen unchanged twice is still kept whole (a full-key hit
         * reads no index at all); everything before that is a block draw. */
        /* 0.2.0.11: and the ordinary route's churn rule -- four changed sightings in a row, hashed one
         * frame in 32 only -- applies here too. This route hashed every sighting of a draw it had seen
         * before, ~22k a second at the galacton_ship spawn view, skinned meshes rewritten every frame:
         * eng_geom_content was 4.8% of the walker. The block (eng_vb_get) checks its own bytes; the
         * hash only decides whether the draw is kept whole. RACACIT_GEOM_VBCHURN=0: hash them all. */
        const int churny = s_gvbc_on && e && e->state == 1 && e->churn >= 4u && (g.frames & 31u);
        const u64 content = (e && nr && !churny) ? eng_geom_content_at(2, nr, rloc, roff, rlen) : 0;
        const int equal = e && e->state == 1 && content && e->content == content;
        const int held = equal && s_ghyst_on && (u32)e->same + 1u < eng_geom_need(e);
        const int promote = equal && !held;
        VBST(2);
        const int r = (n_occ && !promote) ? eng_vb_get(layout, vkey, prim, n_occ, a, b, o) : -1;
        VBST(3);
        if (r >= 0) {
            s_gstage[3] += eng_rdtsc() - _gt;
            if (r) return r;
            if (churny && nr) {             /* not hashed: stays as it was, stamped */
                s_geom_miss_changed++; s_geom_churn_skips++;
                eng_geom_stamp(e);
                VBST(4);
                return 0;
            }
            if (!nr || (e && !content)) return r;
            if (!e) {
                u64 c2 = 0;                 /* 0.2.0.55: a first sighting stays in the set's line */
                if (s_gseen_on) {
                    if (!eng_geom_seen_again(key)) { s_geom_miss_new++; VBST(4); return 0; }
                    c2 = eng_geom_content_at(2, nr, rloc, roff, rlen);   /* its second sighting */
                    if (!c2) return 0;
                }
                e = eng_geom_victim(set);
                if (e->state == 2) eng_geom_free(e);
                e->key = key; e->content = c2; e->icontent = c2 ? s_geom_last_ih : 0; e->state = 1;
                e->churn = c2 ? 1u : 0u; e->drops = 0; e->same = 0; e->next = 0;
                eng_geom_tag(e);
                if (c2) s_geom_miss_changed++; else s_geom_miss_new++;
            } else {
                if (e->state == 2) eng_geom_free(e);
                if (equal) {                /* unchanged, held back (eng_geom_need) */
                    if (e->same < 255u) e->same++;
                    e->churn = 0;
                    s_geom_held_back++;
                } else {
                    e->same = 0;
                    if (e->churn < 255u) e->churn++;
                    s_geom_miss_changed++;
                }
                e->content = content; e->icontent = s_geom_last_ih; e->state = 1;
            }
            eng_geom_stamp(e);
            e->ww_epoch = rsx_ww_on() ? rsx_ww_epoch() : 0u;
            e->n_ranges = (u8)nr;
            memcpy(e->rloc, rloc, nr); memcpy(e->roff, roff, nr * 4u); memcpy(e->rlen, rlen, nr * 4u);
            VBST(4);
            return 0;
        }
        if (n_occ && !promote) s_vb_fallback++;
        dc.n_cuts = 0;                      /* the build pushes its own */
    }
    /* 0.2.0.29: geometry converted for this draw alone goes raw when it qualifies (eng_raw_build) -- a
     * first sighting, or one that changed last time; the second sighting of an unchanged one, which the
     * cache may keep, is converted. */
    dc.raw_want = eng_vtx_raw() && (!e || e->churn >= 1u);
    const int r = eng_geom_build(layout, prim, rebuild, o);
    dc.raw_want = 0;
    s_gstage[3] += eng_rdtsc() - _gt;
    if (r) return r;
    u8 rloc[ENG_GEOM_RANGES]; u32 roff[ENG_GEOM_RANGES], rlen[ENG_GEOM_RANGES];
    const u32 nr = eng_geom_ranges(rloc, roff, rlen);
    const u32 ww_now = rsx_ww_on() ? rsx_ww_epoch() : 0u;
    const u64 cb_ = (u64)o->n_upload * (o->raw ? 16u : eng_vs(layout));   /* bytes converted (RSX_ENG_STATS) */
    s_geom_miss_bytes += cb_;
    /* Rewritten every frame at the same place (Zolar's rain: ~1.8 MB a frame, skinning,
     * particles): after four changed sightings in a row, its content is hashed one frame in
     * 32 only, to see whether it has gone still. The hash read the whole conversion's input
     * a second time just to find it changed again. */
    if (e && e->state == 1 && e->churn >= 4 && (g.frames & 31u)) {
        s_geom_miss_changed++; s_geom_churn_skips++; s_gconv[3] += cb_;
        eng_geom_stamp(e);
        return 0;
    }
    /* First sighting: remember the key only. Ring-buffered dynamic geometry
     * comes at a new address every frame and is never seen again, so hashing
     * it here was wasted; geometry that does come back is hashed on its
     * second sighting and stored on its third. */
    /* 0.2.0.55: a first sighting stays in its set's line (eng_geom_seen_again); seen again from there,
     * the key takes a way below, hashed, as its second sighting did before. */
    const int again = !e && nr && s_gseen_on && eng_geom_seen_again(key);
    const u64 content = ((e || again) && nr) ? eng_geom_content_at(3, nr, rloc, roff, rlen) : 0;
    if (!nr || ((e || again) && !content)) { s_geom_miss_nocontent++; s_gconv[4] += cb_; return 0; }
    if (!e && !again) { s_geom_miss_new++; s_gconv[0] += cb_;
              if (__builtin_expect(s_eng_stats_on, 0)) eng_geom_newprobe(nr, rloc, roff, rlen, cb_);
              if (s_gseen_on) return 0; }
    else if (again || e->content != content) { s_geom_miss_changed++; s_gconv[1] += cb_; }
    else { s_geom_miss_promote++; s_gconv[2] += cb_; }

    if (!e) {                                   /* first sighting (RACACIT_GEOM_SEEN=0), or second: */
        e = eng_geom_victim(set);               /* content 0 = not hashed yet */
        if (e->state == 2) eng_geom_free(e);
        e->key = key; e->content = content; e->icontent = again ? s_geom_last_ih : 0; e->state = 1;
        e->churn = again ? 1u : 0u; e->drops = 0; e->same = 0; e->next = 0;
        eng_geom_tag(e);
    } else if (e->content != content) {         /* the guest rewrote it (or: second sighting) */
        if (e->state == 2) eng_geom_free(e);
        e->content = content; e->icontent = s_geom_last_ih; e->state = 1;
        if (e->churn < 255u) e->churn++;
        e->same = 0;
    } else {                                    /* seen twice unchanged: keep it */
        e->icontent = s_geom_last_ih;
        e->churn = 0;
        const u32 vbytes = o->n_upload * eng_vs(layout);
        const u64 need = (u64)vbytes + (o->indices ? (u64)o->n_draw * 4u : 0);
        /* Full: let go of what no draw has used for five seconds (at most
         * once a second). It used to stop storing anything new for the rest
         * of the session once the budget was reached. */
        if (s_geom_bytes + need > ENG_GEOM_BUDGET && s_geom_sweep_frame + 60u <= g.frames) {
            s_geom_sweep_frame = g.frames;
            for (u32 i = 0; i < ENG_GEOM_SETS * ENG_GEOM_WAYS; i++) {
                eng_geom_entry* x = &s_geom[i];
                if (x->state == 2 && x != e && x->frame + 300u < g.frames) { eng_geom_free(x); x->state = 0; eng_geom_tag(x); s_geom_swept++; }
            }
        }
        /* 0.2.0.29: a raw build is never kept (the cache holds float4): kept next time, converted. */
        if (o->raw) e->churn = 0;
        else if (s_geom_bytes + need <= ENG_GEOM_BUDGET && vbytes && eng_geom_store(e, o, vbytes))
            e->checked = g.frames + 1u;   /* just hashed (content); used with the write watch off */
    }
    eng_geom_stamp(e);
    e->ww_epoch = ww_now;
    e->n_ranges = (u8)nr;
    memcpy(e->rloc, rloc, nr); memcpy(e->roff, roff, nr * 4u); memcpy(e->rlen, rlen, nr * 4u);
    return 0;
}

/* 0.2.0.11: the next draw's entry, fetched ahead. A frame draws in nearly the order of the one before,
 * and the lookup's first two loads -- the set's tag line (s_geom_meta) and the entry it finds, in a
 * 1 + 15 MB table one draw after another -- were 3.8% of the walker in the 0.2.0.10 profile
 * (rsx_draw_engine.c:4307 / 4309 then), mostly cache misses. Each entry remembers the entry the draw
 * after it used last time (`next`); after a lookup, that one's tag line and entry are prefetched. A
 * prefetch changes no result. RACACIT_GEOM_PREFETCH=0: off. */
static int s_gpf_on = -1;
static u32 s_gprev, s_gpred;    /* index + 1: the entry the draw before used; the one it predicted */
static void eng_geom_follow(u64 key)
{
    const size_t set = (size_t)(key & (ENG_GEOM_SETS - 1u));
    const u64* const tag = s_geom_meta[set].tag;
    u32 w = 0;
    while (w < ENG_GEOM_WAYS && tag[w] != key) w++;
    if (w == ENG_GEOM_WAYS) return;                          /* not kept (dropped this draw) */
    const u32 me = (u32)(set * ENG_GEOM_WAYS + w) + 1u;
    if (__builtin_expect(s_eng_stats_on, 0) && s_gpred) { s_gpf[0]++; s_gpf[1] += s_gpred == me; }
    if (s_gprev && s_gprev != me && s_geom[s_gprev - 1u].next != me) s_geom[s_gprev - 1u].next = me;
    s_gprev = me;
    const u32 nx = s_geom[me - 1u].next;
    s_gpred = nx;
    if (nx && nx <= ENG_GEOM_SETS * ENG_GEOM_WAYS) {
        const char* const p = (const char*)&s_geom[nx - 1u];
        __builtin_prefetch(&s_geom_meta[(nx - 1u) / ENG_GEOM_WAYS], 0, 3);
        __builtin_prefetch(p, 0, 3);
        __builtin_prefetch(p + 64, 0, 3);
        __builtin_prefetch(p + 128, 0, 3);
        __builtin_prefetch(p + 192, 0, 3);
        __builtin_prefetch(p + sizeof(eng_geom_entry) - 1u, 0, 3);
    }
}
static int eng_geom_get(const rsx_vertex_layout_plan* layout, u32 prim, int rebuild, eng_geom* o)
{
    o->raw = 0;
    const int r = eng_geom_get_run(layout, prim, rebuild, o);
    if (__builtin_expect(s_gpf_on < 0, 0)) { const char* v = getenv("RACACIT_GEOM_PREFETCH"); s_gpf_on = !(v && *v == '0'); }
    if (s_gk && s_gpf_on && s_geom_meta) eng_geom_follow(s_gk);
    return r;
}

/* ---- sink ---------------------------------------------------------------- */

static void sink_begin(void* user, const rsx_dispatch* r, u32 prim)
{
    (void)user; (void)prim;
    dc_reset();
    dc.inline_dropped_at_begin = r->inline_dropped;
}

/* A malformed/unbounded group must not render a truncated primitive. */
#define ENG_MAX_IMMEDIATE_VERTICES 4096u
static void sink_immediate_vertex(void* user, const rsx_dispatch* r)
{
    (void)user;
    dc.n_packets++;
    if (!dc.fetch_ok) return;
    if (dc.n_immediate == ENG_MAX_IMMEDIATE_VERTICES) {
        dc.fetch_ok = 0;
        return;
    }
    if (dc.n_immediate == dc.cap_immediate) {
        const u32 next = dc.cap_immediate ? dc.cap_immediate * 2u : 64u;
        void* p = realloc(dc.immediate, (size_t)next * sizeof(*dc.immediate));
        if (!p) { dc.fetch_ok = 0; return; }
        dc.immediate = p;
        dc.cap_immediate = next;
    }
    for (u32 attr = 0; attr < RSX_DSP_NUM_VERTEX_ATTR; attr++) {
        float* value = dc.immediate[dc.n_immediate][attr];
        rsx_dsp_vertex_default(r, attr, value);
        /* The legacy default getter treats all-zero words as unwritten.
         * Direct and folded constants may explicitly set W/alpha to zero. */
        const u32 base = (0x1C00u + attr * 16u) >> 2;
        if (r->seen[base] || r->seen[base + 1] ||
            r->seen[base + 2] || r->seen[base + 3])
            memcpy(value, &r->regs[base], 16u);
    }
    dc.n_immediate++;
}

/* Room for one more range in *list (n used, *cap held); 0 = out of memory. */
static int eng_batch_reserve(eng_batch** list, u32 n, u32* cap)
{
    if (n < *cap) return 1;
    const u32 next = *cap ? *cap * 2u : 256u;
    eng_batch* grown = (eng_batch*)realloc(*list, (size_t)next * sizeof **list);
    if (!grown) {
        static int warned;
        if (!warned) { warned = 1; fprintf(stderr, "[rsx engine] out of memory for a draw's %u ranges: the rest are dropped%c", n, 10); }
        return 0;
    }
    *list = grown; *cap = next;
    return 1;
}

static void sink_draw_arrays(void* user, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)user; (void)r;
    dc.n_packets++;
    if (!eng_batch_reserve(&dc.arr, dc.n_arr, &dc.cap_arr)) return;
    dc.arr[dc.n_arr].first = first;
    dc.arr[dc.n_arr].count = count;
    dc.n_arr++;
}

/* INLINE_ARRAY delivers one finished stream rather than a (first, count)
 * range; queue it as an ordinary consecutive batch and let the fetch plan
 * read the vertices out of it (rsx_vertex_fetch_plan_set_inline). */
static void sink_inline_array(void* user, const rsx_dispatch* r,
                              const u8* data, u32 bytes)
{
    (void)user;
    /* Record source presence even when its declaration or length is invalid,
     * so mixed immediate/inline groups cannot draw a partial prefix. */
    dc.inl = data;
    dc.inl_bytes = bytes;
    const u32 stride = rsx_vertex_inline_layout(r, NULL);
    if (!stride || bytes < stride) return;
    dc.n_packets++;
    if (!eng_batch_reserve(&dc.arr, dc.n_arr, &dc.cap_arr)) return;
    dc.arr[dc.n_arr].first = 0;
    dc.arr[dc.n_arr].count = bytes / stride;
    dc.n_arr++;
}

static void sink_draw_index(void* user, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)user; (void)r;
    dc.n_packets++;
    if (!eng_batch_reserve(&dc.idx, dc.n_idx, &dc.cap_idx)) return;
    dc.idx[dc.n_idx].first = first;
    dc.idx[dc.n_idx].count = count;
    dc.n_idx++;
}

/* Which texture units this draw binds, and from where: a unit naming a
 * registered colour surface samples that live target rather than guest
 * memory (every post-process, shadow and reflection in a PS3 title is a
 * render-to-texture read back through a texture unit), a unit naming a
 * tracked zeta in DEPTH24_D8 samples its snapshot, and everything else is a
 * guest upload (rsx_live_draw.c:5986-6062). */
/* RSX_ENG_TRACE_TARGETS=1: the frame's layout -- draws per colour target set,
 * in first-use order, with the depth buffer and antialias mode each used. */
static struct { u32 slot, n, zslot, aa, count; } s_tt[48];
static u32 s_tt_n = 0;
/* RSX_ENG_TRACE_PER_PIPE=<n>: at most n traced draws per pipeline key, so one
 * busy pipeline (heat-haze quads) does not use up RSX_ENG_TRACE_MAX. */
static int eng_trace_per_pipe_ok(u64 key)
{
    static long per = -2;
    if (per == -2) { const char* e = getenv("RSX_ENG_TRACE_PER_PIPE"); per = e ? atol(e) : -1; }
    if (per < 0) return 1;
    static struct { u64 k; long n; } seen[512]; static int ns;
    for (int i = 0; i < ns; i++) if (seen[i].k == key) return seen[i].n++ < per;
    if (ns < 512) { seen[ns].k = key; seen[ns].n = 1; ns++; return per > 0; }
    return 0;
}

/* RSX_ENG_STATS=1: where draws go. sink_end leaves silently on eight paths, and
 * a frame of thousands of draws that shows nothing looks the same whichever
 * one took them. Counted always (cheap), printed every 120 presents. */
/* RSX_ENG_CLEAR_LOG=1 with RSX_ENG_TRACE_FILE: the clears of the two frames
 * after each trace trigger (targets, depth buffer, values). */
static u32 s_clearlog_from = ~0u;
static u64 s_eng_drop[10];
#define ENG_DROP(i) (s_eng_drop[i]++)
static void eng_stage_report(void);
static void eng_stats_report(void)
{
    static int on = -1;
    if (on < 0) on = getenv("RSX_ENG_STATS") ? 1 : 0;
    if (!on) return;
    static const char* name[10] = { "needs-expansion", "bad-topology", "no-verts", "fetch-failed",
                                    "topology-rebuild", "zero-count", "no-target", "no-pipeline", "submitted",
                                    "alpha-never" };
    fprintf(stderr, "[rsx engine] draws:");
    for (int i = 0; i < 10; i++) { fprintf(stderr, " %s=%llu", name[i], (unsigned long long)s_eng_drop[i]); s_eng_drop[i] = 0; }
    fprintf(stderr, "\n");
    fprintf(stderr, "[rsx engine] fragment programs with no end: %llu walks found none%c",
            (unsigned long long)s_fp_zero_walks, 10);
    s_fp_zero_walks = 0;
    eng_stage_report();
#ifdef PS3RECOMP_RSX_VULKAN
    { extern void rsx_vulkan_engine_stats_report(void); rsx_vulkan_engine_stats_report(); }
#endif
}

/* RSX_ENG_ZSTAT=<period>: one frame in <period>, the values of each depth
 * snapshot a draw samples (read back from the GPU): min / max / mean and how
 * much of it is still the far plane. A diagnostic for shadow compares. */
static u64 s_frame_serial;          /* g.surf_serial when the frame began (eng_present) */
static void eng_zstat(u32 slot, u32 snap, const char* why)
{
    static long per = -1; static u32 last_frame = ~0u, n_this = 0;
    if (per < 0) { const char* e = getenv("RSX_ENG_ZSTAT"); per = e ? atol(e) : 0; }
    if (per <= 0 || g.frames % (u32)per != 0 || !g.be->readback) return;
    static u32 done_off[32];
    if (last_frame != g.frames) { last_frame = g.frames; n_this = 0; }
    const eng_zdepth* z = &g.zdepths[slot];
    for (u32 i = 0; i < n_this; i++) if (done_off[i] == z->offset) return;   /* once per address a frame */
    if (n_this >= 32) return;
    done_off[n_this++] = z->offset;
    if (snap && snap == z->zview) { snap = eng_zdepth_snapshot(slot); if (!snap) return; }   /* only a copy can be read back */
    const u32 w = z->snap_w ? z->snap_w : (z->used_w ? z->used_w : z->w);
    const u32 h = z->snap_h ? z->snap_h : (z->used_h ? z->used_h : z->h);
    float* px = (float*)malloc((size_t)w * h * 4u);
    if (!px) return;
    memset(px, 0, (size_t)w * h * 4u);
    g.be->readback(g.be->user, snap, 0, 0, w, h, px, w * 4u);
    double mn = 1e30, mx = -1e30, sum = 0; u64 far_ = 0;
    for (u64 i = 0; i < (u64)w * h; i++) { const double v = px[i]; if (v < mn) mn = v; if (v > mx) mx = v; sum += v; if (v >= 0.999999) far_++; }
    fprintf(stderr, "[zstat] frame %u %s 0x%08X %ux%u: min %.6f max %.6f mean %.6f far %.1f%% centre %.6f | used %ux%u alloc %ux%u written %s%c",
            g.frames, why, z->offset, w, h, mn, mx, sum / ((double)w * h), 100.0 * (double)far_ / ((double)w * h),
            px[(size_t)(h / 2) * w + w / 2], z->used_w, z->used_h, z->w, z->h,
            z->last_write > s_frame_serial ? "this frame" : "earlier", 10);
    /* RSX_ENG_ZDUMP=<dir>: and as a PGM image (0 = near, 255 = far). */
    { const char* dir = getenv("RSX_ENG_ZDUMP");
      if (dir && *dir) {
          char path[512]; snprintf(path, sizeof path, "%s/z_%08X_%u_%ux%u.pgm", dir, z->offset, g.frames, w, h);
          FILE* f = fopen(path, "wb");
          if (f) { fprintf(f, "P5 %u %u 255%c", w, h, 10);
                   for (u64 i = 0; i < (u64)w * h; i++) { float v = px[i] < 0 ? 0 : px[i] > 1 ? 1 : px[i]; fputc((int)(v * 255.0f + 0.5f), f); }
                   fclose(f); }
          snprintf(path, sizeof path, "%s/z_%08X_%u_%ux%u.f32", dir, z->offset, g.frames, w, h);
          f = fopen(path, "wb");
          if (f) { fwrite(px, 4, (size_t)w * h, f); fclose(f); } } }
    free(px);
}


/* RSX_ENG_TRACE_PERIOD=<n>: the RSX_ENG_TRACE_* traces only in frames that
 * are multiples of n (lines up with RSX_ENG_PROBE's period). */
static int eng_trace_period_ok(void)
{
    static long per = -1;
    if (per < 0) { const char* e = getenv("RSX_ENG_TRACE_PERIOD"); per = e ? atol(e) : 0; }
    return per <= 0 || g.frames % (u32)per == 0;
}
/* RSX_ENG_TRACE_W=<width>: the trace also follows every target that wide. */
static int eng_trace_width_ok(u32 w)
{
    static long tw = -1;
    if (tw < 0) { const char* e = getenv("RSX_ENG_TRACE_W"); tw = e ? atol(e) : 0; }
    return tw > 0 && w == (u32)tw;
}
static const char* s_tex_src[RSX_BE_MAX_TEXTURES];   /* what each unit was bound from (RSX_ENG_TRACE_*) */
static u64 s_tsub[4], s_tsub_n;   /* texture stage: decode, memo, (rest), vertex units; non-memo units */
typedef struct { rsx_dsp_texture t; u32 handle; rsx_be_sampler_desc samp; u32 frame, epoch; int valid;
                 int rt; u32 slot; u32 gen; int enabled;
                 int full;      /* full: resolved for a HUD draw (eng_tex_full) */
                 int zdrawn;    /* 0.2.0.26: a colour target with a depth buffer at its address (see below) */
                 int multi;     /* 0.2.0.27: one of several colour targets at its address (see below) */
               } eng_unit_memo;
/* 0.2.0.26: a colour-target memo made with a depth buffer at the same address stands only while that target
 * stays drawn: a target drawn into is what the long way picks over the depth buffer (its depth-as-colour
 * read is for a colour twin nothing has drawn). Its flag goes back to 0 only with a new bind epoch.
 * 0.2.0.27: one made with other colour targets at the address stands while the long way's choice among them
 * (eng_surface_find: the newest of the texture's size, else the newest) is still that target. */
static inline int eng_memo_rt_stands(const eng_unit_memo* mm)
{
    if (mm->zdrawn && !(mm->slot < g.n_surfaces && g.surfaces[mm->slot].color_written)) return 0;
    if (mm->multi && eng_surface_find(mm->t.location, mm->t.offset, mm->t.width, mm->t.height) != mm->slot) return 0;
    return 1;
}
static u32 s_tex_src_slot[RSX_BE_MAX_TEXTURES];   /* the colour target a unit sampled (trace) */
/* Units that sample a colour target whose last draw packed it as sRGB. */
static u32 s_tex_srgb_src;
/* This draw's targets that it also samples, through a copy (sink_bind_textures):
 * its own write leaves that copy current (sink_end). */
static u32 s_own_read[RSX_BE_MAX_COLOR_TARGETS], s_n_own_read;
/* RSX_ENG_SNAP_REUSE=0: a fresh copy for every draw that reads its own target. */
static int eng_snap_reuse(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RSX_ENG_SNAP_REUSE"); on = !(e && *e == '0'); }
    return on;
}
/* A target or depth buffer a draw SAMPLES is in use as much as one it draws
 * into. Only binds counted before, so a target drawn once and read every
 * frame since (an environment map, a cached UI layer) looked idle: once the
 * game had streamed in enough new targets to fill the list -- a few minutes
 * of play in A Crack in Time -- it was the one recycled, and every read of it
 * from then on decoded raw VRAM instead (stripes, noise, neon). */
static inline void eng_surf_touch(u32 i) { if (i < g.n_surfaces) g.surfaces[i].last_use = ++g.surf_serial; }
/* The game has written this depth buffer's memory since our last depth
 * write or clear into it: on the PS3 that memory now holds the game's bytes
 * (VRAM a shadow map used, reused for streamed level textures), so neither a
 * colour read (depth as colour) nor a depth read may take the stale GPU copy.
 * Only pages wholly inside the buffer count -- a neighbour's writes to a
 * shared edge page must not hide a live shadow map. Once per frame. */
static int eng_zdepth_overwritten(u32 i)
{
    if (i >= g.n_zdepths) return 0;
    eng_zdepth* z = &g.zdepths[i];
    if (!rsx_ww_on() || !z->handle || !z->last_write || !z->ww_epoch) return 0;
    if (z->ww_check_frame == g.frames + 1u) return z->ww_stale;
    z->ww_check_frame = g.frames + 1u;
    const u32 span = z->w * z->h * 4u;
    const u8* p = eng_guest_ptr(NULL, z->location, z->offset, span);
    u8 st = 0;
    if (p) {
        const uintptr_t a = ((uintptr_t)p + 4095u) & ~(uintptr_t)4095u;
        const uintptr_t e = ((uintptr_t)p + span) & ~(uintptr_t)4095u;
        if (e > a && rsx_ww_watched((const void*)a, (unsigned)(e - a)) &&
            rsx_ww_guest_written_since((const void*)a, (unsigned)(e - a), z->ww_epoch)) st = 1;
    }
    if (st && !z->ww_stale) { static unsigned long long n; ++n;
        if (n <= 24 || (n & (n - 1)) == 0)
            fprintf(stderr, "[rsx engine] depth %u:0x%08X %ux%u overwritten by the game since its last write: reads decode memory (%llu so far)%c",
                    z->location, z->offset, z->w, z->h, n, 10); }
    z->ww_stale = st;
    return st;
}

/* A compressed (DXT) texture read resolved to a render target or a depth
 * buffer: no draw produces DXT, so this is a level texture shadowed by a
 * stale GPU object -- the neon/striped signature. Logged per address. */
static void eng_tex_suspect(const rsx_dsp_texture* t, const char* src, u32 w, u32 h)
{
    const u32 f = t->format & 0x9Fu;
    if (f != 0x86u && f != 0x87u && f != 0x88u) return;
    static u32 seen[64]; static u32 ns; static unsigned long long n;
    ++n;
    for (u32 i = 0; i < ns; i++) if (seen[i] == t->offset) return;
    if (ns < 64u) seen[ns++] = t->offset; else return;
    fprintf(stderr, "[tex-suspect] frame %u: DXT texture %u:0x%08X %ux%u fmt 0x%02X bound from a %s (%ux%u) -- %llu such reads%c",
            g.frames, t->location, t->offset, t->width, t->height, t->format, src, w, h, n, 10);
}

static inline void eng_z_touch(u32 i) { if (i < g.n_zdepths) g.zdepths[i].last_use = ++g.surf_serial; }
static eng_unit_memo s_unit_memo[RSX_BE_MAX_TEXTURES];
/* A colour target bigger than the texture a unit declares at its address:
 * the texture is its top-left width x height, which is what the RSX reads
 * (rows at the target's pitch). The fraction goes to fp_texp[u].xy. A Crack
 * in Time copies one screen patch per heat-haze particle into a copy target
 * sized for the largest patch so far; sampled whole, each particle showed a
 * stretched block of the scene with the unwritten rows below it in black. */
static float s_tex_sub[RSX_BE_MAX_TEXTURES][2];
/* A colour target read through Y16_X16 (0x95): the RSX takes each 32-bit
 * texel's bytes as two 16-bit numbers -- A:R and G:B -- where a sampled RGBA8
 * view gives four 8-bit ones. A Crack in Time copies its scene depth (read as
 * colour) into a 512x352 ARGB8 target and its water reads it back this way
 * for the depth under the surface; with four bytes in place of two halves
 * every pixel came out "deep": flat opaque teal. The unit is bound with an
 * identity view and fp_texp[u].z carries the remap for the shader to apply
 * after rebuilding the halves (rsx_texmode): 16 | sel A,R,G,B << 5,8,11,14,
 * each sel 0..3 = component of (Y, X, 0, 1), 4 = zero, 5 = one. */
static u32 s_tex_reint[RSX_BE_MAX_TEXTURES];
static inline u32 eng_tex_reint_code(const rsx_dsp_texture* t, u32 slot)
{
    if ((t->format & 0x9Fu) != 0x95u || slot >= g.n_surfaces || g.surfaces[slot].fmt != RSX_BE_FMT_R8G8B8A8) return 0;
    u8 sel[4];
    rsx_texture_component_remap(t->remap & 0xFFFFu, 0x95u, sel);
    return 16u | ((u32)sel[0] << 5) | ((u32)sel[1] << 8) | ((u32)sel[2] << 11) | ((u32)sel[3] << 14);
}
/* A copy target read as a smaller texture with clamped addressing (CLAMP,
 * CLAMP_TO_EDGE, MIRROR_ONCE*): the RSX clamps at the texture's own edge, the
 * sampler here at the target's, past texels no blit filled. A Crack in Time's
 * Dynamo of Doom copies the scene into 0x0205F100 (464x352 of a 512x512
 * target) and bends it through a lens; the bent reads past the right edge came
 * out a black band. The target's texels past the texture become copies of its
 * last column and row, once per texture size and target write. Only copy
 * targets: what lies past the texture there is no image the game drew. */
static void eng_copy_target_edges(const rsx_dsp_texture* t, u32 slot)
{
    if (slot >= g.n_surfaces || !g.be->blit) return;
    eng_surface* s = &g.surfaces[slot];
    const u32 w = t->width, h = t->height;
    if (s->rsx_fmt || !s->copy_h || !s->handle || !w || !h || h > s->copy_h || w > s->w || h > s->h ||
        (w == s->w && h == s->h)) return;
    if (s->edge_w == w && s->edge_h == h && s->edge_serial == s->last_write) return;
    const u32 ws = t->wrap & 0xFu, wt = (t->wrap >> 8) & 0xFu;
    const int cs = ws == 3u || ws == 5u || ws == 6u || ws == 8u, ct = wt == 3u || wt == 5u || wt == 6u || wt == 8u;
    if (cs && w < s->w) g.be->blit(g.be->user, s->handle, w - 1u, 0, 1, h, s->handle, w, 0, s->w - w, h);
    if (ct && h < s->h) g.be->blit(g.be->user, s->handle, 0, h - 1u, w, 1, s->handle, 0, h, w, s->h - h);
    if (cs && ct && w < s->w && h < s->h)
        g.be->blit(g.be->user, s->handle, w - 1u, h - 1u, 1, 1, s->handle, w, h, s->w - w, s->h - h);
    s->edge_w = w; s->edge_h = h; s->edge_serial = s->last_write;
}

/* What eng_tex_sub_set gives unit u, without setting it (0.2.0.25: the texture reuse's verify). */
static inline void eng_tex_sub_calc(const rsx_dsp_texture* t, u32 slot, float* xo, float* yo, u32* reint)
{
    float x = 1.0f, y = 1.0f;
    if (slot < g.n_surfaces) {
        const eng_surface* s = &g.surfaces[slot];
        if (t->width && s->w > t->width) x = (float)t->width / (float)s->w;
        if (t->height && s->h > t->height) y = (float)t->height / (float)s->h;
    }
    *xo = x; *yo = y; *reint = eng_tex_reint_code(t, slot);
}
static inline void eng_tex_sub_set(u32 u, const rsx_dsp_texture* t, u32 slot)
{
    eng_copy_target_edges(t, slot);
    eng_tex_sub_calc(t, slot, &s_tex_sub[u][0], &s_tex_sub[u][1], &s_tex_reint[u]);
}
/* The units the draw's fragment program samples; every unit for the built-in
 * program. A title leaves units of earlier passes enabled -- its display
 * buffer, a depth buffer -- and resolving each of those for every draw (a
 * colour target with a depth buffer at its address, a depth buffer read as
 * colour) was most of the texture stage: Axiom, ~3 such units a draw. A unit
 * the program never samples cannot change the picture. */
static u32 eng_fp_tex_mask(void)
{
    const u8* vp = NULL; const u8* fp = NULL; u32 vi = 0, fs = 0;
    if (!eng_guest_programs(&vp, &vi, &fp, &fs)) return 0xFFFFu;
    if (s_fpc.valid && s_fpm_cur && s_fpm_cur->ptr == fp && s_fpm_cur->size == fs) {
        if (!s_fpm_cur->mask_ok) { s_fpm_cur->mask = rsx_fp_texture_mask(fp, fs); s_fpm_cur->mask_ok = 1; }
        return s_fpm_cur->mask;
    }
    static u32 c_serial = ~0u, c_mask; static const u8* c_ptr;
    if (c_serial != s_fpc.serial || c_ptr != fp || !s_fpc.valid) {
        c_mask = (s_fpc_mask_serial && s_fpc_mask_serial == s_fpc.serial && s_fpc.ptr == fp && s_fpc.size == fs)
               ? s_fpc_mask : rsx_fp_texture_mask(fp, fs);
        c_serial = s_fpc.serial; c_ptr = fp;
    }
    return c_mask;
}

/* Does this draw sample its textures at every mip level? Yes when texture
 * quality drops levels and the draw goes into one of the game's display
 * buffers: A Crack in Time draws the HUD, its text and the menus there, after
 * the 3D frame (which it draws at 960x704 elsewhere); see eng_tex_skip_levels. */
static int eng_tex_full(const u32* target_slots, u32 n_targets)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("RACACIT_TEX_QUALITY_HUD"); on = !(e && *e == '0'); }
    if (!on || !n_targets || !eng_tex_quality() || target_slots[0] >= g.n_surfaces) return 0;
    const eng_surface* s = &g.surfaces[target_slots[0]];
    for (u32 i = 0; i < 8u; i++)
        if (g.display_buffers[i].valid && g.display_buffers[i].offset == s->offset &&
            g.display_buffers[i].location == s->location)
            return 1;
    return 0;
}

/* 0.2.0.25: which draws sink_bind_textures may answer with the draw before's textures. At the galacton_ship
 * spawn view 87% of the draws bind the textures of the one before, yet only 48% were reused (0.2.0.23
 * RSX_ENG_STATS): a draw counted as reusable only when every unit it samples came from a texture-cache memo
 * or was disabled. Two kinds of unit never did:
 *   - a unit resolved the long way from the texture cache: the first draw of every material, though it
 *     leaves the same memo the next draw hits (RACACIT_TEX_REUSE_LONG=0: not counted, as before);
 *   - a colour target read through its memo (the only target at that address, no depth buffer there):
 *     A Crack in Time's material pass reads its light buffer this way in every draw. Its answer is the
 *     memo's for as long as the memo stands (same slot, registers and bind epoch) and the game has not
 *     written the target's memory; sink_bind_textures replays what the memo hit does each draw (the
 *     target's use stamp, its scale and reinterpretation in fp_texp, its sRGB bit) and checks those
 *     conditions first (RACACIT_TEX_REUSE_RT=0: not reused, as before).
 * RACACIT_TEX_REUSE=2 verifies both (the long answer, its fp_texp inputs included, against the reuse). */
static int s_txr_long_on = -1, s_txr_rt_on = -1;
static u32 s_bt_rt_units;   /* the units of the last sink_bind_textures_full answered by a colour-target memo */
/* RSX_ENG_STATS: what each unit the full path resolved came from -- [0] texture-cache memo, [1] colour-target
 * memo, [2] long way, texture cache, memo made, [3] the same, no memo (an upload moved the bind epoch),
 * [4] long way, colour target, memo made, [5] the same, no memo, [6] depth as colour, [7] depth snapshot,
 * [8] own target copy, [9] disabled. */
static u64 s_tsrc[10];
static u64 s_rtnm[4];   /* 0.2.0.27, RSX_ENG_STATS: [5]'s refusals -- [1] depth format, [2] depth buffer there, [3] other targets */
static u32 sink_bind_textures_full(const u32* target_slots, u32 n_targets,
                                   u32 current_zslot, u32 fp_mask,
                                   u32 textures[RSX_BE_MAX_TEXTURES],
                                   rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES], int* reusable)
{
    u32 mask = 0;
    u32 n_plain = 0;   /* units answered by a texture-cache memo or disabled: what sink_bind_textures may reuse */
    u32 rt_units = 0;  /* units answered by a colour-target memo, or resolved to one that left a memo (0.2.0.25) */
    u32 tc_units = 0;  /* units bound from the texture cache (s_tex_src "texture cache") */
    u32 memo_t = 0;    /* units whose s_unit_memo[u].t is their registers decoded now */
    if (__builtin_expect(s_txr_long_on < 0, 0)) {
        const char* e = getenv("RACACIT_TEX_REUSE_LONG"); s_txr_long_on = !(e && *e == '0');
        e = getenv("RACACIT_TEX_REUSE_RT"); s_txr_rt_on = !(e && *e == '0');
    }
    s_texp_serial++;
    s_tex_srgb_src = 0;
    s_n_own_read = 0;
    const int full = eng_tex_full(target_slots, n_targets);
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        s_tex_sub[u][0] = s_tex_sub[u][1] = 1.0f;
        s_tex_reint[u] = 0;
        if (!((fp_mask >> u) & 1u)) continue;
        rsx_dsp_texture t;
        u64 _tt = eng_rdtsc();
        s_tex_src[u] = "";
        /* Registers unchanged since the unit was resolved (tex_gen), and
         * nothing it depended on changed: the same answer, without decoding. */
        { eng_unit_memo* mm = &s_unit_memo[u];
          int own = 0;
          if (mm->valid && mm->rt)
              for (u32 k = 0; k < n_targets; k++) if (target_slots[k] == mm->slot) own = 1;
          if (mm->valid && mm->gen == g.rsx.tex_gen[u] && !own && mm->epoch == g.bind_epoch &&
              (mm->rt || (mm->frame == g.frames && mm->full == full)) &&
              !(mm->rt && (eng_surface_overwritten(mm->slot) || !eng_memo_rt_stands(mm)))) {
              s_tsub[1] += eng_rdtsc() - _tt;
              if (!mm->enabled) { n_plain++; if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[9]++; continue; }
              n_plain += !mm->rt;
              mask |= 1u << u;
              textures[u] = mm->handle; samplers[u] = mm->samp; s_memo_hits++;
              s_tex_src[u] = mm->rt ? "colour target" : "texture cache";
              s_tex_src_slot[u] = mm->slot;
              memo_t |= 1u << u;
              if (mm->rt) { rt_units |= 1u << u; eng_surf_touch(mm->slot); eng_tex_sub_set(u, &mm->t, mm->slot);
                            if (g.surfaces[mm->slot].srgb_written) s_tex_srgb_src |= 1u << u; }
              else tc_units |= 1u << u;
              if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[mm->rt ? 1 : 0]++;
              continue;
          } }
        rsx_dsp_get_texture(&g.rsx, u, &t);
        { const u64 _n = eng_rdtsc(); s_tsub[0] += _n - _tt; _tt = _n; }
        if (!t.enabled) {
            eng_unit_memo* mm = &s_unit_memo[u];
            mm->valid = 1; mm->enabled = 0; mm->rt = 1; mm->slot = ENG_INVALID; mm->zdrawn = 0; mm->multi = 0;
            mm->gen = g.rsx.tex_gen[u]; mm->epoch = g.bind_epoch;
            mm->t = t; mm->handle = 0;                  /* nothing of an earlier answer survives */
            n_plain++;
            if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[9]++;
            continue;
        }
        mask |= 1u << u;
        /* The unit resolved to the texture cache last time, with the same
         * registers, this frame, and nothing that could redirect it since:
         * the same texture and sampler. Most draws rebind what the one
         * before bound; resolving every unit again was ~a third of a draw. */
        { eng_unit_memo* mm = &s_unit_memo[u];
          int own = 0;
          if (mm->valid && mm->rt)
              for (u32 k = 0; k < n_targets; k++) if (target_slots[k] == mm->slot) own = 1;
          if (mm->valid && mm->enabled && !own && (mm->rt || (mm->frame == g.frames && mm->full == full)) && mm->epoch == g.bind_epoch &&
              !(mm->rt && (eng_surface_overwritten(mm->slot) || !eng_memo_rt_stands(mm))) && !memcmp(&mm->t, &t, sizeof t)) {
              n_plain += !mm->rt;
              textures[u] = mm->handle; samplers[u] = mm->samp; s_memo_hits++;
              s_tex_src[u] = mm->rt ? "colour target" : "texture cache";
              s_tex_src_slot[u] = mm->slot;
              memo_t |= 1u << u;
              if (mm->rt) { rt_units |= 1u << u; eng_surf_touch(mm->slot); eng_tex_sub_set(u, &mm->t, mm->slot);
                            if (g.surfaces[mm->slot].srgb_written) s_tex_srgb_src |= 1u << u; }
              else tc_units |= 1u << u;
              if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[mm->rt ? 1 : 0]++;
              mm->gen = g.rsx.tex_gen[u];
              s_tsub[1] += eng_rdtsc() - _tt;
              continue;
          }
          mm->valid = 0; }
        s_tsub[1] += eng_rdtsc() - _tt; s_tsub_n++;
        eng_decode_sampler(t.filter, t.wrap, t.control0, &samplers[u]);
        samplers[u].border = t.border_color;
        samplers[u].border_class = eng_border_class(t.format, t.border_color);   /* upstream (Metal) */
        if (s_n_clip_win) (void)eng_clip_window_tex(&t);   /* a window of a target: ToD's slow time */

        /* A colour read of a depth buffer whose colour twin nothing has drawn
         * into: its raw D24S8 bytes (eng_zdepth_as_color). */
        if (!eng_is_depth_fmt(t.format)) {
            u32 zi = ENG_INVALID;
            for (u32 i = eng_z_first(t.location, t.offset); i != ENG_INVALID; i = eng_z_next(i))
                if (g.zdepths[i].handle && g.zdepths[i].had_write && !eng_zdepth_overwritten(i)) { zi = i; break; }
            if (zi != ENG_INVALID) {
                int twin_drawn = 0;
                for (u32 i = eng_surf_first(t.location, t.offset); i != ENG_INVALID; i = eng_surf_next(i))
                    if (g.surfaces[i].color_written) { twin_drawn = 1; break; }
                if (!twin_drawn) {
                    const u32 ac = eng_zdepth_as_color(zi);
                    if (ac) {
                        const u32 view = g.be->surface_view
                            ? g.be->surface_view(g.be->user, ac, t.remap & 0xFFFFu, t.format) : 0;
                        textures[u] = view ? view : ac;
                        s_tex_src[u] = "depth as colour"; if (g.zdepths[zi].snapshot || g.zdepths[zi].zview) eng_zstat(zi, g.zdepths[zi].zview ? g.zdepths[zi].zview : g.zdepths[zi].snapshot, "as-colour");
                        eng_tex_suspect(&t, "depth buffer", g.zdepths[zi].w, g.zdepths[zi].h);
                        eng_z_touch(zi);
                        if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[6]++;
                        continue;
                    }
                }
            }
        }

        /* A depth-format read wants whichever was written last at that
         * address: the depth buffer, unless a colour draw came after it. A
         * Crack in Time's shadow passes bind a colour target at each shadow
         * map's own address with colour writes off, and its bloom later
         * reuses the start of the shadow pool as a colour target; picking the
         * colour target there handed the shadow compare a never-written image
         * (depth 0) -- Ratchet's whole shadow volume came out shadowed. */
        if (eng_is_depth_fmt(t.format)) {
            u64 colour_last = 0;
            for (u32 i = eng_surf_first(t.location, t.offset); i != ENG_INVALID; i = eng_surf_next(i))
                if (g.surfaces[i].color_written && g.surfaces[i].last_write > colour_last)
                    colour_last = g.surfaces[i].last_write;
            for (u32 i = eng_z_first(t.location, t.offset); i != ENG_INVALID; i = eng_z_next(i))
                if (current_zslot != i && g.zdepths[i].had_write && g.zdepths[i].last_write > colour_last &&
                    !eng_zdepth_overwritten(i)) {
                    const u32 snap = eng_zdepth_read(i, t.width, t.height);
                    if (snap) { textures[u] = snap; s_tex_src[u] = "depth snapshot (recent)"; eng_zstat(i, snap, "compare"); eng_z_touch(i); }
                    break;
                }
            if (textures[u]) { if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[7]++; continue; }
        }

        int sampled = -1;
        /* A compressed (DXT) texture is never a render target -- no draw
         * produces DXT -- so it decodes memory even when a target sits at its
         * address, as the RSX would. The install movie's subtitle bar (Qwark,
         * gc1_nstal_fmv) is a quad textured with a 16x16 DXT1 at local 0x0,
         * which is display buffer 0: sampled as that target, the bar showed
         * the picture on every other flip (the "black flicker at the bottom";
         * owner, 0.8). Decoded, it is black, as on the PS3. */
        const u32 tfmt = t.format & 0x9Fu;
        const int dxt = tfmt == 0x86u || tfmt == 0x87u || tfmt == 0x88u;
        if (dxt && eng_surface_find(t.location, t.offset, t.width, t.height) != ENG_INVALID)
            eng_tex_suspect(&t, "colour target (decoded from memory instead)", t.width, t.height);
        for (u32 i = dxt ? ENG_INVALID : eng_surface_find(t.location, t.offset, t.width, t.height); i != ENG_INVALID; ) {
            /* Not one this draw writes: reading a target a pass is writing
             * is undefined on every API, and an MRT set writes more than
             * one of them. */
            int own = 0;
            for (u32 k = 0; k < n_targets; k++) if (target_slots[k] == i) own = 1;
            if (own) {
                /* Sample a copy taken now: what the target held before this
                 * draw, which is what an in-place pass (a multisample resolve
                 * into the buffer it reads) needs. Without a copy the texture
                 * cache read guest memory, which the GPU never wrote: black. */
                /* Taken again only when something other than a draw reading
                 * the copy has written the target since. A run of distortion
                 * draws (the Rift Inducer's vortex, the time bomb's sphere)
                 * copied the whole scaled target for every draw: a full-screen
                 * copy and a full GPU barrier each. Those draws now share one
                 * copy, as the RSX's texture cache would give them; anything
                 * else drawn, cleared or blitted into the target takes a new one. */
                eng_surface* sf = &g.surfaces[i];
                u32 snap = 0;
                if (eng_snap_reuse() && sf->own_snap && sf->own_snap_of == sf->handle && sf->own_snap_at == sf->last_write)
                    snap = sf->own_snap;
                else if (g.be->color_snapshot) {
                    snap = g.be->color_snapshot(g.be->user, sf->handle, sf->w, sf->h);
                    sf->own_snap = snap; sf->own_snap_of = sf->handle; sf->own_snap_at = sf->last_write;
                }
                if (snap) {
                    textures[u] = snap; sampled = -2; s_tex_src[u] = "own target copy"; eng_surf_touch(i);
                    if (s_n_own_read < RSX_BE_MAX_COLOR_TARGETS) s_own_read[s_n_own_read++] = i;
                }
                break;
            }
            /* A target the GPU never wrote (created by a pass with colour
             * writes off -- the shadow passes bind one at each shadow map's
             * address -- and never cleared) holds only the guest memory it was
             * seeded with: guest memory is the truth, and once the game streams
             * level textures into that memory the target is a stale RGBA copy
             * of old bytes -- the neon/striped textures after menus, vendors
             * and long play. Use one at that address the GPU did write, or
             * decode memory. */
            if (!g.surfaces[i].last_write) {
                u32 alt = ENG_INVALID;
                for (u32 j = eng_surf_first(t.location, t.offset); j != ENG_INVALID; j = eng_surf_next(j))
                    if (g.surfaces[j].last_write && (alt == ENG_INVALID || g.surfaces[j].last_write > g.surfaces[alt].last_write))
                        alt = j;
                { static unsigned long long n_unw; ++n_unw;
                  if (n_unw <= 24 || (n_unw & (n_unw - 1)) == 0)
                      fprintf(stderr, "[rsx engine] texture %u:0x%08X %ux%u fmt 0x%02X: the target there (%ux%u) was never drawn or cleared -> %s (%llu so far)%c",
                              t.location, t.offset, t.width, t.height, t.format, g.surfaces[i].w, g.surfaces[i].h,
                              alt != ENG_INVALID ? "another target there" : "decoding memory", n_unw, 10); }
                if (alt == ENG_INVALID) { sampled = -1; break; }
                i = alt;
                own = 0;
                for (u32 k = 0; k < n_targets; k++) if (target_slots[k] == i) own = 1;
                if (own) { sampled = -1; break; }
            }
            sampled = eng_surface_overwritten(i) ? -1 : (int)i;
            if (sampled < 0) { static unsigned long long n_ow; ++n_ow;
                if (n_ow <= 24 || (n_ow & (n_ow - 1)) == 0)
                    fprintf(stderr, "[rsx engine] texture %u:0x%08X %ux%u fmt 0x%02X: target there overwritten by the game -> decoding memory (%llu so far)%c",
                            t.location, t.offset, t.width, t.height, t.format, n_ow, 10); }
            break;
        }
        if (sampled == -2) { if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[8]++; continue; }   /* own target: snapshot bound */
        if (sampled >= 0 && eng_is_depth_fmt(t.format)) {
            static long per = -1; if (per < 0) { const char* e = getenv("RSX_ENG_ZSTAT"); per = e ? atol(e) : 0; }
            if (per > 0 && g.frames % (u32)per == 0)
            { fprintf(stderr, "[zstat] frame %u depth-format read of 0x%08X %ux%u bound COLOUR target %ux%u (written %d);",
                        g.frames, t.offset, t.width, t.height, g.surfaces[sampled].w, g.surfaces[sampled].h,
                        g.surfaces[sampled].color_written);
              for (u32 i = eng_z_first(t.location, t.offset); i != ENG_INVALID; i = eng_z_next(i))
                  fprintf(stderr, " zdepth %u %ux%u used %ux%u had_write %d current %d handle %u", i, g.zdepths[i].w, g.zdepths[i].h,
                          g.zdepths[i].used_w, g.zdepths[i].used_h, g.zdepths[i].had_write, i == current_zslot, g.zdepths[i].handle);
              fprintf(stderr, "%c", 10); }
        }
        if (sampled >= 0) {
            /* Each pairing of a target's format with the texture format it is
             * read through, once: a format the view cannot express (two
             * 16-bit halves, a float in four bytes) is a picture bug. */
            { static u32 seen[64]; static int ns;
              const u32 k = ((u32)g.surfaces[sampled].fmt << 24) | ((t.format & 0x9Fu) << 16) | (t.remap & 0xFFFFu);
              int found = 0; for (int i = 0; i < ns; i++) if (seen[i] == k) { found = 1; break; }
              if (!found && ns < 64) { seen[ns++] = k;
                  fprintf(stderr, "[rsx engine] target 0x%08X (%ux%u, be fmt %u) read as texture fmt 0x%02X remap %04X %ux%u%c",
                          g.surfaces[sampled].offset, g.surfaces[sampled].w, g.surfaces[sampled].h, (unsigned)g.surfaces[sampled].fmt,
                          t.format & 0x9Fu, t.remap & 0xFFFFu, t.width, t.height, 10); } }
            /* A reinterpreting read (eng_tex_reint_code) wants the raw bytes. */
            eng_tex_suspect(&t, "colour target", g.surfaces[sampled].w, g.surfaces[sampled].h);
            const int reint = eng_dyn_tex() && eng_tex_reint_code(&t, (u32)sampled) != 0;
            const u32 view = g.be->surface_view
                ? g.be->surface_view(g.be->user, g.surfaces[sampled].handle,
                                     reint ? 0xAAE4u : (t.remap & 0xFFFFu), reint ? 0x85u : t.format)
                : 0;
            textures[u] = view ? view : g.surfaces[sampled].handle;
            s_tex_src[u] = "colour target"; s_tex_src_slot[u] = (u32)sampled;
            if (g.surfaces[sampled].srgb_written) s_tex_srgb_src |= 1u << u;
            eng_surf_touch((u32)sampled);
            eng_tex_sub_set(u, &t, (u32)sampled);
            /* The only target at that address, and no depth buffer there:
             * the same view until a target or depth buffer comes or goes
             * (bind_epoch), whatever frame it is. A title leaves spare units
             * pointing at its display buffer, so most draws resolved several
             * of these each time. */
            /* 0.2.0.26: also with a depth buffer at the address once the target is drawn (eng_memo_rt_stands):
             * A Crack in Time keeps its 960x704 scene colour and its depth buffer at one address (0x00880000,
             * 0x01904100 for the 240x176 one), and its material and post passes read that colour in ~411k
             * draws per 10 s at the galacton_ship spawn view, each resolved the long way and never reusable
             * (0.2.0.25 RSX_ENG_STATS). RACACIT_TEX_RT_ZMEMO=0: no memo there, as before. */
            /* 0.2.0.27: the 0.2.0.26 rule changed nothing there (410k reads per 10 s still without a memo), so
             * also with other colour targets at the address, while the long way's choice is this one: a target
             * written (no "never drawn" stand-in) that eng_surface_find picks now (eng_memo_rt_stands checks it
             * at every hit). RACACIT_TEX_RT_MULTI=0: not with other targets, as before. Every refusal is
             * counted (RSX_ENG_STATS) and the first few logged with the reason. */
            static int s_rt_zmemo = -1, s_rt_multi = 1;
            if (__builtin_expect(s_rt_zmemo < 0, 0)) {
                const char* e = getenv("RACACIT_TEX_RT_ZMEMO"); s_rt_zmemo = !(e && *e == '0');
                e = getenv("RACACIT_TEX_RT_MULTI"); s_rt_multi = !(e && *e == '0');
            }
            const int z_here = eng_z_first(t.location, t.offset) != ENG_INVALID;
            const int multi = eng_surf_first(t.location, t.offset) != (u32)sampled || eng_surf_next((u32)sampled) != ENG_INVALID;
            const int why = eng_is_depth_fmt(t.format) ? 1 :
                            (z_here && !(s_rt_zmemo && g.surfaces[sampled].color_written)) ? 2 :
                            (multi && !(s_rt_multi && g.surfaces[sampled].last_write &&
                                        eng_surface_find(t.location, t.offset, t.width, t.height) == (u32)sampled)) ? 3 : 0;
            if (!why) {
                eng_unit_memo* mm = &s_unit_memo[u];
                mm->t = t; mm->handle = textures[u]; mm->samp = samplers[u];
                mm->frame = g.frames; mm->epoch = g.bind_epoch; mm->valid = 1;
                mm->rt = 1; mm->slot = (u32)sampled; mm->zdrawn = z_here; mm->multi = multi;
                mm->gen = g.rsx.tex_gen[u]; mm->enabled = 1;
                rt_units |= 1u << u;
                if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[4]++;
            } else {
                if (__builtin_expect(s_eng_stats_on, 0)) { s_tsrc[5]++; s_rtnm[why]++; }
                static u32 seen[12][2]; static u32 n_seen;
                u32 k = 0;
                while (k < n_seen && (seen[k][0] != t.offset || seen[k][1] != (u32)why)) k++;
                if (k == n_seen && n_seen < 12u) {
                    seen[n_seen][0] = t.offset; seen[n_seen][1] = (u32)why; n_seen++;
                    u32 n_here = 0;
                    for (u32 j = eng_surf_first(t.location, t.offset); j != ENG_INVALID; j = eng_surf_next(j)) n_here++;
                    fprintf(stderr, "[rsx engine] colour target %u:0x%08X %ux%u read as %ux%u fmt 0x%02X: no unit memo (%s; %u targets "
                            "there, this one written %d / last write %llu, depth buffer there %d), frame %u%c",
                            t.location, t.offset, g.surfaces[sampled].w, g.surfaces[sampled].h, t.width, t.height, t.format & 0x9Fu,
                            why == 1 ? "depth format" : why == 2 ? "depth buffer there, target not drawn" : "another target's choice",
                            n_here, (int)g.surfaces[sampled].color_written, (unsigned long long)g.surfaces[sampled].last_write,
                            z_here, g.frames, 10);
                }
            }
            continue;
        }
        if (eng_is_depth_fmt(t.format)) {
            for (u32 i = eng_z_first(t.location, t.offset); i != ENG_INVALID; i = eng_z_next(i))
                if (current_zslot != i) {
                    const u32 snap = eng_zdepth_read(i, t.width, t.height);
                    if (snap) { textures[u] = snap; s_tex_src[u] = "depth snapshot"; eng_z_touch(i); }
                    break;
                }
            if (textures[u]) { if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[7]++; continue; }
        }
        /* RSX_ENG_DEPTH_TRACE=<period>: one frame in <period>, every depth-
         * format read that found no depth buffer and falls to guest memory. */
        { static long per = -1; if (per < 0) { const char* e = getenv("RSX_ENG_DEPTH_TRACE"); per = e ? atol(e) : 0; }
          if (per > 0 && eng_is_depth_fmt(t.format) && g.frames % (u32)per == 0) {
              u32 nz = 0, wr = 0; for (u32 i = eng_z_first(t.location, t.offset); i != ENG_INVALID; i = eng_z_next(i)) { nz++; wr |= (u32)g.zdepths[i].had_write; }
              fprintf(stderr, "[depth-read] frame %u unit %u %u:0x%08X %ux%u fmt 0x%X zfunc %u -> texture cache (zdepths here %u, written %u, current z %u)%c",
                      g.frames, u, t.location, t.offset, t.width, t.height, t.format, (t.wrap >> 28) & 7u, nz, wr,
                      current_zslot != ENG_INVALID ? g.zdepths[current_zslot].offset : 0u, 10); } }
        /* Always, rarely: a shadow compare that found no depth buffer drawn
         * reads memory the GPU never wrote -- a whole light volume dark. */
        if (eng_is_depth_fmt(t.format)) { static unsigned long long n; ++n;
            if (n <= 16 || (n & (n - 1)) == 0) {
                u32 nz = 0, wr = 0; for (u32 i = eng_z_first(t.location, t.offset); i != ENG_INVALID; i = eng_z_next(i)) { nz++; wr |= (u32)g.zdepths[i].had_write; }
                fprintf(stderr, "[rsx engine] depth read %u:0x%08X %ux%u found no depth buffer drawn there (%u there, written %u) -> memory, frame %u (%llu so far)%c",
                        t.location, t.offset, t.width, t.height, nz, wr, g.frames, n, 10); } }
        s_tex_src[u] = "texture cache";
        tc_units |= 1u << u;
        { const u64 t0 = eng_rdtsc();
          const u32 epoch0 = g.bind_epoch;
        s_eng_max_h = ENG_MAX_TEX_DIM + (u32)eng_tex3d_ok(&t) * (ENG_MAX_STACKED_H - ENG_MAX_TEX_DIM);
        textures[u] = eng_texture_slot(t.location, t.offset, t.format,
                                       t.width, eng_tex3d_ok(&t) ? t.height * t.depth : t.height,
                                       eng_tex3d_ok(&t) ? 1u : t.mipmaps, t.pitch,
                                       (int)t.cubemap, (t.remap & 0xFFFFu) |
                                       (eng_signed_store_ok(&t) ? ENG_REMAP_SIGNED_STORE : 0u),
                                       (!eng_tex3d_ok(&t) && t.dimension == 3 && !t.cubemap) ? t.depth : 1u, full);
        s_eng_max_h = ENG_MAX_TEX_DIM;
          s_tex_slot_cyc += eng_rdtsc() - t0;
          if (textures[u] && g.bind_epoch == epoch0) {
              eng_unit_memo* mm = &s_unit_memo[u];
              mm->t = t; mm->handle = textures[u]; mm->samp = samplers[u];
              mm->frame = g.frames; mm->epoch = g.bind_epoch; mm->valid = 1;
              mm->rt = 0; mm->slot = ENG_INVALID; mm->full = full; mm->zdrawn = 0; mm->multi = 0;
              mm->gen = g.rsx.tex_gen[u]; mm->enabled = 1;
              memo_t |= 1u << u;
              /* The answer the next draw's memo hit gives: as reusable as that hit (0.2.0.25). */
              n_plain += (u32)s_txr_long_on;
              if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[2]++;
          } else if (__builtin_expect(s_eng_stats_on, 0)) s_tsrc[3]++; }
    }
    /* Which cache-bound units hold offset-binary bytes (eng_signed_store_ok). A unit whose memo holds its
     * registers decoded now takes them from there (0.2.0.25: was a decode per unit and a strcmp per draw). */
    s_tex_sstore = 0;
    for (u32 m = mask & tc_units; m; m &= m - 1u) {
        const u32 u = (u32)__builtin_ctz(m);
        if ((memo_t >> u) & 1u) { if (eng_signed_store_ok(&s_unit_memo[u].t)) s_tex_sstore |= 1u << u; continue; }
        rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
        if (eng_signed_store_ok(&t)) s_tex_sstore |= 1u << u;
    }
    s_bt_rt_units = s_txr_rt_on ? rt_units : 0u;
    *reusable = n_plain + (u32)__builtin_popcount(s_bt_rt_units) ==
                (u32)__builtin_popcount(fp_mask & ((1u << RSX_BE_MAX_TEXTURES) - 1u));
    return mask;
}

/* 0.2.0.9: the whole answer of the draw before, when nothing it was made from has changed. At 25k
 * draws a frame 87% of the draws bind exactly the textures and samplers of the draw before
 * (RSX_ENG_STATS "draws like the one before"), and each still walked every unit's memo, decoded
 * its registers again for s_tex_sstore and cleared the per-unit tables. Reused only when every unit
 * of the draw before came from a texture-cache memo or was disabled (no colour target or depth
 * buffer read as a texture: those have checks of their own every draw) and no texture register
 * (tex_gen_all), bind epoch, frame, fragment-program texture mask, target set, depth slot or
 * quality rule (eng_tex_full) has changed since. The side tables then hold what that answer set
 * (s_tex_sstore is a function of the same registers). RACACIT_TEX_REUSE=0: off; =2: verify --
 * every reuse is also bound the long way and compared ("[rsx engine] texture reuse" counts). */
static int s_txr_on = -1;
static struct { int ok, full; u32 tgen, epoch, frame, fp_mask, n_targets, zslot, mask;
                u32 targets[RSX_BE_MAX_COLOR_TARGETS]; u32 tex[RSX_BE_MAX_TEXTURES];
                rsx_be_sampler_desc smp[RSX_BE_MAX_TEXTURES]; u32 ugen[RSX_DSP_NUM_TEXTURES];
                u32 rt_mask, rt_slot[RSX_BE_MAX_TEXTURES]; } s_txr;   /* rt_*: 0.2.0.25, colour-target memo units */
static u64 s_txr_hits, s_txr_checked, s_txr_bad, s_txr_unit_hits;
/* 0.2.0.25, RSX_ENG_STATS: reuses with colour-target units; misses by the first condition that failed --
 * [0] the draw before not reusable, [1] texture registers, [2] bind epoch, [3] frame, [4] program texture
 * mask, [5] targets or depth slot, [6] quality rule, [7] a colour-target unit's memo or target. */
static u64 s_txr_rt_hits, s_txr_why[8];
/* The reused answer's colour-target units: their memos still stand (slot, view, registers, bind epoch) and
 * the game has not written the targets' memory since their last draw (eng_surface_overwritten). */
static int eng_txr_rt_ok(void)
{
    for (u32 m = s_txr.rt_mask; m; m &= m - 1u) {
        const u32 u = (u32)__builtin_ctz(m);
        const eng_unit_memo* const mm = &s_unit_memo[u];
        if (!mm->valid || !mm->rt || !mm->enabled || mm->slot != s_txr.rt_slot[u] || mm->handle != s_txr.tex[u] ||
            mm->epoch != g.bind_epoch || mm->gen != g.rsx.tex_gen[u] || eng_surface_overwritten(mm->slot) ||
            !eng_memo_rt_stands(mm))
            return 0;
    }
    return 1;
}
/* What the reused answer leaves in the side tables -- each colour-target unit's scale, reinterpretation and
 * sRGB bit as its memo hit sets them, every other unit 1, 1, 0 -- without setting anything (verify). */
static u32 eng_txr_expect(float sub[RSX_BE_MAX_TEXTURES][2], u32 reint[RSX_BE_MAX_TEXTURES])
{
    u32 srgb = 0;
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        sub[u][0] = sub[u][1] = 1.0f; reint[u] = 0;
        if (!((s_txr.rt_mask >> u) & 1u)) continue;
        const eng_unit_memo* const mm = &s_unit_memo[u];
        eng_tex_sub_calc(&mm->t, mm->slot, &sub[u][0], &sub[u][1], &reint[u]);
        if (g.surfaces[mm->slot].srgb_written) srgb |= 1u << u;
    }
    return srgb;
}
/* 0.2.0.23: tex_gen_all moves with ANY texture register, units the program does not sample included;
 * only half the draws whose textures repeat the draw before's were reused (RSX_ENG_STATS: 403k of
 * ~733k in 10 s). sink_bind_textures_full reads only the units in fp_mask (their memos key on
 * tex_gen[u]), so the answer stands while those units' generations stand. RACACIT_TEX_REUSE_UNITS=0:
 * tex_gen_all only, as before (RACACIT_TEX_REUSE=2 verifies either way). */
static int s_txr_units_on = -1;
static int eng_txr_units_same(u32 fp_mask)
{
    if (__builtin_expect(s_txr_units_on < 0, 0)) { const char* e = getenv("RACACIT_TEX_REUSE_UNITS"); s_txr_units_on = !(e && *e == '0'); }
    if (!s_txr_units_on) return 0;
    for (u32 m = fp_mask & ((1u << RSX_DSP_NUM_TEXTURES) - 1u); m; m &= m - 1u) {
        const u32 u = (u32)__builtin_ctz(m);
        if (s_txr.ugen[u] != g.rsx.tex_gen[u]) return 0;
    }
    return 1;
}
static u32 sink_bind_textures(const u32* target_slots, u32 n_targets,
                              u32 current_zslot, u32 fp_mask,
                              u32 textures[RSX_BE_MAX_TEXTURES],
                              rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES])
{
    if (__builtin_expect(s_txr_on < 0, 0)) {
        const char* e = getenv("RACACIT_TEX_REUSE");
        s_txr_on = !e ? 1 : *e == '0' ? 0 : *e == '2' ? 2 : 1;
        fprintf(stderr, "[rsx engine] texture reuse between draws: %s%c", s_txr_on == 2 ? "verify" : s_txr_on ? "on" : "off", 10);
    }
    int reusable = 0;
    int units_same = 0;
    if (s_txr_on && s_txr.ok && n_targets <= RSX_BE_MAX_COLOR_TARGETS &&
        (s_txr.tgen == g.rsx.tex_gen_all || (s_txr.fp_mask == fp_mask && (units_same = eng_txr_units_same(fp_mask)))) &&
        s_txr.epoch == g.bind_epoch && s_txr.frame == g.frames && s_txr.fp_mask == fp_mask &&
        s_txr.n_targets == n_targets && s_txr.zslot == current_zslot &&
        !memcmp(s_txr.targets, target_slots, n_targets * sizeof *target_slots) &&
        s_txr.full == eng_tex_full(target_slots, n_targets) &&
        (!s_txr.rt_mask || eng_txr_rt_ok())) {
        if (__builtin_expect(s_txr_on == 2, 0)) {
            float esub[RSX_BE_MAX_TEXTURES][2]; u32 ereint[RSX_BE_MAX_TEXTURES];
            const u32 esrgb = eng_txr_expect(esub, ereint);
            const u32 mask = sink_bind_textures_full(target_slots, n_targets, current_zslot, fp_mask, textures, samplers, &reusable);
            s_txr_checked++;
            if (mask != s_txr.mask || memcmp(textures, s_txr.tex, sizeof s_txr.tex) || memcmp(samplers, s_txr.smp, sizeof s_txr.smp) ||
                s_tex_srgb_src != esrgb || s_n_own_read || memcmp(s_tex_sub, esub, sizeof esub) || memcmp(s_tex_reint, ereint, sizeof ereint)) {
                if (s_txr_bad++ < 8)
                    fprintf(stderr, "[rsx engine] texture reuse MISMATCH frame %u: mask %04X vs %04X, unit 0 %08X vs %08X, "
                            "colour-target units %04X, sRGB %04X vs %04X%c", g.frames, mask, s_txr.mask, textures[0], s_txr.tex[0],
                            s_txr.rt_mask, s_tex_srgb_src, esrgb, 10);
            }
            return mask;   /* verify: the long answer is the one used */
        }
        {   /* What each colour-target unit's memo hit does (sink_bind_textures_full), every other unit 1, 1, 0;
             * s_texp_serial moves only if a value does (eng_texp). */
            int ch = 0; u32 srgb = 0;
            for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
                float x = 1.0f, y = 1.0f; u32 ri = 0;
                if ((s_txr.rt_mask >> u) & 1u) {
                    const eng_unit_memo* const mm = &s_unit_memo[u];
                    eng_surf_touch(mm->slot);
                    eng_copy_target_edges(&mm->t, mm->slot);
                    eng_tex_sub_calc(&mm->t, mm->slot, &x, &y, &ri);
                    if (g.surfaces[mm->slot].srgb_written) srgb |= 1u << u;
                    s_tex_src[u] = "colour target"; s_tex_src_slot[u] = mm->slot;
                }
                if (s_tex_sub[u][0] != x || s_tex_sub[u][1] != y || s_tex_reint[u] != ri) {
                    s_tex_sub[u][0] = x; s_tex_sub[u][1] = y; s_tex_reint[u] = ri; ch = 1;
                }
            }
            if (s_tex_srgb_src != srgb) { s_tex_srgb_src = srgb; ch = 1; }
            if (ch) s_texp_serial++;
            s_txr_rt_hits += s_txr.rt_mask != 0;
        }
        s_n_own_read = 0;
        memcpy(textures, s_txr.tex, sizeof s_txr.tex);
        memcpy(samplers, s_txr.smp, sizeof s_txr.smp);
        s_txr_hits++;
        if (units_same) { s_txr_unit_hits++; s_txr.tgen = g.rsx.tex_gen_all; }   /* the sampled units, unchanged since */
        return s_txr.mask;
    }
    if (__builtin_expect(s_eng_stats_on, 0) && s_txr_on)
        s_txr_why[!s_txr.ok ? 0 :
                  !(s_txr.tgen == g.rsx.tex_gen_all || (s_txr.fp_mask == fp_mask && eng_txr_units_same(fp_mask))) ? 1 :
                  s_txr.epoch != g.bind_epoch ? 2 : s_txr.frame != g.frames ? 3 : s_txr.fp_mask != fp_mask ? 4 :
                  (s_txr.n_targets != n_targets || s_txr.zslot != current_zslot ||
                   memcmp(s_txr.targets, target_slots, n_targets * sizeof *target_slots)) ? 5 :
                  s_txr.full != eng_tex_full(target_slots, n_targets) ? 6 : 7]++;
    const u32 mask = sink_bind_textures_full(target_slots, n_targets, current_zslot, fp_mask, textures, samplers, &reusable);
    /* An sRGB bit only from a colour-target unit the reuse replays (s_bt_rt_units). */
    s_txr.ok = s_txr_on && reusable && n_targets <= RSX_BE_MAX_COLOR_TARGETS && !(s_tex_srgb_src & ~s_bt_rt_units) && !s_n_own_read;
    if (s_txr.ok) {
        s_txr.tgen = g.rsx.tex_gen_all; s_txr.epoch = g.bind_epoch; s_txr.frame = g.frames; s_txr.fp_mask = fp_mask;
        s_txr.n_targets = n_targets; s_txr.zslot = current_zslot; s_txr.full = eng_tex_full(target_slots, n_targets);
        memcpy(s_txr.targets, target_slots, n_targets * sizeof *target_slots);
        memcpy(s_txr.tex, textures, sizeof s_txr.tex); memcpy(s_txr.smp, samplers, sizeof s_txr.smp);
        memcpy(s_txr.ugen, g.rsx.tex_gen, sizeof s_txr.ugen);
        s_txr.mask = mask;
        s_txr.rt_mask = s_bt_rt_units;
        for (u32 m = s_bt_rt_units; m; m &= m - 1u) { const u32 u = (u32)__builtin_ctz(m); s_txr.rt_slot[u] = s_unit_memo[u].slot; }
    }
    return mask;
}

static u32 sink_bind_vertex_textures(
    u32 vtex_mask, u32 textures[RSX_BE_MAX_VERTEX_TEXTURES],
    rsx_be_sampler_desc samplers[RSX_BE_MAX_VERTEX_TEXTURES])
{
    u32 bound = 0;
    for (u32 u = 0; u < RSX_BE_MAX_VERTEX_TEXTURES; u++) {
        if (!((vtex_mask >> u) & 1u)) continue;
        rsx_dsp_vertex_texture vt;
        rsx_dsp_get_vertex_texture(&g.rsx, u, &vt);
        eng_decode_sampler(vt.filter, vt.wrap, vt.control0, &samplers[u]);
        samplers[u].border = eng_border_class(vt.format, vt.border_color);
        /* A vertex unit has no crossbar, so its remap is the identity. */
        textures[u] = eng_texture_slot(vt.location, vt.offset, vt.format,
                                       vt.width, vt.height, vt.mipmaps,
                                       vt.pitch, 0, 0xAAE4u, 1u, 0);
        if (textures[u]) bound |= 1u << u;
    }
    return bound;
}

/* ---- per-pass capture (diagnostic) --------------------------------------- */

/* RSX_ENGINE_PASS_DUMP=<existing dir>: capture the draws pass by pass, from
 * the first draw RSX_ENGINE_PASS_DUMP_AFTER seconds after the engine's first
 * one or, without that, from the frame after the first presented frame of at
 * least RSX_ENGINE_PASS_DUMP_MINDRAWS guest draws (default 1).
 *
 * A pass is a run of draws and clears into one target set and zeta. When the
 * set changes, each colour target of the pass that ended is read back to
 * <dir>/passNNN_tK.ppm, its zeta to <dir>/passNNN_z.pgm (stretched from its
 * smallest to its largest value), and <dir>/passes.txt gets one line: the
 * targets, the zeta and its depth range, the draw and clear counts, each
 * clear's scissor, and the first draw's state and textures. Each texture
 * names the colour surface (S) and the depth target (Z) at its address with
 * the serial of their last write -- the newer one is what was sampled -- or G
 * for guest memory. Each presented surface goes to <dir>/presentNNN.ppm,
 * named after the pass count, and the capture runs on across presents until
 * RSX_ENGINE_PASS_DUMP_MAX passes (default 64). RSX_ENGINE_PASS_DUMP_DRAWS=1
 * also writes one line per draw to <dir>/draws.txt: its pipeline, colour
 * mask, blend, depth state and the textures it samples.
 *
 * The question it answers is which pass of a multi-pass frame first comes out
 * wrong. */
static struct {
    int state;              /* 0 unread, 1 waiting, 2 capturing, 3 done/off */
    const char* dir;
    u32 min_draws;
    u32 after_s;
    u32 max_passes;
    time_t start;
    FILE* index;
    FILE* draws_log;        /* RSX_ENGINE_PASS_DUMP_DRAWS: one line a draw */
    u32 pass;
    int open;
    u32 n_targets, targets[RSX_BE_MAX_COLOR_TARGETS], zslot;
    u32 draws, clears;
    char first[2048];
} s_pd;

static int pd_open_index(void)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/passes.txt", s_pd.dir);
    s_pd.index = fopen(path, "w");
    if (!s_pd.index) { s_pd.state = 3; return 0; }
    if (getenv("RSX_ENGINE_PASS_DUMP_DRAWS")) {
        snprintf(path, sizeof path, "%s/draws.txt", s_pd.dir);
        s_pd.draws_log = fopen(path, "w");
    }
    s_pd.state = 2;
    s_pd.open = 0;
    return 1;
}

static int pd_capturing(void)
{
    if (s_pd.state == 0) {
        s_pd.dir = getenv("RSX_ENGINE_PASS_DUMP");
        const char* m = getenv("RSX_ENGINE_PASS_DUMP_MINDRAWS");
        s_pd.min_draws = m ? (u32)strtoul(m, NULL, 0) : 1u;
        const char* a = getenv("RSX_ENGINE_PASS_DUMP_AFTER");
        s_pd.after_s = a ? (u32)strtoul(a, NULL, 0) : 0u;
        const char* x = getenv("RSX_ENGINE_PASS_DUMP_MAX");
        s_pd.max_passes = x ? (u32)strtoul(x, NULL, 0) : 64u;
        s_pd.start = time(NULL);
        s_pd.state = (s_pd.dir && *s_pd.dir) ? 1 : 3;
    }
    if (s_pd.state == 1 && s_pd.after_s &&
        difftime(time(NULL), s_pd.start) >= (double)s_pd.after_s && pd_open_index())
        fprintf(s_pd.index, "from a draw of frame %u, %u s in\n", g.frames, s_pd.after_s);
    return s_pd.state == 2;
}

static float pd_half(u16 h)
{
    const u32 e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    float v;
    if (e == 0)       v = (float)m / 16777216.0f;              /* m * 2^-24 */
    else if (e == 31) v = m ? 0.0f : 65504.0f;
    else {
        v = (1.0f + (float)m / 1024.0f);
        for (u32 i = e; i > 15; i--) v *= 2.0f;
        for (u32 i = e; i < 15; i++) v *= 0.5f;
    }
    return (h & 0x8000u) ? -v : v;
}

static u8 pd_unit(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return (u8)(v * 255.0f + 0.5f);
}

/* One colour surface to a binary PPM, alpha dropped, floats clamped to [0,1]. */
static void pd_write_surface(u32 slot, const char* path)
{
    const eng_surface* s = &g.surfaces[slot];
    u32 bpp;
    switch (s->fmt) {
    case RSX_BE_FMT_R8G8B8A8:      bpp = 4;  break;
    case RSX_BE_FMT_R16G16B16A16F: bpp = 8;  break;
    case RSX_BE_FMT_R32G32B32A32F: bpp = 16; break;
    case RSX_BE_FMT_R32F:          bpp = 4;  break;
    default: return;
    }
    if (!s->handle || !s->w || !s->h || !g.be->readback) return;
    u8* raw = (u8*)malloc((size_t)s->w * s->h * bpp);
    u8* rgb = (u8*)malloc((size_t)s->w * s->h * 3u);
    FILE* f = (raw && rgb) ? fopen(path, "wb") : NULL;
    if (f) {
        memset(raw, 0, (size_t)s->w * s->h * bpp);
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
        g.be->readback(g.be->user, s->handle, 0, 0, s->w, s->h, raw, s->w * bpp);
        for (size_t i = 0; i < (size_t)s->w * s->h; i++) {
            const u8* p = raw + i * bpp;
            u8* o = rgb + i * 3u;
            if (s->fmt == RSX_BE_FMT_R8G8B8A8) {
                o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
            } else if (s->fmt == RSX_BE_FMT_R16G16B16A16F) {
                for (u32 c = 0; c < 3; c++) {
                    u16 h; memcpy(&h, p + c * 2u, 2);
                    o[c] = pd_unit(pd_half(h));
                }
            } else if (s->fmt == RSX_BE_FMT_R32G32B32A32F) {
                for (u32 c = 0; c < 3; c++) {
                    float v; memcpy(&v, p + c * 4u, 4);
                    o[c] = pd_unit(v);
                }
            } else {
                float v; memcpy(&v, p, 4);
                o[0] = o[1] = o[2] = pd_unit(v);
            }
        }
        fprintf(f, "P6\n%u %u\n255\n", s->w, s->h);
        fwrite(rgb, 1, (size_t)s->w * s->h * 3u, f);
        fclose(f);
    }
    free(raw);
    free(rgb);
}

/* A depth target to a greyscale PPM, stretched from its smallest to its
 * largest value so a shallow range still shows; the range goes to the index. */
static void pd_write_depth(u32 zslot, const char* path, float* lo_out, float* hi_out)
{
    const eng_zdepth* z = &g.zdepths[zslot];
    *lo_out = *hi_out = -1.0f;
    if (!g.be->depth_readback || !z->handle) return;
    const u32 w = z->used_w && z->used_w < z->w ? z->used_w : z->w;
    const u32 h = z->used_h && z->used_h < z->h ? z->used_h : z->h;
    float* d = (float*)malloc((size_t)w * h * sizeof(float));
    u8* px = (u8*)malloc((size_t)w * h);
    FILE* f = (d && px) ? fopen(path, "wb") : NULL;
    if (f) {
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
        if (g.be->depth_readback(g.be->user, z->handle, 0, 0, w, h, d, w * 4u) == 0) {
            float lo = 1.0f, hi = 0.0f;
            for (size_t i = 0; i < (size_t)w * h; i++) {
                if (d[i] < lo) lo = d[i];
                if (d[i] > hi) hi = d[i];
            }
            const float span = hi > lo ? hi - lo : 1.0f;
            for (size_t i = 0; i < (size_t)w * h; i++)
                px[i] = (u8)((d[i] - lo) / span * 255.0f);
            fprintf(f, "P5\n%u %u\n255\n", w, h);
            fwrite(px, 1, (size_t)w * h, f);
            *lo_out = lo; *hi_out = hi;
        }
        fclose(f);
    }
    free(d);
    free(px);
}

static void pd_close_pass(void)
{
    if (!s_pd.open) return;
    char path[1024];
    fprintf(s_pd.index, "pass %03u: draws %u clears %u |", s_pd.pass, s_pd.draws,
            s_pd.clears);
    for (u32 k = 0; k < s_pd.n_targets; k++) {
        const eng_surface* s = &g.surfaces[s_pd.targets[k]];
        fprintf(s_pd.index, " %c 0x%08X fmt %d %ux%u p%u", 'A' + (int)k, s->offset,
                (int)s->fmt, s->w, s->h, s->pitch);
        snprintf(path, sizeof path, "%s/pass%03u_t%u.ppm", s_pd.dir, s_pd.pass, k);
        pd_write_surface(s_pd.targets[k], path);
    }
    if (s_pd.zslot != ENG_INVALID) {
        float lo, hi;
        snprintf(path, sizeof path, "%s/pass%03u_z.pgm", s_pd.dir, s_pd.pass);
        pd_write_depth(s_pd.zslot, path, &lo, &hi);
        const eng_zdepth* z = &g.zdepths[s_pd.zslot];
        fprintf(s_pd.index, " | zeta 0x%08X p%u depth %.9g..%.9g (%ux%u, written %ux%u)",
                z->offset, z->pitch, lo, hi, z->w, z->h, z->used_w, z->used_h);
    }
    fprintf(s_pd.index, " |%s\n", s_pd.first);
    fflush(s_pd.index);
    s_pd.pass++;
    s_pd.open = 0;
    if (s_pd.pass >= s_pd.max_passes) {
        fprintf(s_pd.index, "stopped after %u passes\n", s_pd.pass);
        fclose(s_pd.index);
        s_pd.index = NULL;
        if (s_pd.draws_log) { fclose(s_pd.draws_log); s_pd.draws_log = NULL; }
        s_pd.state = 3;
        fprintf(stderr, "[rsx engine] pass dump: %u passes written to %s\n",
                s_pd.pass, s_pd.dir);
    }
}

/* PS3RECOMP_ENG_POLY_OFFSET=0: draw without the guest's polygon offset (the
 * behaviour before it was honoured). */
static int eng_poly_offset_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("PS3RECOMP_ENG_POLY_OFFSET");
        on = !(e && *e && atoi(e) == 0);
    }
    return on;
}

/* A draw (or, with rs NULL, a clear) into this target set: close the pass
 * when the set changed, and describe the first draw of a new one. */
static void pd_note(const u32* targets, u32 n_targets, u32 zslot,
                    const rsx_be_render_state* rs, u32 pipeline, u32 tex_mask)
{
    if (!pd_capturing()) return;
    int same = s_pd.open && s_pd.n_targets == n_targets && s_pd.zslot == zslot;
    for (u32 k = 0; same && k < n_targets; k++) same = s_pd.targets[k] == targets[k];
    if (!same) {
        pd_close_pass();
        s_pd.open = 1;
        s_pd.n_targets = n_targets;
        memcpy(s_pd.targets, targets, n_targets * sizeof(u32));
        s_pd.zslot = zslot;
        s_pd.draws = s_pd.clears = 0;
        s_pd.first[0] = 0;
    }
    if (!rs) {
        s_pd.clears++;
        const u32 h = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL);
        const u32 v = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        const size_t n = strlen(s_pd.first);
        snprintf(s_pd.first + n, sizeof s_pd.first - n,
                 " [clear after %u draws, scissor %u,%u %ux%u]",
                 s_pd.draws, h & 0xFFFFu, v & 0xFFFFu, h >> 16, v >> 16);
        return;
    }
    if (s_pd.draws_log) {
        fprintf(s_pd.draws_log, "pass %03u draw %u: pipe %u cmask %08X blend %u %X/%X"
                " dt %u dw %u at %u |", s_pd.pass, s_pd.draws, pipeline, rs->color_mask,
                rs->blend_enable, rs->sf_rgb, rs->df_rgb, rs->depth_test, rs->depth_write,
                rs->alpha_test_enable);
        if (rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FILL) & 1u) {
            const u32 f = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FACTOR);
            const u32 b = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_BIAS);
            float ff, fb;
            memcpy(&ff, &f, sizeof ff);
            memcpy(&fb, &b, sizeof fb);
            fprintf(s_pd.draws_log, " po %g/%g", ff, fb);
        }
        for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
            if (!(tex_mask & (1u << u))) continue;
            rsx_dsp_texture t;
            rsx_dsp_get_texture(&g.rsx, u, &t);
            fprintf(s_pd.draws_log, " t%u %u:0x%08X f%02X %ux%u", u, t.location, t.offset,
                    t.format & 0xFFu, t.width, t.height);
        }
        fprintf(s_pd.draws_log, "\n");
    }
    if (s_pd.draws++) return;

    rsx_dsp_surface sf;
    rsx_dsp_viewport vp;
    eng_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    size_t at = strlen(s_pd.first);
    at += (size_t)snprintf(s_pd.first + at, sizeof s_pd.first - at,
        " rt_sel %u cfmt %u zfmt %u clip %ux%u | pipe %u dt %u dw %u df %u cmask %08X"
        " blend %u %X/%X stencil %u vpz %g+%g |",
        sf.color_target, sf.color_format, sf.depth_format, sf.clip_w, sf.clip_h,
        pipeline, rs->depth_test, rs->depth_write, rs->depth_func, rs->color_mask,
        rs->blend_enable, rs->sf_rgb, rs->df_rgb, rs->stencil_enable,
        vp.scale[2], vp.translate[2]);
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES && at < sizeof s_pd.first; u++) {
        if (!(tex_mask & (1u << u))) continue;
        rsx_dsp_texture t;
        rsx_dsp_get_texture(&g.rsx, u, &t);
        /* S<n> a colour surface, Z<n> a depth target, each with the serial
         * of its last write: the newer one is what the binding sampled. */
        char src[48] = "G";
        size_t sl = 0;
        for (u32 i = 0; i < g.n_surfaces; i++)
            if (g.surfaces[i].handle && g.surfaces[i].location == t.location &&
                g.surfaces[i].offset == t.offset) {
                sl = (size_t)snprintf(src, sizeof src, "S%u@%llu", i,
                                      (unsigned long long)g.surfaces[i].color_serial);
                break;
            }
        for (u32 i = 0; i < g.n_zdepths; i++)
            if (g.zdepths[i].location == t.location && g.zdepths[i].offset == t.offset) {
                snprintf(src + sl, sizeof src - sl, "%sZ%u@%llu", sl ? "," : "", i,
                         (unsigned long long)g.zdepths[i].depth_serial);
                break;
            }
        at += (size_t)snprintf(s_pd.first + at, sizeof s_pd.first - at,
            " t%u %u:0x%08X f%02X %ux%u p%u%s r%04X zf%u %s", u, t.location, t.offset,
            t.format & 0xFFu, t.width, t.height, t.pitch, t.cubemap ? " cube" : "",
            t.remap & 0xFFFFu, t.wrap >> 28, src);
    }
}

/* Called on every present: arm on the first frame heavy enough when no delay
 * was asked for, and while capturing, close the pass in progress and write
 * the presented surface. */
static void pd_present(u32 presented)
{
    if (s_pd.state == 0) pd_capturing();
    if (s_pd.state == 1 && !s_pd.after_s && g.guest_draws >= s_pd.min_draws) {
        if (pd_open_index())
            fprintf(s_pd.index, "frame %u (after a frame of %u guest draws)\n",
                    g.frames + 1, g.guest_draws);
        return;
    }
    if (s_pd.state == 2) {
        char path[1024];
        pd_close_pass();
        if (s_pd.state != 2) return;               /* that pass was the last */
        snprintf(path, sizeof path, "%s/present%03u.ppm", s_pd.dir, s_pd.pass);
        pd_write_surface(presented, path);
        fprintf(s_pd.index, "present%03u: surface %u 0x%08X, %u guest draws\n",
                s_pd.pass, presented, g.surfaces[presented].offset, g.guest_draws);
        fflush(s_pd.index);
    }
}

/* The guest scissor intersected with a w x h target, as out[x, y, w, h] in
 * the target's sample grid. The nv40 reset is a full 4096x4096 window and a
 * never-written register reads 0 here, which the w == 0 test treats as no
 * scissor, so only a real game scissor narrows anything
 * (rsx_live_draw.c:6180-6197). */
static void eng_scissor_rect(const rsx_dsp_surface* sf, u32 w, u32 h, u32 out[4])
{
    u32 sx = 0, sy = 0, sw = w, sh = h;
    const u32 hr = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL);
    const u32 vr = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
    /* The scissor is in pixels: scale it to the sample grid. */
    const u32 gx = (hr & 0xFFFFu) * sf->aa_sx, gw = (hr >> 16) * sf->aa_sx;
    const u32 gy = (vr & 0xFFFFu) * sf->aa_sy, gh = (vr >> 16) * sf->aa_sy;
    if (gw > 0 && gh > 0) {
        u32 right = sx + sw, bottom = sy + sh;
        if (gx > sx) sx = gx;
        if (gy > sy) sy = gy;
        if (gx + gw < right)  right = gx + gw;
        if (gy + gh < bottom) bottom = gy + gh;
        sw = right > sx ? right - sx : 0;
        sh = bottom > sy ? bottom - sy : 0;
    }
    out[0] = sx; out[1] = sy; out[2] = sw; out[3] = sh;
}

/* What a CLEAR_SURFACE may write in a w x h target: the surface clip from
 * the origin, then the scissor, as for a draw. Returns 0 when nothing is
 * left, 1 for the whole target, 2 for part of it (out[] the rectangle).
 *
 * Resistance: Fall of Man's co-op split screen renders both views into one
 * 2x1 antialiased 1280x720 scene target: the scissor on the left half (0,0
 * 640x720), a colour and depth clear and player 1's view, then the scissor
 * on the right half (640,0 640x720), a clear and player 2's view. Cleared
 * whole, the second clear wiped player 1's view, and only the HUD, drawn
 * later into the display buffer, was left on that side. */
static int eng_clear_rect(const rsx_dsp_surface* sf, u32 w, u32 h, u32 out[4])
{
    const u32 cw = sf->clip_w && sf->clip_w < w ? sf->clip_w : w;
    const u32 ch = sf->clip_h && sf->clip_h < h ? sf->clip_h : h;
    eng_scissor_rect(sf, cw, ch, out);
    if (!out[2] || !out[3]) return 0;
    /* Only a scissor narrower than the clip makes a clear partial. A clip
     * smaller than the target alone (a 1280x720 composite pass clearing the
     * 2560x720 zeta of a 2x1 antialiased scene, every frame) stays a whole
     * clear as before: as a partial one it cost every frame a pass of its
     * own, and Resistance's campaign fell from ~30 fps to ~1. */
    const int whole = out[0] == 0 && out[1] == 0 && out[2] >= cw && out[3] >= ch;
    if (whole) { out[0] = out[1] = 0; out[2] = w; out[3] = h; return 1; }
    /* PS3RECOMP_ENG_RECT_CLEAR=0: every clear whole, as before. */
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_RECT_CLEAR"); on = !(e && *e && atoi(e) == 0); }
    if (!on) { out[0] = out[1] = 0; out[2] = w; out[3] = h; return 1; }
    return 2;
}

static void eng_log_rect_clear(const char* what, const u32 rc[4], u32 w, u32 h)
{
    static u32 logs = 0;
    if (PS3_LOG_FIRST(logs, 8))
        fprintf(stderr, "[rsx engine] %s clear limited to %u,%u %ux%u of a %ux%u target\n",
                what, rc[0], rc[1], rc[2], rc[3], w, h);
}

/* RSX_ENG_STATS=1 also prints where sink_end spends its time: cycles per
 * stage, summed over the draws of 120 presents. */
static u64 s_stage[6];   /* fetch, render-state+targets, textures, pipeline, constants+state, backend */
static u64 s_cstage[4];  /* inside "consts": VS constants, trace checks, PS block, binds */
static u64 s_bsub[5];    /* inside binds: targets+pipeline, VS block, PS block, textures, viewport..bias */
#define BSUB(i) do { const u64 _n = eng_tsc(); s_bsub[i] += _n - _bt; _bt = _n; } while (0)
#define CSTAGE(i) do { const u64 _n = eng_tsc(); s_cstage[i] += _n - _ct; _ct = _n; } while (0)
static u64 s_const_dirty_draws, s_const_dirty_slots;   /* draws that saw new constants, slots copied */
static u64 s_sink_calls;
static int s_eng_stats_on;   /* RSX_ENG_STATS (set where the stage report is armed) */
static u64 s_rep[5];          /* draws; same textures+samplers; same pipeline; same targets; all three (0.2.0.8) */
static inline u64 eng_tsc(void) { return eng_rdtsc(); }
#define STAGE(i) do { const u64 _n = eng_tsc(); s_stage[i] += _n - _st; _st = _n; } while (0)
static void eng_stage_report(void)
{
    static const char* nm[6] = { "fetch", "state", "textures", "pipeline", "consts", "backend" };
    u64 tot = 0; for (int i = 0; i < 6; i++) tot += s_stage[i];
    if (!tot || !s_sink_calls) return;
    fprintf(stderr, "[rsx engine] sink_end %llu calls, %.0f kcycles/draw:", (unsigned long long)s_sink_calls,
            (double)tot / (double)s_sink_calls / 1000.0);
    { static u64 last_tsc; const u64 now = eng_cycles();   /* the share of the window inside sink_end */
      if (last_tsc && now > last_tsc) fprintf(stderr, " [%.0f%% of the thread]", 100.0 * (double)tot / (double)(now - last_tsc));
      last_tsc = now; }
    for (int i = 0; i < 6; i++) { fprintf(stderr, " %s %.0f%%", nm[i], 100.0 * (double)s_stage[i] / (double)tot); s_stage[i] = 0; }
    { static const char* pn[5] = { "programs", "masks", "constants", "key", "lookup" };
      fprintf(stderr, " | pipeline:");
      for (int i = 0; i < 5; i++) { fprintf(stderr, " %s %.0f%%", pn[i], 100.0 * (double)s_pstage[i] / (double)tot); s_pstage[i] = 0; } }
    { static const char* cn[4] = { "vs", "trace", "ps", "binds" };
      fprintf(stderr, " | consts:");
      for (int i = 0; i < 4; i++) { fprintf(stderr, " %s %.0f%%", cn[i], 100.0 * (double)s_cstage[i] / (double)tot); s_cstage[i] = 0; } }
    { static const char* bn[5] = { "tgt+pipe", "vsblk", "psblk", "tex", "vp..bias" };
      fprintf(stderr, " | binds:");
      for (int i = 0; i < 5; i++) { fprintf(stderr, " %s %.0f%%", bn[i], 100.0 * (double)s_bsub[i] / (double)tot); s_bsub[i] = 0; } }
    { static const char* gn[4] = { "layout", "key", "check", "build" };
      fprintf(stderr, " | fetch:");
      for (int i = 0; i < 4; i++) { fprintf(stderr, " %s %.0f%%", gn[i], 100.0 * (double)s_gstage[i] / (double)tot); s_gstage[i] = 0; } }
    fprintf(stderr, "%c", 10);
    if (s_rep[0]) {
        fprintf(stderr, "[rsx engine] draws like the one before: %llu draws, textures %.1f%%, pipeline %.1f%%, targets %.1f%%, all three %.1f%%%c",
                (unsigned long long)s_rep[0], 100.0 * s_rep[1] / s_rep[0], 100.0 * s_rep[2] / s_rep[0], 100.0 * s_rep[3] / s_rep[0],
                100.0 * s_rep[4] / s_rep[0], 10);
        memset(s_rep, 0, sizeof s_rep);
    }
    fprintf(stderr, "[rsx engine] texture reuse: %llu draws reused the textures of the one before (%llu by the sampled units' generations), %llu checked, %llu mismatches%c",
            (unsigned long long)s_txr_hits, (unsigned long long)s_txr_unit_hits, (unsigned long long)s_txr_checked, (unsigned long long)s_txr_bad, 10);
    s_txr_hits = s_txr_checked = s_txr_unit_hits = 0;
    {   /* 0.2.0.25 */
        const unsigned long long* w = (const unsigned long long*)s_txr_why; const unsigned long long* c = (const unsigned long long*)s_tsrc;
        fprintf(stderr, "[rsx engine] texture reuse (0.2.0.25): %llu with colour-target units | not reused: draw before not reusable %llu, "
                "registers %llu, bind epoch %llu, frame %llu, program mask %llu, targets %llu, quality %llu, colour-target unit %llu | "
                "full-path units: cache memo %llu, target memo %llu, cache long way %llu (+%llu no memo), target long way %llu "
                "(+%llu no memo: depth format %llu, depth buffer there %llu, other targets %llu), depth as colour %llu, depth snapshot %llu, "
                "own copy %llu, disabled %llu | fp_texp from memo %llu, %llu mismatches%c",
                (unsigned long long)s_txr_rt_hits, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7],
                c[0], c[1], c[2], c[3], c[4], c[5], (unsigned long long)s_rtnm[1], (unsigned long long)s_rtnm[2],
                (unsigned long long)s_rtnm[3], c[6], c[7], c[8], c[9], (unsigned long long)s_texp_hits, (unsigned long long)s_texp_bad, 10);
        s_txr_rt_hits = 0; memset(s_txr_why, 0, sizeof s_txr_why); memset(s_tsrc, 0, sizeof s_tsrc); s_texp_hits = 0;
        memset(s_rtnm, 0, sizeof s_rtnm);
    }
    fprintf(stderr, "[rsx engine] texture masks: %llu units decoded again, %llu checked, %llu mismatches (RACACIT_TEXMASK_INC)%c",
            (unsigned long long)s_um_units, (unsigned long long)s_um_checks, (unsigned long long)s_um_bad, 10);
    s_um_units = s_um_checks = 0;
    fprintf(stderr, "[rsx engine] pipeline reuse: %llu draws reused the pipeline of the one before, %llu checked, %llu mismatches%c",
            (unsigned long long)s_pr_hits, (unsigned long long)s_pr_checked, (unsigned long long)s_pr_bad, 10);
    s_pr_hits = s_pr_checked = 0;
    fprintf(stderr, "[rsx engine] fragment programs written and read again: %llu kept by their shape, %llu walked "
            "(other register %llu, shape differs %llu, no shape %llu, no epoch %llu; %.0f bytes a walk)%c",
            (unsigned long long)s_fp_shape_kept, (unsigned long long)s_fp_shape_walks,
            (unsigned long long)s_fp_walk_why[0], (unsigned long long)s_fp_walk_why[1], (unsigned long long)s_fp_walk_why[2],
            (unsigned long long)s_fp_walk_why[3], s_fp_shape_walks ? (double)s_fp_walk_bytes / (double)s_fp_shape_walks : 0.0, 10);
    s_fp_shape_kept = s_fp_shape_walks = 0;
    s_fp_walk_why[0] = s_fp_walk_why[1] = s_fp_walk_why[2] = s_fp_walk_why[3] = 0; s_fp_walk_bytes = 0;
    fprintf(stderr, "[rsx engine] fragment programs by content: %llu of %llu looked up found shaped (%llu verify mismatches, RACACIT_FP_CONTENT=2)%c",
            (unsigned long long)s_fpk_hits, (unsigned long long)s_fpk_tries, (unsigned long long)s_fpk_bad, 10);
    s_fpk_hits = s_fpk_tries = s_fpk_bad = 0;
    fprintf(stderr, "[rsx engine] fragment programs with no end: %llu walks found none, %llu asks answered from memory (RACACIT_FP_NEG)%c",
            (unsigned long long)s_fp_zero_walks, (unsigned long long)s_fp_neg_hits, 10);
    s_fp_zero_walks = s_fp_neg_hits = 0;
    fprintf(stderr, "[rsx engine] geometry cache: %llu hits, %llu misses, %llu uncacheable, %.1f MB held, %llu let go%c",
            (unsigned long long)s_geom_hits, (unsigned long long)s_geom_misses,
            (unsigned long long)s_geom_uncached, (double)s_geom_bytes / 1048576.0,
            (unsigned long long)s_geom_swept, 10);
    fprintf(stderr, "[rsx engine] geometry misses: new %llu, changed %llu (%llu not hashed: rewritten every frame), promoted %llu, no-content %llu; %.1f MB converted%c",
            (unsigned long long)s_geom_miss_new, (unsigned long long)s_geom_miss_changed,
            (unsigned long long)s_geom_churn_skips,
            (unsigned long long)s_geom_miss_promote, (unsigned long long)s_geom_miss_nocontent,
            (double)s_geom_miss_bytes / 1048576.0, 10);
    { const double M = 1048576.0;   /* 0.2.0.11 */
      fprintf(stderr, "[rsx engine] geometry hashes: kept-entry checks %llu (%.1f MB), indices only %llu (%.1f MB), "
              "block route %llu (%.1f MB), ordinary route %llu (%.1f MB) | converted by why it missed: new %.1f MB, "
              "changed %.1f, kept %.1f, not hashed %.1f, no content %.1f | kept and lost %llu (%llu within 16 frames), "
              "held back %llu | next-entry guesses %llu, %.1f%% right%c",
              (unsigned long long)s_ghash[0][0], s_ghash[0][1] / M, (unsigned long long)s_ghash[1][0], s_ghash[1][1] / M,
              (unsigned long long)s_ghash[2][0], s_ghash[2][1] / M, (unsigned long long)s_ghash[3][0], s_ghash[3][1] / M,
              s_gconv[0] / M, s_gconv[1] / M, s_gconv[2] / M, s_gconv[3] / M, s_gconv[4] / M,
              (unsigned long long)s_geom_lost, (unsigned long long)s_geom_lost_soon, (unsigned long long)s_geom_held_back,
              (unsigned long long)s_gpf[0], s_gpf[0] ? 100.0 * (double)s_gpf[1] / (double)s_gpf[0] : 0.0, 10);
      fprintf(stderr, "[rsx engine] kept-entry checks by page state (0.2.0.25), checks (same bytes): written pages only %llu (%llu), "
              "hot pages only %llu (%llu), both %llu (%llu), neither %llu (%llu) | index pages armed %llu written %llu hot %llu "
              "open %llu other %llu | vertex pages armed %llu written %llu hot %llu open %llu other %llu%c",
              (unsigned long long)(s_kc[2][0] + s_kc[2][1]), (unsigned long long)s_kc[2][1],
              (unsigned long long)(s_kc[1][0] + s_kc[1][1]), (unsigned long long)s_kc[1][1],
              (unsigned long long)(s_kc[3][0] + s_kc[3][1]), (unsigned long long)s_kc[3][1],
              (unsigned long long)(s_kc[0][0] + s_kc[0][1]), (unsigned long long)s_kc[0][1],
              (unsigned long long)s_kcp[0][0], (unsigned long long)s_kcp[0][1], (unsigned long long)s_kcp[0][2],
              (unsigned long long)s_kcp[0][3], (unsigned long long)s_kcp[0][4],
              (unsigned long long)s_kcp[1][0], (unsigned long long)s_kcp[1][1], (unsigned long long)s_kcp[1][2],
              (unsigned long long)s_kcp[1][3], (unsigned long long)s_kcp[1][4], 10);
      memset(s_kc, 0, sizeof s_kc); memset(s_kcp, 0, sizeof s_kcp);
      if (s_vtx_raw > 0) {   /* 0.2.0.29 */
          fprintf(stderr, "[rsx engine] raw vertices (RACACIT_VTX_RAW): %llu draws, %.1f MB of guest bytes (float4 over their spans "
                  "%.1f MB) | refused: format %llu, instanced or spans %llu, alignment %llu, sparse or large span %llu, "
                  "range or pointer %llu%c", (unsigned long long)s_raw_st[0], s_raw_st[1] / 1048576.0, s_raw_st[2] / 1048576.0,
                  (unsigned long long)s_raw_st[3], (unsigned long long)s_raw_st[4], (unsigned long long)s_raw_st[5],
                  (unsigned long long)s_raw_st[6], (unsigned long long)s_raw_st[7], 10);
          memset(s_raw_st, 0, sizeof s_raw_st);
      }
      memset(s_ghash, 0, sizeof s_ghash); memset(s_gconv, 0, sizeof s_gconv); memset(s_gpf, 0, sizeof s_gpf);
      s_geom_lost = s_geom_lost_soon = s_geom_held_back = 0;
      fprintf(stderr, "[rsx engine] first sightings on the ordinary route: %llu hashed, %llu with bytes seen before at another address (%.1f MB of conversion)%c",
              (unsigned long long)s_gnp[0], (unsigned long long)s_gnp[1], s_gnp[2] / M, 10);
      memset(s_gnp, 0, sizeof s_gnp); }
    fprintf(stderr, "[rsx engine] vertex blocks: %llu hits, %llu builds (%llu grown, %llu rewritten), written ones with the same bytes %llu (%llu used as they were), %llu fell back; %.1f MB converted, %.1f MB held%c",
            (unsigned long long)s_vb_hits, (unsigned long long)s_vb_builds, (unsigned long long)s_vb_grows,
            (unsigned long long)s_vb_dirty, (unsigned long long)s_vb_same, (unsigned long long)s_vb_rc_hits,
            (unsigned long long)s_vb_fallback,
            (double)s_vb_conv_bytes / 1048576.0, (double)s_vb_held / 1048576.0, 10);
    s_vb_same = s_vb_rc_hits = 0;
    { const double nd = s_vb_hits + s_vb_builds ? (double)(s_vb_hits + s_vb_builds) : 1.0;
      fprintf(stderr, "[rsx engine] vertex block kcycles per draw: eligible %.2f scan %.2f ranges %.2f block %.2f sightings %.2f%c",
              s_vbst[0] / nd / 1e3, s_vbst[1] / nd / 1e3, s_vbst[2] / nd / 1e3, s_vbst[3] / nd / 1e3, s_vbst[4] / nd / 1e3, 10);
      memset(s_vbst, 0, sizeof s_vbst); }
    s_vb_hits = s_vb_builds = s_vb_grows = s_vb_dirty = s_vb_fallback = s_vb_conv_bytes = 0;
    s_geom_miss_new = s_geom_miss_changed = s_geom_miss_promote = s_geom_miss_nocontent = s_geom_miss_bytes = 0;
    s_geom_churn_skips = 0;
    s_geom_hits = s_geom_misses = s_geom_uncached = 0;
    fprintf(stderr, "[rsx engine] geometry first sightings kept to the set line (RACACIT_GEOM_SEEN): %llu, seen again from it %llu%c",
            (unsigned long long)s_gseen[0], (unsigned long long)s_gseen[1], 10);
    s_gseen[0] = s_gseen[1] = 0;
    fprintf(stderr, "[rsx engine] textures: %llu lookups (%.0f probes each, %u cached), %llu hashes %.1f MB %.1f Mcyc, %llu uploads %.1f Mcyc%c",
            (unsigned long long)s_tex_lookups, s_tex_lookups ? (double)s_tex_probe / (double)s_tex_lookups : 0.0,
            g.n_textures, (unsigned long long)s_tex_hashes, (double)s_tex_hash_bytes / 1048576.0,
            (double)s_tex_hash_cyc / 1e6, (unsigned long long)s_tex_ups, (double)s_tex_up_cyc / 1e6, 10);
    fprintf(stderr, "[rsx engine] texture slots %.1f Mcyc; %u surfaces, %u depth buffers%c",
            (double)s_tex_slot_cyc / 1e6, g.n_surfaces, g.n_zdepths, 10);
    s_tex_slot_cyc = 0;
    fprintf(stderr, "[rsx engine] constants: %llu of the draws saw uploads, %.1f slots each%c",
            (unsigned long long)s_const_dirty_draws,
            s_const_dirty_draws ? (double)s_const_dirty_slots / (double)s_const_dirty_draws : 0.0, 10);
    s_const_dirty_draws = s_const_dirty_slots = 0;
    { extern unsigned long long g_rsx_ww_poll_us, g_rsx_ww_polls, g_rsx_ww_pages;
      fprintf(stderr, "[rsx engine] write watch: %llu polls %.1f ms, %llu pages written; skipped hashing %llu texture and %llu geometry checks%c",
              g_rsx_ww_polls, (double)g_rsx_ww_poll_us / 1000.0, g_rsx_ww_pages,
              (unsigned long long)s_tex_ww_skips, (unsigned long long)s_geom_ww_skips, 10);
      extern unsigned long long g_rsx_ww_heap_us, g_rsx_ww_heap_polls, g_rsx_ww_range_us[3], g_rsx_ww_demand_pulls;
      extern unsigned rsx_ww_heap_span_mb(void);
      fprintf(stderr, "[rsx engine] write watch split: %llu heap polls %.1f ms (span %u MB); full polls by range %.1f / %.1f / %.1f ms; "
              "%llu chunks read at their first check%c",
              g_rsx_ww_heap_polls, (double)g_rsx_ww_heap_us / 1000.0, rsx_ww_heap_span_mb(), (double)g_rsx_ww_range_us[0] / 1000.0,
              (double)g_rsx_ww_range_us[1] / 1000.0, (double)g_rsx_ww_range_us[2] / 1000.0, g_rsx_ww_demand_pulls, 10);
      g_rsx_ww_heap_us = g_rsx_ww_heap_polls = g_rsx_ww_range_us[0] = g_rsx_ww_range_us[1] = g_rsx_ww_range_us[2] = 0;
      g_rsx_ww_demand_pulls = 0;
      g_rsx_ww_polls = g_rsx_ww_poll_us = g_rsx_ww_pages = 0; s_tex_ww_skips = s_geom_ww_skips = 0; }
    fprintf(stderr, "[rsx engine] depth snapshots %llu, depth-as-colour builds %llu, unit memo hits %llu, depth read in place %llu%c",
            (unsigned long long)s_snap_builds, (unsigned long long)s_ascolor_builds, (unsigned long long)s_memo_hits,
            (unsigned long long)s_zview_reads, 10);
    s_snap_builds = s_ascolor_builds = s_memo_hits = s_zview_reads = 0;
    fprintf(stderr, "[rsx engine] texture stage: decode %.0f Mcyc, memo %.0f Mcyc, vertex units %.0f Mcyc, %llu unmemoised units; cache %u/%u, %llu evictions; %u surfaces, %u depths%c",
            s_tsub[0] / 1e6, s_tsub[1] / 1e6, s_tsub[3] / 1e6, (unsigned long long)s_tsub_n,
            g.n_textures, (unsigned)ENG_MAX_TEXTURES, (unsigned long long)s_tex_evicts, g.n_surfaces, g.n_zdepths, 10);
    s_tex_evicts = 0;
    memset(s_tsub, 0, sizeof s_tsub); s_tsub_n = 0;
    /* RSX_ENG_LIST_DUMP=1: what fills the surface and depth lists (once). */
    { static int done = 0;
      if (!done && getenv("RSX_ENG_LIST_DUMP") && g.n_zdepths >= ENG_MAX_ZDEPTHS && g.n_surfaces >= ENG_MAX_SURFACES) { done = 1;
          for (u32 i = 0; i < g.n_zdepths; i++)
              fprintf(stderr, "[eng-list] z%u %u:0x%08X %ux%u used %ux%u write %u%c", i, g.zdepths[i].location,
                      g.zdepths[i].offset, g.zdepths[i].w, g.zdepths[i].h, g.zdepths[i].used_w, g.zdepths[i].used_h,
                      g.zdepths[i].had_write, 10);
          for (u32 i = 0; i < g.n_surfaces; i++)
              fprintf(stderr, "[eng-list] s%u %u:0x%08X %ux%u fmt %d age %u written %u%c", i, g.surfaces[i].location,
                      g.surfaces[i].offset, g.surfaces[i].w, g.surfaces[i].h, (int)g.surfaces[i].fmt,
                      g.surf_serial - g.surfaces[i].last_use, g.surfaces[i].color_written, 10);
      } }
    s_tex_lookups = s_tex_probe = s_tex_hashes = s_tex_hash_bytes = s_tex_hash_cyc = s_tex_ups = s_tex_up_cyc = 0;
    s_sink_calls = 0;
}

/* Whether any per-draw diagnostic is asked for (RSX_ENG_TRACE_*, _PROBE*,
 * _PPM_AT*, _FRAMELOG_*, _ZPROBE_W): read once. Off -- always, in play -- a
 * draw passes all of them with one branch; their ~40 checks and the target-set
 * count (a search of up to 48 entries) otherwise ran on every draw. */
static int eng_draw_diag(void)
{
    static int on = -1;
    if (on < 0) {
        static const char* const k[] = {
            "RSX_ENG_TRACE_TARGETS", "RSX_ENG_TRACE_OFFSET", "RSX_ENG_TRACE_TEX", "RSX_ENG_TRACE_FILE",
            "RSX_ENG_TRACE_PIPE", "RSX_ENG_TRACE_PRIM", "RSX_ENG_TRACE_W", "RSX_ENG_FRAMELOG_GATE",
            "RSX_ENG_ZPROBE_W", "RSX_ENG_PPM_AT", "RSX_ENG_PPM_AT2", "RSX_ENG_PROBE", "RSX_ENG_PROBE_FILE" };
        on = 0;
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) if (getenv(k[i])) on = 1;
    }
    return on;
}

static void sink_end_draw(void* user, const rsx_dispatch* r);
static void sink_end(void* user, const rsx_dispatch* r)
{
    s_gp_in_draw = 1; s_gp_ok = 0;
    sink_end_draw(user, r);
    s_gp_in_draw = 0; s_gp_ok = 0;
}
static void sink_end_draw(void* user, const rsx_dispatch* r)
{
    u64 _st = eng_tsc();
    const u64 hf0_ = eng_hf_draw_tsc();
    s_sink_calls++;
    { static int s_init; if (__builtin_expect(!s_init, 0)) { s_init = 1; s_eng_stats_on = getenv("RSX_ENG_STATS") != NULL; } }
    (void)user; (void)r;
    if (!g.ready || !dc.n_packets || !dc.fetch_ok) return;
    eng_arena_reset();
    /* Mixed geometry sources have no defined concatenation here. Reject the
     * whole group instead of drawing partial/misordered geometry. */
    if (dc.n_immediate && (dc.n_arr || dc.n_idx || dc.inl_bytes ||
                          r->inline_dropped != dc.inline_dropped_at_begin)) return;

    const u32 prim = g.rsx.current_primitive;
    /* Alpha test on with NEVER: every fragment fails it, and a failed
     * fragment writes no colour, depth or stencil -- the draw leaves no trace
     * (A Crack in Time's refraction quads: teleports, fire haze, the Dynamo
     * flash; rsx_draw_engine_decode_render_state). Not fetched, not drawn. */
    if ((rsx_dsp_reg(&g.rsx, M_ALPHA_TEST_ENABLE) & 1u) && (rsx_dsp_reg(&g.rsx, M_ALPHA_FUNC) & ~0x0200u) == 0u) {
        ENG_DROP(9); return;
    }
    /* The movies' subtitle backdrop: a band below the subtitle text, coloured
     * black at alpha 0.88-1 by its vertices, with unit 0 a 16x16 DXT1 at
     * local 0x0 (display buffer 0) remapped to constant one (0x55FF). Drawn
     * as the registers say it is a dark box behind every movie subtitle; on
     * the PS3 there is none -- the subtitles hang over the picture (owner,
     * v85; the cause was not found: remap, condition codes and vertex data
     * all read as the hardware documents them). This exact draw is skipped;
     * the subtitle text is a different draw. */
    if (rsx_dsp_reg(&g.rsx, 0x1A00u) == 0u) {   /* unit 0's offset register: most draws stop here */
      rsx_dsp_texture t0; rsx_dsp_get_texture(&g.rsx, 0, &t0);
      if (t0.enabled && t0.location == 0u && t0.offset == 0u && (t0.format & 0x9Fu) == 0x86u &&
          t0.width == 16u && t0.height == 16u && (t0.remap & 0xFFFFu) == 0x55FFu) {
          static int said;
          if (!said) { said = 1; fprintf(stderr, "[rsx engine] movie subtitle backdrop skipped (16x16 DXT1 at 0:0, remap 55FF)%c", 10); }
          ENG_DROP(9); return;
      } }
    /* Everything that becomes triangles -- lists, strips, fans, quads, quad
     * strips and polygons -- is REBUILT into one triangle list through an
     * index buffer. A host strip topology cannot express a restart cut, which
     * is the whole reason the reference engine rebuilds them, and rebuilding
     * is also what lets repeated references share an uploaded vertex. Points
     * and lines pass through as the guest issued them, and anything left that
     * would need an expansion this engine does not have is dropped rather
     * than drawn as something else. */
    rsx_topology topology = RSX_TOPOLOGY_TRIANGLES;
    int scratch = 0;
    const int rebuild = eng_topology_rebuild(prim, 0, &scratch) != 0;
    if (!rebuild) {
        if (rsx_primitive_needs_expansion(prim)) { ENG_DROP(0); return; }
        topology = rsx_primitive_topology(prim);
        if (topology == RSX_TOPOLOGY_UNSUPPORTED) { ENG_DROP(1); return; }
    }

    rsx_vertex_layout_plan layout;
    { const u64 t_ = eng_rdtsc(); eng_vertex_layout(&layout); s_gstage[0] += eng_rdtsc() - t_; }
    eng_geom geo;
    { const int why = eng_geom_get(&layout, prim, rebuild, &geo);
      STAGE(0);
      if (why) { ENG_DROP(why); return; } }
    const int indexed = geo.indices != NULL || geo.gpu_indexed;
    const u32 n_draw = geo.n_draw;
    if (geo.raw) {   /* 0.2.0.29: the guest's bytes -- a raw-layout pipeline reads them (eng_raw_build) */
        layout.raw = 1;
        memcpy(layout.raw_code, geo.raw_code, sizeof layout.raw_code);
        memcpy(layout.raw_stride, geo.raw_stride, sizeof layout.raw_stride);
    }

    rsx_be_render_state rs;
    rsx_draw_engine_decode_render_state(&g.rsx, &rs);
    /* RSX_ENG_DBG=<bits>: neutralise one piece of render state for every draw,
     * to find which one is eating a frame that draws but shows nothing.
     * 1 depth test off, 2 culling off, 8 alpha test off, 16 stencil off,
     * 32 blending off, 64 write all colour channels, 128 depth compare
     * ALWAYS (test on, so depth is still written -- bit 1 stops the writes). */
    { static long s_dbg = -1;
      if (s_dbg < 0) { const char* e = getenv("RSX_ENG_DBG"); s_dbg = e ? strtol(e, 0, 0) : 0; }
      if (s_dbg) {
          if (s_dbg & 1)  rs.depth_test = 0;
          if (s_dbg & 2)  rs.cull_enable = 0;
          if (s_dbg & 8)  rs.alpha_test_enable = 0;
          if (s_dbg & 16) rs.stencil_enable = 0;
          if (s_dbg & 32) rs.blend_enable = 0;
          if (s_dbg & 64) rs.color_mask = 0x01010101u;
          if (s_dbg & 128) rs.depth_func = 0x0207u;   /* depth test ALWAYS: writes kept, every draw's depth seen */
      } }

    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    if (!n_targets) { ENG_DROP(6); return; }
    const u32 target = targets[0];
    /* RSX_ENG_SKIP_TARGET=<hex>[,<hex>...]: drop every draw into those colour
     * targets -- which pass puts a given artefact on screen. */
    { static int n_sk = -1; static u32 sk[8];
      if (n_sk < 0) { n_sk = 0; const char* e = getenv("RSX_ENG_SKIP_TARGET");
                      while (e && *e && n_sk < 8) { sk[n_sk++] = (u32)strtoul(e, (char**)&e, 16); if (*e == ',') e++; else break; } }
      for (int i = 0; i < n_sk; i++) if (g.surfaces[target].offset == sk[i]) { ENG_DROP(6); return; } }
    /* RSX_ENG_SKIP_RANGE=<hex target>:<first>:<last>: drop that target's
     * draws numbered first..last within each frame -- bisects one draw. */
    { static int on = -1; static u32 st, sfirst, slast, n, fr;
      if (on < 0) { const char* e = getenv("RSX_ENG_SKIP_RANGE");
                    on = e && sscanf(e, "%x:%u:%u", &st, &sfirst, &slast) == 3; }
      if (on && g.surfaces[target].offset == st) {
          if (fr != g.frames) { fr = g.frames; n = 0; }
          const u32 k = n++;
          if (k >= sfirst && k <= slast) { ENG_DROP(6); return; }
      } }

    /* Bloom off (g_racacit_bloom 0, RACACIT_BLOOM=off in the host UI). The
     * glow goes back over the scene in one full-target quad that samples a
     * single colour target a quarter of the target's width and height (A
     * Crack in Time: 240x176 into 960x704, after the blur passes, blended
     * SRC_ALPHA, ONE). Off drops that draw. There's no weaker setting: a
     * SRC_ALPHA source factor has no constant-scaled form in one blend
     * factor. On (the default) skips the check. */
    if (__builtin_expect(!__atomic_load_n(&g_racacit_bloom, __ATOMIC_RELAXED), 0) && prim == 8u) {
        rsx_dsp_texture b0;
        rsx_dsp_get_texture(&g.rsx, 0, &b0);
        if (b0.enabled && b0.location == 0u && (b0.format & 0x9Fu) == 0x85u &&
            b0.width * 4u == g.surfaces[target].w && b0.height * 4u == g.surfaces[target].h) {
            /* The fragment program samples unit 0 alone (other units may
             * still read as enabled from earlier draws), and the draw adds
             * itself over the scene (SRC_ALPHA, ONE, FUNC_ADD): an ordinary
             * quad of that shape, or one that subtracts, keeps drawing. */
            if (eng_fp_tex_mask() == 1u && rs.blend_enable &&
                rs.sf_rgb == 0x0302u && rs.df_rgb == 0x0001u && rs.eq_rgb == 0x8006u) {
                static int said;
                if (!said) {
                    said = 1;
                    fprintf(stderr, "[rsx engine] bloom composite: %ux%u at 0x%08X into 0x%08X, off%c",
                            b0.width, b0.height, b0.offset, g.surfaces[target].offset, 10);
                }
                ENG_DROP(6);
                return;
            }
        }
    }

    rsx_dsp_surface sf;
    rsx_dsp_viewport vp;
    eng_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    const u32 aag = eng_aa_grid(), asx = ENG_AA_X(aag), asy = ENG_AA_Y(aag);
    const u32 zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset,
                                     sf.clip_w * asx, sf.clip_h * asy);
    if (zslot != ENG_INVALID) g.zdepths[zslot].bpp = sf.depth_format == 1 ? 2u : 4u;

    /* A guest program pair that will not translate has no fallback: the draw
     * is dropped, as the reference engine drops it. Substituting the built-in
     * program would draw the geometry in the wrong colours, which is harder to
     * see than a missing object and hides the translation failure. */
    int pipeline_is_fixed = 1;
    u32 tex_used = 0;
    u64 fp_hash = 0;
    eng_depth_bounds_prepare(zslot, &rs);
    const u32 pipeline = eng_pipeline_get(&layout, &rs,
                                          eng_surface_format(sf.color_format),
                                          n_targets, &pipeline_is_fixed, &tex_used,
                                          &fp_hash);
    if (!pipeline) { ENG_DROP(7); return; }
    if (fp_hash && eng_debug_fp(fp_hash, pipeline)) return;

    /* Textures before any pipeline or target binding: a cache refresh can
     * replace a resource, and the backend is free to submit while doing it. */
    u32 textures[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES];
    u32 vtextures[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_sampler_desc vsamplers[RSX_BE_MAX_VERTEX_TEXTURES];
    memset(textures, 0, sizeof textures);
    memset(samplers, 0, sizeof samplers);
    memset(vtextures, 0, sizeof vtextures);
    memset(vsamplers, 0, sizeof vsamplers);
    STAGE(1);
    static int s_all_units = -1;     /* RSX_ENG_ALL_UNITS=1: resolve every enabled unit, as before */
    if (s_all_units < 0) { const char* e = getenv("RSX_ENG_ALL_UNITS"); s_all_units = e && *e == '1'; }
    const u32 fp_mask_ = s_all_units ? 0xFFFFu : eng_fp_tex_mask();
    (void)tex_used;   /* RACiT resolves by eng_fp_tex_mask; upstream's tex_used is the same set */
    /* The depth-bounds copy's unit is not the guest's (upstream, a backend
     * without set_depth_bounds): its texture state is not resolved. */
    const u32 dbz_bit = s_dbz.unit ? 1u << (s_dbz.unit - 1u) : 0u;
    u32 tex_mask = sink_bind_textures(targets, n_targets, zslot, fp_mask_ & ~dbz_bit,
                                      textures, samplers);
    if (tex_mask == ENG_INVALID) return;
    if (dbz_bit) {
        textures[s_dbz.unit - 1u] = s_dbz.copy;
        memset(&samplers[s_dbz.unit - 1u], 0, sizeof samplers[0]);
        tex_mask |= dbz_bit;
    }
    if (eng_verify(8) && !s_all_units) {
        for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
            if (!((fp_mask_ >> u) & 1u) || textures[u]) continue;
            rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
            static u64 seen[512]; const u64 k = ((u64)t.offset << 20) ^ ((u64)t.format << 8) ^ u ^ ((u64)t.enabled << 63);
            u32 i = (u32)(k % 509u); int known = 0;
            for (u32 j = 0; j < 8; j++) if (seen[(i + j) % 512] == k) { known = 1; break; } else if (!seen[(i + j) % 512]) { seen[(i + j) % 512] = k; break; }
            if (!known)
                fprintf(stderr, "[verify] draw samples unit %u with nothing bound: %s, %u:0x%08X %ux%u fmt 0x%02X (frame %u)%c",
                        u, t.enabled ? "enabled" : "DISABLED unit", t.location, t.offset, t.width, t.height, t.format, g.frames, 10);
        }
    }
    const u64 _tv = eng_rdtsc();
    static u32 vm_gen = ~0u, vm_mask;
    if (vm_gen != g.rsx.vtex_gen) { vm_mask = eng_vtex_mask(); vm_gen = g.rsx.vtex_gen; }
    const u32 vtex_mask = sink_bind_vertex_textures(vm_mask, vtextures,
                                                    vsamplers);
    s_tsub[3] += eng_rdtsc() - _tv;

    /* (eng_pipeline_get ran before the textures, as upstream has it.) */
    STAGE(2);
    STAGE(3);
    u64 _ct = _st;
    if (__builtin_expect(s_eng_stats_on, 0)) {   /* RSX_ENG_STATS: how often a draw repeats the one before (0.2.0.8) */
        static u32 p_tex[RSX_BE_MAX_TEXTURES], p_vtex[RSX_BE_MAX_VERTEX_TEXTURES], p_pipe, p_tgt[RSX_BE_MAX_COLOR_TARGETS], p_ntgt, p_z;
        static rsx_be_sampler_desc p_smp[RSX_BE_MAX_TEXTURES];
        const int tx = !memcmp(p_tex, textures, sizeof textures) && !memcmp(p_smp, samplers, sizeof samplers) &&
                       !memcmp(p_vtex, vtextures, sizeof vtextures);
        const int tg = p_ntgt == n_targets && p_z == zslot && !memcmp(p_tgt, targets, n_targets * sizeof targets[0]);
        const int pp = p_pipe == pipeline;
        s_rep[0]++; s_rep[1] += tx; s_rep[2] += pp; s_rep[3] += tg; s_rep[4] += tx && pp && tg;
        memcpy(p_tex, textures, sizeof textures); memcpy(p_smp, samplers, sizeof samplers);
        memcpy(p_vtex, vtextures, sizeof vtextures); memcpy(p_tgt, targets, n_targets * sizeof targets[0]);
        p_ntgt = n_targets; p_z = zslot; p_pipe = pipeline;
    }
    ENG_DROP(8);                                   /* not a drop: reached the backend */

    /* The transform constant block, then the viewport epilogue the vertex
     * program's tail multiplies by: RSX window coordinates mapped into the
     * host's clip space (rsx_live_draw.c:6143-6156). */
    const float W = sf.clip_w ? (float)sf.clip_w : (float)g.width;
    const float H = sf.clip_h ? (float)sf.clip_h : (float)g.height;
    /* The guest viewport is in pixels; an antialiased surface's clip is in
     * samples (aa_sx x aa_sy per pixel), so map NDC over the pixel extent. */
    const float Wv = W / (float)sf.aa_sx;
    const float Hv = H / (float)sf.aa_sy;
    float xf[8] = { 1, 1, 1, 0, 0, 0, 0, 0 };
    if (vp.scale[0] != 0.0f || vp.translate[0] != 0.0f) {
        xf[0] = vp.scale[0] / (Wv * 0.5f);
        xf[1] = -(vp.scale[1] / (Hv * 0.5f));
        xf[2] = vp.scale[2];
        xf[4] = (vp.translate[0] - Wv * 0.5f) / (Wv * 0.5f);
        xf[5] = -((vp.translate[1] - Hv * 0.5f) / (Hv * 0.5f));
        xf[6] = vp.translate[2];
    }
    /* Polygon offset, constant part: units times the GUEST depth format's
     * step (2^-16 for Z16, 2^-24 for Z24S8), added to window z through the
     * epilogue (z += units*r*w/w). The host depth buffer is D32_SFLOAT, and
     * Vulkan scales a float format's constant bias by 2^(exponent(z)-23) per
     * primitive: on a Z16 shadow map at z ~0.1 that is ~2000x less bias than
     * the RSX applies, and the casters self-shadowed (acne). The slope part
     * stays a depth bias (set_depth_bias below, format independent).
     * RSX_ENG_DBIAS_HOST=1 restores the host bias for both parts. */
    static int s_dbias_host = -1;
    if (s_dbias_host < 0) s_dbias_host = getenv("RSX_ENG_DBIAS_HOST") ? 1 : 0;
    if (!s_dbias_host && rs.poly_bias != 0.0f)
        xf[6] += rs.poly_bias * (sf.depth_format == 1 ? (1.0f / 65536.0f) : (1.0f / 16777216.0f));
    /* Only the slots uploaded since the last draw: g.vp_cb keeps the rest.
     * The whole 8 KB block per draw was most of the RSX thread's memcpy. */
    if (g.rsx.const_dirty_hi > g.rsx.const_dirty_lo) {
        memcpy(g.vp_cb + g.rsx.const_dirty_lo * 16u, g.rsx.constants[g.rsx.const_dirty_lo],
               (g.rsx.const_dirty_hi - g.rsx.const_dirty_lo) * 16u);
        eng_vp_dirty(g.rsx.const_dirty_lo * 16u, g.rsx.const_dirty_hi * 16u);
        s_const_dirty_draws++; s_const_dirty_slots += g.rsx.const_dirty_hi - g.rsx.const_dirty_lo;
        g.rsx.const_dirty_lo = g.rsx.const_dirty_hi = 0;
        s_vp_cb_changed = 1;
    }
    if (memcmp(g.vp_cb + RSX_DSP_NUM_CONSTANTS * 16u, xf, sizeof xf)) {
        memcpy(g.vp_cb + RSX_DSP_NUM_CONSTANTS * 16u, xf, sizeof xf);
        eng_vp_dirty(RSX_DSP_NUM_CONSTANTS * 16u, RSX_DSP_NUM_CONSTANTS * 16u + (u32)sizeof xf);
        s_vp_cb_changed = 1;
    }
    CSTAGE(0);
    if (__builtin_expect(s_cur_pipe_loops, 0)) eng_loop_probe();

    if (__builtin_expect(eng_draw_diag(), 0)) {   /* RSX_ENG_TRACE_*: off unless asked for */
    /* RSX_ENG_TRACE_TARGETS=1: per frame, how many draws went to each target
     * set (printed every 120 presents by eng_targets_report). */
    { int found = 0; const u32 aa = (rsx_dsp_reg(&g.rsx, 0x0208u) >> 12) & 0xFu;   /* SURFACE_FORMAT antialias */
      for (u32 i = 0; i < s_tt_n; i++)
          if (s_tt[i].slot == target && s_tt[i].n == n_targets && s_tt[i].zslot == zslot && s_tt[i].aa == aa) { s_tt[i].count++; found = 1; break; }
      if (!found && s_tt_n < 48) { s_tt[s_tt_n].slot = target; s_tt[s_tt_n].n = n_targets; s_tt[s_tt_n].zslot = zslot;
                                   s_tt[s_tt_n].aa = aa; s_tt[s_tt_n].count = 1; s_tt_n++; } }

    /* RSX_ENG_TRACE_OFFSET=<hex>: describe the draws aimed at the colour target
     * at that offset -- what each one samples and with which state -- from
     * present RSX_ENG_TRACE_AFTER on, RSX_ENG_TRACE_MAX lines (default 48).
     * For following a picture from one render target to the next. */
    /* RSX_ENG_TRACE_TEX=<hex>: the same, for every draw (into any target)
     * that samples a texture at that offset -- who reads a buffer. */
    { static long s_to = -2, s_after = 0, s_max = 48, s_tt_off = -1; static long s_tn = 0;
      if (s_to == -2) { const char* e = getenv("RSX_ENG_TRACE_OFFSET"); s_to = e ? (long)strtoul(e, 0, 16) : -1;
                        const char* t = getenv("RSX_ENG_TRACE_TEX");    s_tt_off = t ? (long)strtoul(t, 0, 16) : -1;
                        const char* a = getenv("RSX_ENG_TRACE_AFTER"); if (a) s_after = atol(a);
                        const char* m = getenv("RSX_ENG_TRACE_MAX");   if (m) s_max = atol(m); }
      /* RSX_ENG_TRACE_FILE=<file>: anything written there while the game runs
       * restarts the trace at the next frame (budget RSX_ENG_TRACE_MAX again;
       * the file is emptied once read) -- trace the moment you want, not the
       * level start. */
      { static const char* tf = (const char*)-1; static u32 tchk = ~0u;
        if (tf == (const char*)-1) { tf = getenv("RSX_ENG_TRACE_FILE"); if (tf) s_after = 0x7FFFFFFF; }
        if (tf && g.frames != tchk && g.frames % 15u == 0u) {
            tchk = g.frames;
            FILE* f = fopen(tf, "rb");
            if (f) { const int c = fgetc(f); fclose(f);
                     if (c != EOF) { f = fopen(tf, "wb"); if (f) fclose(f);
                                     s_after = (long)g.frames + 1; s_tn = 0; s_clearlog_from = g.frames + 1u;
                                     fprintf(stderr, "[rsx trace] file: tracing from frame %ld%c", s_after, 10); } } } }
      int samples_it = 0;
      if (s_tt_off >= 0)
          for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
              if (!(tex_mask & (1u << u))) continue;
              rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
              if (t.offset == (u32)s_tt_off) { samples_it = 1; break; }
          }
      /* RSX_ENG_TRACE_PIPE=<hex key>: the draws with that pipeline. */
      static u64 s_tpk = 1;
      if (s_tpk == 1) { const char* k = getenv("RSX_ENG_TRACE_PIPE"); s_tpk = k ? strtoull(k, 0, 16) : 0; }
      /* RSX_ENG_TRACE_PRIM=<n>[:<blend sfactor hex>]: the draws of that
       * primitive type (8 = quads: A Crack in Time's particles), optionally
       * only those blending with that source factor. */
      static long s_tprim = -2; static long s_tsf = -1, s_ttg = -1;
      if (s_tprim == -2) { const char* p = getenv("RSX_ENG_TRACE_PRIM"); s_tprim = p ? atol(p) : -1;
                           const char* c = p ? strchr(p, ':') : NULL; if (c && c[1] && c[1] != ':') s_tsf = (long)strtoul(c + 1, 0, 16);
                           const char* c2 = c ? strchr(c + 1, ':') : NULL; if (c2) s_ttg = (long)strtoul(c2 + 1, 0, 16); }
      const int prim_hit = s_tprim >= 0 && (long)prim == s_tprim &&
                           (s_tsf < 0 || (rs.blend_enable && (long)rs.sf_rgb == s_tsf)) &&
                           (s_ttg < 0 || g.surfaces[target].offset == (u32)s_ttg);
      if (((s_to >= 0 && g.surfaces[target].offset == (u32)s_to) || samples_it || eng_trace_width_ok(g.surfaces[target].w) ||
           (s_tpk && s_last_pipe_key == s_tpk) || prim_hit) &&
          (long)g.frames >= s_after && s_tn < s_max && eng_trace_period_ok() && eng_trace_per_pipe_ok(s_last_pipe_key)) {
          s_tn++;
          { u64 pk = 0; for (u32 i = 0; i < g.n_pipelines; i++) if (g.pipelines[i].handle == pipeline) { pk = g.pipelines[i].key; break; }
            fprintf(stderr, "[rsx trace]   pipeline %016llx\n", (unsigned long long)pk); }
          fprintf(stderr, "[rsx trace] frame %u -> %08X %ux%u (x%u targets) prim %u n=%u | blend %u (%X,%X) depth t%u w%u f%X"
                          " alpha %u cull %u mask %08X | vp scale %.1f,%.1f tr %.1f,%.1f clip %ux%u\n",
                  g.frames, g.surfaces[target].offset, g.surfaces[target].w, g.surfaces[target].h, n_targets,
                  (unsigned)prim, n_draw, rs.blend_enable, rs.sf_rgb, rs.df_rgb, rs.depth_test, rs.depth_write,
                  rs.depth_func, rs.alpha_test_enable, rs.cull_enable, rs.color_mask,
                  vp.scale[0], vp.scale[1], vp.translate[0], vp.translate[1], sf.clip_w, sf.clip_h);
          { const u32 cmin = rsx_dsp_reg(&g.rsx, 0x0394), cmax = rsx_dsp_reg(&g.rsx, 0x0398);
            float fmin, fmax; memcpy(&fmin, &cmin, 4); memcpy(&fmax, &cmax, 4);
            fprintf(stderr, "[rsx trace]     vp z scale %.6f tr %.6f | clip min %g max %g | zminmax ctrl %X%c",
                    vp.scale[2], vp.translate[2], fmin, fmax, rsx_dsp_reg(&g.rsx, 0x1D78), 10); }
          /* RSX_ENG_TRACE_REGS=1: every non-zero register below the texture block, to diff two draws' state. */
          { static int tr = -1; if (tr < 0) tr = getenv("RSX_ENG_TRACE_REGS") ? 1 : 0;
            if (tr) { fprintf(stderr, "[rsx trace]     regs");
                      for (u32 m = 0x100u; m < 0x2000u; m += 4u) { if (m >= 0x1A00u && m < 0x1C00u) continue;
                          const u32 v = rsx_dsp_reg(&g.rsx, m); if (v) fprintf(stderr, " %04X=%X", m, v); }
                      fputc(10, stderr); } }
          fprintf(stderr, "[rsx trace]     shader packer %08X (sRGB write %u) | targets", rsx_dsp_reg(&g.rsx, 0x1FECu),
                  rsx_dsp_reg(&g.rsx, 0x1FECu) & 1u);
          for (u32 i = 0; i < n_targets; i++)
              fprintf(stderr, " %08X/fmt %X", g.surfaces[targets[i]].offset, g.surfaces[targets[i]].rsx_fmt);
          fputc(10, stderr);
          for (u32 ai = 0; ai < 16; ai++) {
              rsx_dsp_vertex_attr va; rsx_dsp_get_vertex_attr(&g.rsx, ai, &va);
              if (!va.type || !va.size) continue;
              fprintf(stderr, "[rsx trace]     attr%u type %u size %u stride %u freq %u off 0x%08X loc %u%c", ai, va.type, va.size,
                      va.stride, va.frequency, va.offset, va.location, 10);
          }
          { static const u32 cl[] = { 0, 8, 9, 10, 11, 18, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40 };
            for (u32 k = 0; k < sizeof cl / sizeof cl[0]; k++) {
                const float* c = (const float*)g.rsx.constants[cl[k]];
                fprintf(stderr, "[rsx trace]     vc%u %g %g %g %g%c", cl[k], c[0], c[1], c[2], c[3], 10);
            }
            /* RSX_ENG_TRACE_VC=3,4,5,20: further vertex constants by index. */
            { static const char* ex = (const char*)1;
              if (ex == (const char*)1) ex = getenv("RSX_ENG_TRACE_VC");
              /* "all": every non-zero constant, full precision (for running a
               * traced draw's vertex program on the CPU) */
              if (ex && !strcmp(ex, "all"))
                  for (u32 ci = 0; ci < 512; ci++) { const float* c = (const float*)g.rsx.constants[ci];
                      if (c[0] != 0.0f || c[1] != 0.0f || c[2] != 0.0f || c[3] != 0.0f)
                          fprintf(stderr, "[rsx trace]     vc%u %.9g %.9g %.9g %.9g%c", ci, c[0], c[1], c[2], c[3], 10); }
              for (const char* q = (ex && !strcmp(ex, "all")) ? NULL : ex; q && *q; ) {
                  char* e_; const unsigned long ci = strtoul(q, &e_, 10);
                  if (e_ == q) break;
                  if (ci < 512) { const float* c = (const float*)g.rsx.constants[ci];
                      fprintf(stderr, "[rsx trace]     vc%lu %.9g %.9g %.9g %.9g%c", ci, c[0], c[1], c[2], c[3], 10); }
                  q = *e_ ? e_ + 1 : e_;
              } } }
          /* Every input slot of vertex 0, decoded, and the first raw bytes
           * of its attribute in guest memory. */
          if (geo.verts && layout.stride >= 16)
              for (u32 sl = 0; sl < layout.count; sl++) {
                  const float* fv = (const float*)(geo.verts + sl * 16u);
                  const u32 ai = layout.attrs[sl];
                  rsx_dsp_vertex_attr va; rsx_dsp_get_vertex_attr(&g.rsx, ai, &va);
                  const u8* rb = va.type ? eng_guest_ptr(NULL, va.location,
                      rsx_dsp_vertex_data_base_offset(&g.rsx) + va.offset, 8) : NULL;
                  fprintf(stderr, "[rsx trace]     v0 attr%u = %g %g %g %g  raw %02X %02X %02X %02X %02X %02X %02X %02X%c", ai,
                          fv[0], fv[1], fv[2], fv[3], rb ? rb[0] : 0, rb ? rb[1] : 0, rb ? rb[2] : 0, rb ? rb[3] : 0,
                          rb ? rb[4] : 0, rb ? rb[5] : 0, rb ? rb[6] : 0, rb ? rb[7] : 0, 10);
              }
          if (geo.verts && layout.stride >= 16) {
              const float* fv = (const float*)geo.verts;
              fprintf(stderr, "[rsx trace]     decoded v0 a0: %g %g %g %g | v1 a0: %g %g %g %g%c", fv[0], fv[1], fv[2], fv[3],
                      geo.n_upload > 1 ? ((const float*)(geo.verts + layout.stride))[0] : 0.0f,
                      geo.n_upload > 1 ? ((const float*)(geo.verts + layout.stride))[1] : 0.0f,
                      geo.n_upload > 1 ? ((const float*)(geo.verts + layout.stride))[2] : 0.0f,
                      geo.n_upload > 1 ? ((const float*)(geo.verts + layout.stride))[3] : 0.0f, 10);
          }
          fprintf(stderr, "[rsx trace]     stencil %u func %X ref %02X mask %02X wmask %02X ops %X/%X/%X back %X %X/%X/%X two-sided %u | zeta %08X pitch %u (zslot %u)\n",
                  rs.stencil_enable, rs.s_func, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu, rs.s_func_mask, rs.s_write_mask, rs.s_fail, rs.s_zfail, rs.s_zpass,
                  rs.bs_func, rs.bs_fail, rs.bs_zfail, rs.bs_zpass,
                  rs.stencil_two_sided, sf.zeta_offset, sf.zeta_pitch, zslot);
          { const u32 sh_ = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), sv_ = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
            fprintf(stderr, "[rsx trace]     scissor %u,%u %ux%u  shader_window %08X  zeta_fmt %08X%c", sh_ & 0xFFFFu, sv_ & 0xFFFFu,
                    sh_ >> 16, sv_ >> 16, rsx_dsp_reg(&g.rsx, 0x1D88), rsx_dsp_reg(&g.rsx, 0x0208), 10); }
          /* RSX_ENG_TRACE_VERTS=n: the first n decoded vertices of every
           * traced draw (default: 4, and only for the first 6 draws). */
          static int s_trace_verts = -1;
          if (s_trace_verts < 0) { const char* e_ = getenv("RSX_ENG_TRACE_VERTS"); s_trace_verts = e_ ? atoi(e_) : 0; }
          if ((n_draw <= 6 || s_trace_verts > 0) && geo.verts && layout.stride >= 16) {
              const u32 nv = s_trace_verts > 0 ? (u32)s_trace_verts : 4u;
              for (u32 vi = 0; vi < geo.n_upload && vi < nv; vi++) {
                  const float* fv = (const float*)(geo.verts + (u64)vi * layout.stride);
                  fprintf(stderr, "[rsx trace]     v%u (stride %u):", vi, layout.stride);
                  for (u32 k = 0; k < 40 && k * 4 < layout.stride; k++) fprintf(stderr, k % 4 ? " %.9g" : " | %.9g", fv[k]);
                  fprintf(stderr, "\n");
              }
          }
          for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
              if (!(tex_mask & (1u << u))) continue;
              rsx_dsp_texture t;
              rsx_dsp_get_texture(&g.rsx, u, &t);
              const char* src = "texture cache";
              for (u32 i = 0; i < g.n_surfaces; i++)
                  if (g.surfaces[i].handle && g.surfaces[i].location == t.location && g.surfaces[i].offset == t.offset)
                      { src = (i == target) ? "ITS OWN TARGET (not sampled)" : "render target"; break; }
              for (u32 i = 0; i < g.n_zdepths; i++)
                  if (g.zdepths[i].location == t.location && g.zdepths[i].offset == t.offset) { src = "depth buffer"; break; }
              fprintf(stderr, "[rsx trace]     tex%u loc %u offset %08X %ux%u fmt 0x%X pitch %u zfunc %u filter %08X remap %04X wrap %08X border %08X <- %s\n",
                      u, t.location, t.offset, t.width, t.height, t.format, t.pitch, (t.wrap >> 28) & 7u, t.filter,
                      t.remap & 0xFFFFu, t.wrap, t.border_color, s_tex_src[u] && *s_tex_src[u] ? s_tex_src[u] : src);
              if (s_tex_src[u] && !strcmp(s_tex_src[u], "colour target") && s_tex_src_slot[u] < g.n_surfaces)
                  fprintf(stderr, "[rsx trace]       (that target: %ux%u, written %d, surface format 0x%X)%c", g.surfaces[s_tex_src_slot[u]].w,
                          g.surfaces[s_tex_src_slot[u]].h, g.surfaces[s_tex_src_slot[u]].color_written,
                          g.surfaces[s_tex_src_slot[u]].rsx_fmt, 10);
          }
          for (u32 c = 0; c < g.fp_constants.count && c < 20; c++) {
              const float* fc = (const float*)g.fp_constants.values + c * 4u;
              fprintf(stderr, "[rsx trace]     fc%u %g %g %g %g%c", c, fc[0], fc[1], fc[2], fc[3], 10);
          }
          for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++)
              if ((tex_mask >> u) & 1u)
                  fprintf(stderr, "[rsx trace]     texp%u sub %.4f %.4f reint 0x%X%c", u, s_tex_sub[u][0], s_tex_sub[u][1], s_tex_reint[u], 10);
      } }
    }

    CSTAGE(1);
    /* The buffered fragment constants, then fp_alpha: the layout
     * rsx_fp_decompile_buffered_ex compiled the shader against. */
    const u32 nslots = g.fp_constants.count ? g.fp_constants.count : 1u;
    const int dyn_tex = eng_dyn_tex() && !pipeline_is_fixed;
    /* + fp_texp[16] (RACiT dynamic texture modes), or + fp_dbounds for an
     * upstream depth-bounded draw (never both: eng_depth_bounds_prepare). */
    const u32 fp_bytes = (nslots + 1u + (dyn_tex ? 16u : (s_dbz.unit ? 1u : 0u))) * 16u;
    if (g.fp_cb_cap < fp_bytes) {
        u8* n = (u8*)realloc(g.fp_cb, fp_bytes);
        if (!n) return;
        g.fp_cb = n;
        g.fp_cb_cap = fp_bytes;
    }
    memset(g.fp_cb, 0, fp_bytes);
    if (g.fp_constants.count)
        memcpy(g.fp_cb, g.fp_constants.values, g.fp_constants.count * 16u);
    { float* alpha = (float*)(g.fp_cb + nslots * 16u);
      alpha[0] = rsx_fp_alpha_ref(rs.alpha_ref_raw, rs.alpha_ref_format);
      /* WPOS in guest pixels (rsx_fp_decompiler input_expr): the backend's
       * pixel over the internal resolution and over the sample grid's rows
       * (the 4x pass's doubling). The 2x pass's columns: below. */
      alpha[1] = 1.0f / (g_rsx_res_scale * (float)asy);
      alpha[2] = alpha[3] = 0.0f;
      if (s_dbz.unit) { alpha[4] = s_dbz.mn; alpha[5] = s_dbz.mx; alpha[6] = alpha[7] = 0.0f; } }
    /* 0.2.0.25: the block is built again only when one of its inputs may have moved (s_texp_serial: a full
     * texture bind, a reused bind whose values changed, new texture masks); otherwise it is the last one
     * built -- most draws, and its loop was ~1.8% of the walker (0.2.0.23 profile). Never for a 3D unit
     * (it reads that unit's registers). RACACIT_TEXP_MEMO=0: every draw; =2: built every draw and compared. */
    static int s_texp_on = -1; static u32 s_texp_have; static float s_texp_blk[64];
    if (__builtin_expect(s_texp_on < 0, 0)) { const char* e = getenv("RACACIT_TEXP_MEMO"); s_texp_on = !e ? 1 : *e == '0' ? 0 : *e == '2' ? 2 : 1; }
    const int texp_memo = dyn_tex && s_texp_on && !s_tm_t3d && s_texp_have == s_texp_serial + 1u;
    if (texp_memo && s_texp_on == 1) {
        memcpy(g.fp_cb + (nslots + 1u) * 16u, s_texp_blk, sizeof s_texp_blk);
        s_texp_hits++;
    } else if (dyn_tex) {   /* fp_texp[16]: coordinate scale, gamma channel bits, biased */
        float* tp = (float*)(g.fp_cb + (nslots + 1u) * 16u);
        /* The 2x pass at its sample grid (eng_aa_grid): SV_POSITION.x counts
         * samples, two a pixel, and alpha[1] above is the rows' factor. A
         * Crack in Time's material programs read the sun-shadow mask and the
         * depth copy (960x704) at WPOS; those reads are plain texture
         * coordinates (rsx_fp_wpos_tex_scan), so the unit's own scale takes
         * the columns' factor and the program text stays as shipped. A
         * program that does more with WPOS has the factor in its text
         * instead (eng_pipeline_get) and nothing here. */
        const u32 wpos_x = asx > asy ? s_last_pipe_wpos_x : 0u;
        const float wpos_k = (float)asy / (float)asx;
        for (u32 u = 0; u < 16u; u++, tp += 4) {
            const int un = ((s_tm_unnorm >> u) & 1u) && !((s_tm_cube >> u) & 1u) &&
                           s_tm_dim[u][0] && s_tm_dim[u][1];
            const int cube = (s_tm_cube >> u) & 1u;
            tp[0] = (un ? 1.0f / (float)s_tm_dim[u][0] : 1.0f) * (cube ? 1.0f : s_tex_sub[u][0]);
            tp[1] = (un ? 1.0f / (float)s_tm_dim[u][1] : 1.0f) * (cube ? 1.0f : s_tex_sub[u][1]);
            if ((wpos_x >> (2u * u)) & 1u) tp[0] *= wpos_k;
            if ((wpos_x >> (2u * u)) & 2u) tp[1] *= wpos_k;
            u32 gam = (u32)((s_tm_gamma >> (u * 4u)) & 0xFu);
            /* A BIASED (x2-1, signed data) read of a target the last draw
             * packed as sRGB reads it back linear. A Crack in Time leaves the
             * sRGB write on for its normals pass (its frame ends with it set),
             * yet its sun-shadow projections read those normals biased and
             * without gamma: on the console they are linear, and packed here
             * the floor's N.L came out ~0 -- a dark square under every
             * character. A signed read of gamma-packed bytes means nothing,
             * so this cannot change a pass that reads colour. */
            if (((s_tm_biased >> u) & 1u) && ((s_tex_srgb_src >> u) & 1u)) gam |= 7u;
            tp[2] = s_tex_reint[u] ? (float)s_tex_reint[u] : (float)gam;
            /* .w: bit 0 BIASED (x2-1), bits 1-4 the signed channels (R, G, B, A),
             * bit 5 those channels' bytes are stored offset binary; for a 3D
             * unit (rsx_tex3d) bits 6-17 the depth, 18 r unnormalised, 19-22
             * r's wrap mode, 23 t repeats. All under 2^24: exact in a float. */
            u32 w3 = 0;
            if ((s_tm_t3d >> u) & 1u) {
                rsx_dsp_texture t3; rsx_dsp_get_texture(&g.rsx, u, &t3);
                if (eng_tex3d_ok(&t3))
                    w3 = (t3.depth << 6) | ((t3.format & RSX_TEX_FMT_UNNORM) ? 1u << 18 : 0u) |
                         (((t3.wrap >> 16) & 0xFu) << 19) | (((t3.wrap >> 8) & 0xFu) == 1u ? 1u << 23 : 0u);
            }
            tp[3] = (float)(((s_tm_biased >> u) & 1u) | ((u32)((s_tm_signed >> (u * 4u)) & 0xFu) << 1) |
                            (((s_tex_sstore >> u) & 1u) << 5) | w3);
        }
        const u8* const blk = g.fp_cb + (nslots + 1u) * 16u;
        if (texp_memo && memcmp(blk, s_texp_blk, sizeof s_texp_blk)) {   /* verify (=2) */
            if (s_texp_bad++ < 8)
                fprintf(stderr, "[rsx engine] fp_texp memo MISMATCH frame %u (serial %u)%c", g.frames, s_texp_serial, 10);
        }
        if (s_texp_on && !s_tm_t3d) { memcpy(s_texp_blk, blk, sizeof s_texp_blk); s_texp_have = s_texp_serial + 1u; }
        else s_texp_have = 0;
    }

    pd_note(targets, n_targets, zslot, &rs, pipeline, tex_mask);

    CSTAGE(2);
    u64 _bt = _ct;
    /* The depth attachment is cleared the first time it is bound, so a title
     * that never clears its shadow zeta still tests against something. */
    const u32 depth_handle = (zslot != ENG_INVALID) ? g.zdepths[zslot].handle : 0;
    if (zslot != ENG_INVALID && !g.zdepths[zslot].cleared) {
        g.be->clear_depth_stencil(g.be->user, depth_handle,
                                  RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL,
                                  1.0f, 0);
        g.zdepths[zslot].cleared = 1;
        g.zdepths[zslot].had_write = 0;
    }

    /* A colour pass that tests against a depth buffer the backend draws at a
     * shadow map's scale sends it back to the scene's (vk_eng_depth_demote):
     * which. */
    if (rs.color_mask && (rs.depth_test || rs.stencil_enable) && zslot != ENG_INVALID &&
        rsx_depth_target_scale(g.zdepths[zslot].w, g.zdepths[zslot].h) != g_rsx_res_scale) {
        static u32 logs;
        if (logs++ < 8)
            fprintf(stderr, "[rsx engine] colour pass over shadow-size depth %u:0x%08X %ux%u: colour 0x%08X %ux%u mask %08X, frame %u%c",
                    g.zdepths[zslot].location, g.zdepths[zslot].offset, g.zdepths[zslot].w, g.zdepths[zslot].h,
                    g.surfaces[targets[0]].offset, g.surfaces[targets[0]].w, g.surfaces[targets[0]].h, rs.color_mask, g.frames, 10);
    }
    u32 handles[RSX_BE_MAX_COLOR_TARGETS];
    for (u32 i = 0; i < n_targets; i++) { handles[i] = g.surfaces[targets[i]].handle;
                                          if (rs.color_mask) g.surfaces[targets[i]].srgb_written = (u8)s_srgb_draw; }
    g.be->bind_targets(g.be->user, handles, n_targets, depth_handle);
    g.be->bind_pipeline(g.be->user, pipeline);
    BSUB(0);
    /* The 7.5 KB block only when it changed: the backend keeps what it was
     * last given, and binding it unchanged copied it twice per draw. */
    if (s_vp_cb_changed || s_vp_cb_bound != g.vp_cb) {
        if (s_vp_cb_bound != g.vp_cb) { s_vp_dlo = 0; s_vp_dhi = ENG_VP_CB_BYTES; }
        if (g.be->bind_vs_constants_delta && s_vp_dlo < s_vp_dhi)
            g.be->bind_vs_constants_delta(g.be->user, g.vp_cb, ENG_VP_CB_BYTES, s_vp_dlo,
                                          s_vp_dhi > ENG_VP_CB_BYTES ? ENG_VP_CB_BYTES : s_vp_dhi);
        else
            g.be->bind_vs_constants(g.be->user, g.vp_cb, ENG_VP_CB_BYTES);
        s_vp_cb_changed = 0; s_vp_cb_bound = g.vp_cb;
        s_vp_dlo = 0; s_vp_dhi = 0;
    }
    BSUB(1);
    /* The backend keeps the block it was last given: an identical one (the
     * common case -- the same material draw after draw) is not sent again
     * through the worker's queue. */
    if (fp_bytes != s_ps_last_n || memcmp(s_ps_last, g.fp_cb, fp_bytes) != 0) {
        g.be->bind_ps_constants(g.be->user, g.fp_cb, fp_bytes);
        if (s_ps_last_cap < fp_bytes) { u8* n = (u8*)realloc(s_ps_last, fp_bytes); if (n) { s_ps_last = n; s_ps_last_cap = fp_bytes; } }
        if (s_ps_last_cap >= fp_bytes) { memcpy(s_ps_last, g.fp_cb, fp_bytes); s_ps_last_n = fp_bytes; }
        else s_ps_last_n = 0;
    }
    BSUB(2);
    g.be->bind_textures(g.be->user, textures, samplers, tex_mask);
    g.be->bind_vertex_textures(g.be->user, vtextures, vsamplers, vtex_mask);
    BSUB(3);
    g.be->set_viewport(g.be->user, 0.0f, 0.0f, W * (float)asx, H * (float)asy);

    {
        u32 sx = 0, sy = 0;
        u32 sw = g.surfaces[target].w, sh = g.surfaces[target].h;
        const u32 h = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL);
        const u32 v = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        const u32 gx = (h & 0xFFFFu) * asx, gw = (h >> 16) * asx;   /* in samples (eng_aa_grid) */
        const u32 gy = (v & 0xFFFFu) * asy, gh = (v >> 16) * asy;
        if (gw > 0 && gh > 0) {
            u32 right = sx + sw, bottom = sy + sh;
            if (gx > sx) sx = gx;
            if (gy > sy) sy = gy;
            if (gx + gw < right)  right = gx + gw;
            if (gy + gh < bottom) bottom = gy + gh;
            sw = right > sx ? right - sx : 0;
            sh = bottom > sy ? bottom - sy : 0;
        }
        g.be->set_scissor(g.be->user, sx, sy, sw, sh);
    }
    /* Dynamic, and deliberately outside the pipeline key. */
    g.be->set_stencil_ref(g.be->user,
                          rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);
    /* The bounds too: a deferred renderer moves them between its light and
     * sky passes without changing anything else. Raw floats, as written. */
    if (g.be->set_depth_bounds) {
        const u32 lo = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MIN);
        const u32 hi = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MAX);
        float fmin, fmax;
        memcpy(&fmin, &lo, sizeof fmin);
        memcpy(&fmax, &hi, sizeof fmax);
        g.be->set_depth_bounds(g.be->user, fmin, fmax);
    }

    /* The depth bias the game puts on its shadow-map and decal passes.
     * Without it every shadow caster self-shadowed: stripes over lit ground. */
    if (g.be->set_depth_bias) g.be->set_depth_bias(g.be->user, s_dbias_host ? rs.poly_bias : 0.0f, rs.poly_scale);
    /* SET_BLEND_COLOR, for CONSTANT_COLOR / CONSTANT_ALPHA factors. A Crack in
     * Time's normal pass writes a material flag into the G-buffer's alpha this
     * way, and its shadow mask pass picks by that flag: world geometry gets
     * max(1 - 2 N.L, shadow), seamless at any angle, characters min(2 N.L,
     * shadow). With the factors read as ONE every pixel counted as a character:
     * wherever N.L < 0.5 (moons, slopes, walls, stairs) each caster's volume and
     * screen tiles showed as a dark box. */
    if (g.be->set_blend_color && rs.blend_enable &&
        (((rs.sf_rgb | rs.df_rgb | rs.sf_a | rs.df_a) & 0x8000u) != 0u)) {
        const u32 bc = rsx_dsp_reg(&g.rsx, M_BLEND_COLOR);
        const float rgba[4] = { (float)((bc >> 16) & 0xFFu) / 255.0f, (float)((bc >> 8) & 0xFFu) / 255.0f,
                                (float)(bc & 0xFFu) / 255.0f, (float)(bc >> 24) / 255.0f };
        g.be->set_blend_color(g.be->user, rgba);
        { static u32 seen[24][3]; static u32 n_seen;   /* each use once, for the logs */
          const u32 fa = (rs.sf_rgb << 16) | rs.df_rgb, fb = (rs.sf_a << 16) | rs.df_a;
          u32 k = 0;
          while (k < n_seen && (seen[k][0] != fa || seen[k][1] != fb || seen[k][2] != bc)) k++;
          if (k == n_seen && n_seen < 24u) {
              seen[n_seen][0] = fa; seen[n_seen][1] = fb; seen[n_seen][2] = bc; n_seen++;
              fprintf(stderr, "[rsx engine] blend constant %08X: colour factors %04X,%04X alpha %04X,%04X, target 0x%08X%s%c",
                      bc, rs.sf_rgb, rs.df_rgb, rs.sf_a, rs.df_a, g.surfaces[target].offset, rs.rt_fp16 ? " (FP16)" : "", 10);
          } }
    }
    BSUB(4);
    CSTAGE(3);

    STAGE(4);
    g.surfaces[target].draws_since_present++;
    g.surfaces[target].last_clip = (sf.clip_w << 16) | sf.clip_h;
    eng_set_half_rate(aag == (2u | 2u << 8));   /* the 4x (2x2) particle surfaces only, not the 2x MSAA scene */
    if (geo.raw) g.be->set_raw_offsets(g.be->user, geo.raw_off, layout.count);
    if (geo.vb)
        g.be->draw_cached_vi(g.be->user, topology, geo.gpu, geo.n_upload, eng_vs(&layout), geo.indices, n_draw, geo.vofs);
    else if (geo.gpu && g.be->draw_cached)
        g.be->draw_cached(g.be->user, topology, geo.gpu, geo.n_upload, eng_vs(&layout), indexed ? n_draw : 0);
    else
        g.be->draw(g.be->user, topology, geo.verts, geo.n_upload, eng_vs(&layout),
                   geo.indices, indexed ? n_draw : 0);
    STAGE(5);
    s_hf.draws++; s_hf.sink_cyc += eng_hf_draw_tsc() - hf0_;
    if (__builtin_expect(eng_draw_diag(), 0)) {   /* the per-draw diagnostics below, all off unless asked for */
    /* RSX_ENG_FRAMELOG_GATE=<file>: when that file appears, the next frame's
     * draws are logged -- target, depth buffer, pipeline and every texture
     * unit with where the engine bound it from -- and the file is removed.
     * One frame of a running game, on demand (no restart into the state). */
    { static const char* gate = (const char*)-1; static u32 chk = ~0u, log_frame = ~0u, nd;
      if (gate == (const char*)-1) gate = getenv("RSX_ENG_FRAMELOG_GATE");
      if (gate && chk != g.frames) {
          chk = g.frames;
          FILE* gf = fopen(gate, "rb");
          if (gf) { fclose(gf); remove(gate); log_frame = g.frames + 1u; nd = 0;
                    fprintf(stderr, "[framelog] armed for frame %u%c", log_frame, 10); }
      }
      if (gate && log_frame != ~0u && g.frames >= log_frame && g.frames < log_frame + 2u && nd < 6000u) {
          char line[2000];
          int p = snprintf(line, sizeof line, "[framelog] f%u d%u prim %u n %u tgt %u:%08X %ux%u fmt %d cm %X z %08X pipe %016llx |",
                           g.frames, nd++, (unsigned)prim, n_draw, g.surfaces[target].location, g.surfaces[target].offset,
                           g.surfaces[target].w, g.surfaces[target].h, (int)g.surfaces[target].fmt, (unsigned)rs.color_mask,
                           zslot != ENG_INVALID ? g.zdepths[zslot].offset : 0u, (unsigned long long)s_last_pipe_key);
          for (u32 u = 0; u < RSX_BE_MAX_TEXTURES && p < (int)sizeof line - 160; u++) {
              if (!(tex_mask & (1u << u))) continue;
              rsx_dsp_texture tt; rsx_dsp_get_texture(&g.rsx, u, &tt);
              p += snprintf(line + p, sizeof line - (size_t)p, " t%u %u:%08X %ux%u f%02X L%u p%u r%04X w%08X b%08X<%s", u, tt.location, tt.offset,
                            tt.width, tt.height, tt.format, tt.mipmaps, tt.pitch, tt.remap & 0xFFFFu, tt.wrap, tt.border_color,
                            s_tex_src[u] && *s_tex_src[u] ? s_tex_src[u] : "?");
          }
          fprintf(stderr, "%s%c", line, 10);
          /* RSX_ENG_FRAMELOG_DUMP=<dir>: each distinct texture of the logged
           * frame as its raw guest bytes (the whole mip chain), for offline
           * decoding: tex_<loc>_<off>_<w>x<h>_f<fmt>_L<levels>_p<pitch>.bin */
          { static const char* dd = (const char*)-1; static u32 seen[512], ns, seen_frame = ~0u;
            if (dd == (const char*)-1) dd = getenv("RSX_ENG_FRAMELOG_DUMP");
            if (dd) {
                if (seen_frame != log_frame) { seen_frame = log_frame; ns = 0; }
                for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
                    if (!(tex_mask & (1u << u))) continue;
                    rsx_dsp_texture tt; rsx_dsp_get_texture(&g.rsx, u, &tt);
                    const u32 key = tt.offset ^ (tt.location << 31) ^ (tt.format << 24);
                    int dup = 0; for (u32 k = 0; k < ns; k++) if (seen[k] == key) { dup = 1; break; }
                    if (dup || ns >= 512u) continue;
                    seen[ns++] = key;
                    const u32 span = eng_texture_span(tt.format & 0x9Fu, tt.width, tt.height, tt.mipmaps ? tt.mipmaps : 1u, tt.pitch, tt.cubemap);
                    const u8* src = span ? eng_guest_ptr(NULL, tt.location, tt.offset, span) : NULL;
                    if (!src) continue;
                    char path[700];
                    snprintf(path, sizeof path, "%s/f%u_tex_%u_%08X_%ux%u_f%02X_L%u_p%u.bin", dd, log_frame, tt.location, tt.offset,
                             tt.width, tt.height, tt.format, tt.mipmaps, tt.pitch);
                    FILE* tf = fopen(path, "wb");
                    if (tf) { fwrite(src, 1, span, tf); fclose(tf); }
                }
            } }
      } }
    /* RSX_ENG_ZPROBE_W=<width>: after each draw into a target that wide (one
     * frame in 300), the minimum of its depth buffer -- did the draw write? */
    { static long zw = -1; if (zw < 0) { const char* e = getenv("RSX_ENG_ZPROBE_W"); zw = e ? atol(e) : 0; }
      if (zw > 0 && g.surfaces[target].w == (u32)zw && g.frames % 300 == 0 && zslot != ENG_INVALID && g.be->readback) {
          eng_zdepth* z = &g.zdepths[zslot];
          const u32 snap = eng_zdepth_snapshot(zslot);
          const u32 w = z->used_w ? z->used_w : z->w, h = z->used_h ? z->used_h : z->h;
          float* px = snap ? (float*)malloc((size_t)w * h * 4u) : NULL;
          if (px) {
              g.be->readback(g.be->user, snap, 0, 0, w, h, px, w * 4u);
              double mn = 2; u64 far_ = 0; for (u64 i = 0; i < (u64)w * h; i++) { if (px[i] < mn) mn = px[i]; if (px[i] >= 0.999999f) far_++; }
              fprintf(stderr, "[zprobe] frame %u 0x%08X n=%u depth t%u w%u f%X cull %u: min %.5f far %.1f%% (had_write %d)%c", g.frames, z->offset, n_draw,
                      rs.depth_test, rs.depth_write, rs.depth_func, rs.cull_enable, mn, 100.0 * far_ / ((double)w * h), z->had_write, 10);
              free(px);
          } else fprintf(stderr, "[zprobe] frame %u 0x%08X n=%u: no snapshot (had_write %d)%c", g.frames, z->offset, n_draw, z->had_write, 10);
      } }
    /* RSX_ENG_PPM_AT=<hex trigger target>:<hex surface>[,<hex surface>...]:<dir>
     * at the first draw into the trigger target in one frame per
     * RSX_ENG_PPM_EVERY (1200), each surface at those addresses as an image --
     * what a pass sees in the buffers it reads. Trigger FFFFFFFF: any 1280-wide
     * target (the display buffers, drawn once the 3D frame is complete). */
    { static int on = -1; static u32 trig, surfs[8], nsurf, last = ~0u, every = 1200; static char dir[400];
      if (on < 0) { const char* e = getenv("RSX_ENG_PPM_AT"); char list[200] = { 0 };
                    on = e && sscanf(e, "%x:%199[0-9A-Fa-fx,]:%399s", &trig, list, dir) == 3;
                    for (char* p = list; on && *p && nsurf < 8; ) { char* q; surfs[nsurf++] = (u32)strtoul(p, &q, 16); p = *q == ',' ? q + 1 : q; if (q == p && *p) break; }
                    const char* ev = getenv("RSX_ENG_PPM_EVERY"); if (ev && atol(ev) > 0) every = (u32)atol(ev); }
      if (on && (trig == 0xFFFFFFFFu ? g.surfaces[target].w == 1280u : g.surfaces[target].offset == trig) &&
          g.frames % every == 0 && last != g.frames && g.be->readback) {
          last = g.frames;
          for (u32 i = 0; i < g.n_surfaces; i++) {
              int want = 0; for (u32 k = 0; k < nsurf; k++) if (g.surfaces[i].offset == surfs[k]) want = 1;
              const u32 surf = g.surfaces[i].offset;
              if (!want || !g.surfaces[i].handle) continue;
              const u32 w = g.surfaces[i].w, h = g.surfaces[i].h;
              u8* img = (u8*)malloc((size_t)w * h * 4u);
              if (!img) break;
              g.be->readback(g.be->user, g.surfaces[i].handle, 0, 0, w, h, img, w * 4u);
              char path[600]; snprintf(path, sizeof path, "%s/at_%u_%08X_%u.ppm", dir, g.frames, surf, i);
              FILE* f = fopen(path, "wb");
              if (f) { fprintf(f, "P6 %u %u 255%c", w, h, 10);
                       for (size_t k = 0; k < (size_t)w * h; k++) fwrite(img + k * 4u, 1, 3, f);
                       fclose(f); }
              snprintf(path, sizeof path, "%s/at_%u_%08X_%u_alpha.pgm", dir, g.frames, surf, i);
              f = fopen(path, "wb");
              if (f) { fprintf(f, "P5 %u %u 255%c", w, h, 10);
                       for (size_t k = 0; k < (size_t)w * h; k++) fputc(img[k * 4u + 3], f);
                       fclose(f); }
              free(img);
          }
      } }
    /* RSX_ENG_PPM_AT2: a second, independent RSX_ENG_PPM_AT (same syntax, files
     * b_*): two moments of one frame, e.g. a pass's output and the final scene. */
    { static int on = -1; static u32 trig, surfs[8], nsurf, last = ~0u, every = 1200; static char dir[400];
      if (on < 0) { const char* e = getenv("RSX_ENG_PPM_AT2"); char list[200] = { 0 };
                    on = e && sscanf(e, "%x:%199[0-9A-Fa-fx,]:%399s", &trig, list, dir) == 3;
                    for (char* p = list; on && *p && nsurf < 8; ) { char* q; surfs[nsurf++] = (u32)strtoul(p, &q, 16); p = *q == ',' ? q + 1 : q; if (q == p && *p) break; }
                    const char* ev = getenv("RSX_ENG_PPM_EVERY"); if (ev && atol(ev) > 0) every = (u32)atol(ev); }
      if (on && (trig == 0xFFFFFFFFu ? g.surfaces[target].w == 1280u : g.surfaces[target].offset == trig) &&
          g.frames % every == 0 && last != g.frames && g.be->readback) {
          last = g.frames;
          for (u32 i = 0; i < g.n_surfaces; i++) {
              int want = 0; for (u32 k = 0; k < nsurf; k++) if (g.surfaces[i].offset == surfs[k]) want = 1;
              const u32 surf = g.surfaces[i].offset;
              if (!want || !g.surfaces[i].handle) continue;
              const u32 w = g.surfaces[i].w, h = g.surfaces[i].h;
              u8* img = (u8*)malloc((size_t)w * h * 4u);
              if (!img) break;
              g.be->readback(g.be->user, g.surfaces[i].handle, 0, 0, w, h, img, w * 4u);
              char path[600]; snprintf(path, sizeof path, "%s/b_%u_%08X_%u.ppm", dir, g.frames, surf, i);
              FILE* f = fopen(path, "wb");
              if (f) { fprintf(f, "P6 %u %u 255%c", w, h, 10);
                       for (size_t k = 0; k < (size_t)w * h; k++) fwrite(img + k * 4u, 1, 3, f);
                       fclose(f); }
              snprintf(path, sizeof path, "%s/b_%u_%08X_%u_alpha.pgm", dir, g.frames, surf, i);
              f = fopen(path, "wb");
              if (f) { fprintf(f, "P5 %u %u 255%c", w, h, 10);
                       for (size_t k = 0; k < (size_t)w * h; k++) fputc(img[k * 4u + 3], f);
                       fclose(f); }
              free(img);
          }
      } }
    /* RSX_ENG_PROBE=<hex target>:<x>:<y>[:<frame period>]: after every draw
     * into that target in one frame per period, its pixel (x, y) read back. */
    /* Optional :<from>:<to>: only frames in that range (a cutscene that
     * always plays at the same frame after the level loads). */
    { static int on = -1; static u32 pt, px_, py_, per = 600, pfrom = 0, pto = 0xFFFFFFFFu;
      if (on < 0) { const char* e = getenv("RSX_ENG_PROBE");
                    on = e && sscanf(e, "%x:%u:%u:%u:%u:%u", &pt, &px_, &py_, &per, &pfrom, &pto) >= 3; if (!per) per = 600; }
      /* RSX_ENG_PROBE_FILE=<file>: "x y [hex target]" written there while the
       * game runs probes that pixel in the next frames (the file is emptied
       * once read) -- a pixel picked from a screenshot of the same run, when
       * the scene does not repeat between runs. "s x y": a SCREEN pixel
       * (display size), scaled into each target -- the scene renders at
       * 960x704 2x-MSAA (1920x704) and its masks at 960x704, so one x,y is a
       * different place in each. */
      static int pscreen; static u32 psx, psy;
      { static const char* pfile = (const char*)-1; static u32 last_chk = ~0u;
        if (pfile == (const char*)-1) pfile = getenv("RSX_ENG_PROBE_FILE");
        if (pfile && g.frames != last_chk && g.frames % 15u == 0u) {
            last_chk = g.frames;
            FILE* f = fopen(pfile, "rb");
            if (f) {
                u32 x = 0, y = 0, t = 0; char head[8] = { 0 };
                int n = fscanf(f, "%7s", head);
                pscreen = n == 1 && head[0] == 's';
                if (pscreen) n = fscanf(f, "%u %u %x", &x, &y, &t);
                else if (n == 1) n = sscanf(head, "%u", &x) == 1 ? 1 + fscanf(f, "%u %x", &y, &t) : 0;
                fclose(f);
                if (n >= 2) {
                    psx = x; psy = y;
                    px_ = x; py_ = y; pt = n >= 3 ? t : 0u; on = 1; per = 1; pfrom = g.frames + 1u; pto = g.frames + 4u;   /* a few presents: not all carry the scene */
                    f = fopen(pfile, "wb"); if (f) fclose(f);
                    fprintf(stderr, "[probe] file: pixel (%u,%u) target %08X in frames %u-%u%c", x, y, pt, pfrom, pto, 10);
                }
            }
        } }
      if (pscreen && g.width && g.height) {
          px_ = (u32)((u64)psx * g.surfaces[target].w / g.width);
          py_ = (u32)((u64)psy * g.surfaces[target].h / g.height);
      }
      if (on && (pt ? g.surfaces[target].offset == pt : (pscreen ? g.surfaces[target].w >= 480u : g.surfaces[target].w >= 900u)) && g.frames % per == 0 && g.frames >= pfrom && g.frames <= pto && g.be->readback &&
          px_ < g.surfaces[target].w && py_ < g.surfaces[target].h) {
          u8 pv[4] = { 0, 0, 0, 0 };
          g.be->readback(g.be->user, g.surfaces[target].handle, px_, py_, 1, 1, pv, 4);
          fprintf(stderr, "[probe] frame %u prim %u n=%u stencil %u -> (%u,%u) = %u %u %u %u pipe %016llx blend %u %X/%X tgt %08X %ux%u%c", g.frames, (unsigned)prim, n_draw,
                  rs.stencil_enable, px_, py_, pv[0], pv[1], pv[2], pv[3], (unsigned long long)s_last_pipe_key,
                  rs.blend_enable, rs.sf_rgb, rs.df_rgb, g.surfaces[target].offset, g.surfaces[target].w, g.surfaces[target].h, 10);
          /* ... and the bound depth buffer's snapshot and as-colour bytes there. */
          if (zslot != ENG_INVALID) {
              eng_zdepth* z = &g.zdepths[zslot];
              float zf = -1.0f; u8 ac[4] = { 0, 0, 0, 0 };
              /* a fresh snapshot: the kept one is the last pass's copy, not this draw's depth */
              { const u32 snap = eng_zdepth_snapshot(zslot);
                if (snap) g.be->readback(g.be->user, snap, px_, py_, 1, 1, &zf, 4);
                else if (z->snapshot) g.be->readback(g.be->user, z->snapshot, px_, py_, 1, 1, &zf, 4); }
              if (z->as_color) g.be->readback(g.be->user, z->as_color, px_, py_, 1, 1, ac, 4);
              fprintf(stderr, "[probe]   zeta 0x%08X snapshot %.7f (x2^24 %.0f) as-colour RGBA %u %u %u %u -> A,R,G %u%c",
                      z->offset, zf, zf * 16777215.0f, ac[0], ac[1], ac[2], ac[3],
                      ((u32)ac[3] << 16) | ((u32)ac[0] << 8) | ac[1], 10);
          }
          /* RSX_ENG_PROBE_UNITS=1: a 24x48 block around (x, y) too; every draw
           * that changes it prints the block's mean colour, its texture units
           * (address, format, remap, where the engine bound each from) and
           * fc0..fc11 -- what a character's colour is made of, frame by frame. */
          { static int pu = -1; static u8 prev[24 * 48 * 4]; static u32 prev_frame = ~0u;
            if (pu < 0) pu = getenv("RSX_ENG_PROBE_UNITS") ? 1 : 0;
            const u32 bw = 24u, bh = 48u, bx = px_ >= bw / 2u ? px_ - bw / 2u : 0u, by = py_ >= bh / 2u ? py_ - bh / 2u : 0u;
            if (pu && bx + bw <= g.surfaces[target].w && by + bh <= g.surfaces[target].h) {
                u8 cur[24 * 48 * 4];
                if (!g.be->readback(g.be->user, g.surfaces[target].handle, bx, by, bw, bh, cur, bw * 4u)) {
                    u32 changed = 0; u64 sr = 0, sg = 0, sb = 0;
                    for (u32 k = 0; k < bw * bh; k++) {
                        const int d = abs((int)cur[k * 4] - (int)prev[k * 4]) + abs((int)cur[k * 4 + 1] - (int)prev[k * 4 + 1]) +
                                      abs((int)cur[k * 4 + 2] - (int)prev[k * 4 + 2]);
                        changed += d > 24; sr += cur[k * 4]; sg += cur[k * 4 + 1]; sb += cur[k * 4 + 2];
                    }
                    if (prev_frame != g.frames || changed >= 8) {
                        fprintf(stderr, "[probe-units] frame %u pipe %016llx: %u px changed, block mean RGB %llu %llu %llu%c", g.frames,
                                (unsigned long long)s_last_pipe_key, changed, (unsigned long long)(sr / (bw * bh)),
                                (unsigned long long)(sg / (bw * bh)), (unsigned long long)(sb / (bw * bh)), 10);
                        for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
                            if (!(tex_mask & (1u << u))) continue;
                            rsx_dsp_texture tt; rsx_dsp_get_texture(&g.rsx, u, &tt);
                            fprintf(stderr, "[probe-units]   tex%u %u:%08X %ux%ux%u dim %u pitch %u fmt 0x%X remap %04X filter %08X addr %08X <- %s%c", u, tt.location, tt.offset,
                                    tt.width, tt.height, tt.depth, tt.dimension, tt.pitch, tt.format, tt.remap & 0xFFFFu, tt.filter, tt.wrap,
                                    s_tex_src[u] && *s_tex_src[u] ? s_tex_src[u] : "?", 10);
                        }
                        for (u32 c = 0; c < g.fp_constants.count && c < 12; c++) {
                            const float* fc = (const float*)g.fp_constants.values + c * 4u;
                            fprintf(stderr, "[probe-units]   fc%u %g %g %g %g%c", c, fc[0], fc[1], fc[2], fc[3], 10);
                        }
                    }
                    memcpy(prev, cur, sizeof cur); prev_frame = g.frames;
                }
            } }
          /* RSX_ENG_PROBE_RECT=x,y,w,h: that block too, one character per 1x3
           * pixels ('#' dark, '+' mid, '.' light) -- a shape, not a point. */
          { static int rr = -1; static u32 rx, ry, rw, rh;
            if (rr < 0) { const char* e = getenv("RSX_ENG_PROBE_RECT"); rr = e && sscanf(e, "%u,%u,%u,%u", &rx, &ry, &rw, &rh) == 4; }
            if (rr && rx + rw <= g.surfaces[target].w && ry + rh <= g.surfaces[target].h) {
                u8* blk = (u8*)malloc((size_t)rw * rh * 4u);
                if (blk) {
                    g.be->readback(g.be->user, g.surfaces[target].handle, rx, ry, rw, rh, blk, rw * 4u);
                    for (u32 y = 0; y < rh; y += 3) {
                        char line[512]; u32 n = 0;
                        for (u32 x = 0; x < rw && n < sizeof line - 1; x++) {
                            const u8 v = blk[((size_t)y * rw + x) * 4u];
                            line[n++] = v < 64 ? '#' : v < 192 ? '+' : '.';
                        }
                        line[n] = 0;
                        fprintf(stderr, "[probe-rect] %s%c", line, 10);
                    }
                    free(blk);
                } } }
          /* RSX_ENG_PROBE_PPM=<dir>: the whole target as an image after each
           * probed draw (pr_<frame>_<n>.ppm, R G B), to see a buffer's content. */
          { static const char* pd = (const char*)-1; static u32 pf = ~0u, pn = 0;
            if (pd == (const char*)-1) pd = getenv("RSX_ENG_PROBE_PPM");
            static long pmin = -1;
            if (pmin < 0) { const char* e = getenv("RSX_ENG_PROBE_PPM_MIN"); pmin = e ? atol(e) : 0; }
            if (pf != g.frames) { pf = g.frames; pn = 0; }
            if (pd && *pd && (long)(pn++) >= pmin) {
                pn--;
                const u32 w = g.surfaces[target].w, h = g.surfaces[target].h;
                u8* img = (u8*)malloc((size_t)w * h * 4u);
                if (img) {
                    g.be->readback(g.be->user, g.surfaces[target].handle, 0, 0, w, h, img, w * 4u);
                    char path[600]; snprintf(path, sizeof path, "%s/pr_%u_%u.ppm", pd, g.frames, pn++);
                    FILE* f = fopen(path, "wb");
                    if (f) { fprintf(f, "P6 %u %u 255%c", w, h, 10);
                             for (size_t i = 0; i < (size_t)w * h; i++) fwrite(img + i * 4u, 1, 3, f);
                             fclose(f); }
                    free(img);
                } } }
      } }
    }
    /* Counted only when the draw ran the guest's OWN programs, which is what
     * the test hook means: a draw through the built-in pair is a draw, not
     * evidence that the decompile-translate-compile path worked. */
    if (!pipeline_is_fixed) g.guest_draws++;

    if (rs.color_mask) eng_surfaces_wrote(targets, n_targets);
    if (zslot != ENG_INVALID && rs.depth_test && rs.depth_write) {
        if (!g.zdepths[zslot].had_write) g.bind_epoch++;
        g.zdepths[zslot].had_write = 1;
        /* upstream eng_zdepth_wrote, minus its used_w/h (RACiT keeps the pass area) */
        g.zdepths[zslot].depth_serial = ++g.write_serial;
        g.zdepths[zslot].guest_dirty = 1;
        g.zdepths[zslot].zfmt = sf.depth_format;
        g.zdepths[zslot].pitch = sf.zeta_pitch;
        g.zdepths[zslot].last_write = ++g.surf_serial;
        g.zdepths[zslot].ww_epoch = rsx_ww_epoch();
        /* Later readers must see this pass, not a copy taken before it. */
        g.zdepths[zslot].snapshot_valid = 0;
        g.zdepths[zslot].zview_valid = 0;
        g.zdepths[zslot].as_color_valid = 0;
    }
    if (rs.color_mask)
        for (u32 i = 0; i < n_targets; i++) {
            if (!g.surfaces[targets[i]].color_written) {
                g.bind_epoch++;
#if defined(__ANDROID__)
                eng_surface_arm(&g.surfaces[targets[i]]);   /* pitch and layout are bound by now */
#endif
            }
            g.surfaces[targets[i]].color_written = 1;
            g.surfaces[targets[i]].last_write = ++g.surf_serial;
            g.surfaces[targets[i]].ww_epoch = rsx_ww_epoch();
#if defined(__ANDROID__)
            eng_surface_fp(&g.surfaces[targets[i]]);   /* at every draw and clear: see eng_surface_fp */
#endif
        }
    /* Its own write does not outdate the copy it read (eng_snap_reuse). */
    for (u32 k = 0; k < s_n_own_read; k++) {
        eng_surface* sf = &g.surfaces[s_own_read[k]];
        if (sf->own_snap) sf->own_snap_at = sf->last_write;
    }
    s_n_own_read = 0;
}

static void sink_clear(void* user, const rsx_dispatch* r, u32 mask)
{
    (void)user; (void)r;
    if (!g.ready) return;
    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    { static int cl = -1; if (cl < 0) cl = getenv("RSX_ENG_CLEAR_LOG") ? 1 : 0;
      if (cl && s_clearlog_from != ~0u && g.frames >= s_clearlog_from && g.frames < s_clearlog_from + 2u) {
          rsx_dsp_surface sf_; eng_get_surface(&g.rsx, &sf_);
          fprintf(stderr, "[clear] frame %u mask %X colour %08X zs %08X tgt %08X (%u targets, %ux%u) zeta %u:%08X clip %ux%u%c",
                  g.frames, mask, rsx_dsp_clear_color(&g.rsx), rsx_dsp_reg(&g.rsx, M_ZSTENCIL_CLEAR),
                  n_targets ? g.surfaces[targets[0]].offset : 0u, n_targets,
                  n_targets ? g.surfaces[targets[0]].w : 0u, n_targets ? g.surfaces[targets[0]].h : 0u,
                  sf_.zeta_location, sf_.zeta_offset, sf_.clip_w, sf_.clip_h, 10); } }
    if (!n_targets) return;
    if (pd_capturing()) {
        rsx_dsp_surface zs;
        eng_get_surface(&g.rsx, &zs);
        pd_note(targets, n_targets,
                eng_zdepth_get(zs.zeta_location, zs.zeta_offset, zs.clip_w * ENG_AA_X(eng_aa_grid()),
                               zs.clip_h * ENG_AA_Y(eng_aa_grid())),
                NULL, 0, 0);
    }

    rsx_dsp_surface sf;
    eng_get_surface(&g.rsx, &sf);
    if (mask & (RSX_CLEAR_COLOR_R | RSX_CLEAR_COLOR_G |
                RSX_CLEAR_COLOR_B | RSX_CLEAR_COLOR_A)) {
        const u32 c = rsx_dsp_clear_color(&g.rsx);
        const float rgba[4] = {
            (float)((c >> 16) & 0xFF) / 255.0f,
            (float)((c >>  8) & 0xFF) / 255.0f,
            (float)( c        & 0xFF) / 255.0f,
            (float)((c >> 24) & 0xFF) / 255.0f,
        };
        /* Every target the set names, not only A: a deferred pass clears its
         * whole G-buffer in one CLEAR_SURFACE, and B, C and D would otherwise
         * keep whatever the last frame left in them. */
        for (u32 i = 0; i < n_targets; i++) {
            g.be->clear_color(g.be->user, g.surfaces[targets[i]].handle, rgba);
            g.surfaces[targets[i]].last_write = ++g.surf_serial;
            g.surfaces[targets[i]].ww_epoch = rsx_ww_epoch();   /* eng_surface_overwritten */
#if defined(__ANDROID__)
            eng_surface_fp(&g.surfaces[targets[i]]);   /* at every draw and clear: see eng_surface_fp */
#endif
        }
        eng_surfaces_wrote(targets, n_targets);   /* upstream guest-copy bookkeeping */
    }
    if (mask & (RSX_CLEAR_DEPTH | RSX_CLEAR_STENCIL)) {
        const u32 zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset,
                                         sf.clip_w * ENG_AA_X(eng_aa_grid()), sf.clip_h * ENG_AA_Y(eng_aa_grid()));
        if (zslot == ENG_INVALID) return;
        g.zdepths[zslot].bpp = sf.depth_format == 1 ? 2u : 4u;
        u32 flags = 0;
        if (mask & RSX_CLEAR_DEPTH)   flags |= RSX_BE_CLEAR_DEPTH;
        if (mask & RSX_CLEAR_STENCIL) flags |= RSX_BE_CLEAR_STENCIL;
        /* ZSTENCIL_CLEAR_VALUE is Z24S8: depth24 << 8 | stencil8, with the
         * nv40 reset 0xFFFFFF00 seeded by rsx_dispatch_init, so a stream that
         * never writes it still clears to 1.0 / 0. Read so for Z16 too, not
         * as its low 16 bits (RPCS3's clear_z): A Crack in Time clears its
         * 128x128 Z16 shadow maps with 0xFFFFFF00 (logged below), which the
         * low half makes 0.9961 -- and with the shadow compare's reference
         * clamped to 1.0, the ground past each caster's far plane would then
         * compare as shadowed: the solid slab the clamp exists to prevent. */
        const u32 zs = rsx_dsp_reg(&g.rsx, M_ZSTENCIL_CLEAR);
        const float zc = zs ? (float)(zs >> 8) / 16777215.0f : 1.0f;
        { static u32 seen[16], n_seen;
          const u32 key = (zs & 0xFFFFFFF0u) ^ (sf.depth_format & 7u);
          u32 k = 0;
          while (k < n_seen && seen[k] != key) k++;
          if (k == n_seen && n_seen < 16u) { seen[n_seen++] = key;
              fprintf(stderr, "[rsx engine] depth clear: %s zeta %u:0x%08X %ux%u, value 0x%08X -> %.6f%c",
                      sf.depth_format == 1 ? "Z16" : "Z24S8", sf.zeta_location, sf.zeta_offset,
                      sf.clip_w, sf.clip_h, zs, zc, 10); } }
        g.be->clear_depth_stencil(g.be->user, g.zdepths[zslot].handle, flags, zc,
                                  (u8)(zs & 0xFFu));
        g.zdepths[zslot].cleared = 1;
        if (mask & RSX_CLEAR_DEPTH) {
            /* A clear invalidates the older published depth image; the next
             * texture consumer resolves the newly written contents exactly
             * once. And it IS a write: on the RSX it fills the buffer's memory,
             * and a depth read of that address sees the far plane. A Crack in
             * Time sets up a 128x128 shadow map it may draw nothing into --
             * colour twin at the same address, colour writes off -- and its
             * light pass still samples it; counting only depth-writing draws
             * sent that read to the never-written colour twin (zero = nearest),
             * and the light's whole volume came out shadowed: the dark square
             * under Ratchet. */
            if (!g.zdepths[zslot].had_write) g.bind_epoch++;
            g.zdepths[zslot].had_write = 1;
            g.zdepths[zslot].last_write = ++g.surf_serial;
            g.zdepths[zslot].ww_epoch = rsx_ww_epoch();
            g.zdepths[zslot].snapshot_valid = 0;
            g.zdepths[zslot].zview_valid = 0;
            g.zdepths[zslot].as_color_valid = 0;
            g.zdepths[zslot].depth_serial = ++g.write_serial;   /* upstream bookkeeping */
            g.zdepths[zslot].guest_dirty = 1;
            g.zdepths[zslot].zfmt = sf.depth_format;
            g.zdepths[zslot].pitch = sf.zeta_pitch;
        }
    }
}

/* Resolve a flip's buffer id to a REGISTERED surface rather than whatever is
 * currently bound: the live target at that instant is often an offscreen
 * shadow or post-process surface, and copying it presents black despite the
 * scene's draws having executed (rsx_live_draw.c:7557-7570). */
static u32 eng_present_surface(u32 buffer_id)
{
    /* RSX_ENG_PRESENT_OFFSET=<hex>: present (and so frame-dump) the local
     * surface at that offset instead of the display buffer -- to look at an
     * intermediate render target when the final picture is wrong. With
     * several sizes at one offset, RSX_ENG_PRESENT_W=<width> picks one. */
    { static long s_off = -2; static long s_w = 0;
      if (s_off == -2) { const char* e = getenv("RSX_ENG_PRESENT_OFFSET");
                         s_off = e ? (long)strtoul(e, 0, 16) : -1;
                         const char* w = getenv("RSX_ENG_PRESENT_W"); s_w = w ? atol(w) : 0; }
      if (s_off >= 0)
          for (u32 i = 0; i < g.n_surfaces; i++)
              if (g.surfaces[i].handle && g.surfaces[i].offset == (u32)s_off &&
                  (!s_w || g.surfaces[i].w == (u32)s_w))
                  return i; }
    /* RSX_ENG_PRESENT_CYCLE=<frames>: present each surface in turn for that
     * many frames, naming it in the log -- one run then shows which targets
     * hold a picture. Use the frame-dump interval as the period. */
    { static long s_cyc = -1;
      if (s_cyc < 0) { const char* e = getenv("RSX_ENG_PRESENT_CYCLE"); s_cyc = e ? atol(e) : 0; }
      if (s_cyc > 0 && g.n_surfaces) {
          static u32 last = ENG_INVALID;
          u32 i = (u32)((g.frames / (u32)s_cyc) % g.n_surfaces);
          if (g.surfaces[i].handle) {
              if (i != last) { last = i;
                  fprintf(stderr, "[rsx cycle] frame=%u presenting surface %u/%u loc=%u offset=%08X %ux%u\n",
                          g.frames, i, g.n_surfaces, g.surfaces[i].location, g.surfaces[i].offset,
                          g.surfaces[i].w, g.surfaces[i].h); }
              return i;
          }
      } }
    if (buffer_id < 8 && !g.display_buffers[buffer_id].valid) {
        extern int cellGcm_display_buffer_info(u32, u32*, u32*, u32*, u32*);
        u32 off, pitch, w, h;
        if (cellGcm_display_buffer_info(buffer_id, &off, &pitch, &w, &h))
            rsx_draw_engine_set_display_buffer(buffer_id, 0, off, pitch, w, h);
    }
    if (buffer_id < 8 && g.display_buffers[buffer_id].valid) {
        const eng_display_buffer* d = &g.display_buffers[buffer_id];
        { const u32 i = eng_surface_find(d->location, d->offset, d->width, d->height);
          /* RACiT ToD (src/acitr): a target of the registered size loses to one drawn into more
           * recently at the same address. Before its first flip the host presents the bound target
           * to keep the window alive, which made a 1280x720 target at display buffer 1 that the
           * game never draws into; ToD draws its frames 1280x704, so buffer 1 always found the
           * empty exact-size one and every second frame on the Thor was black (0.3.4). */
          if (i != ENG_INVALID) {
              const u32 drawn = eng_surface_find(d->location, d->offset, 0, 0);
              if (drawn != ENG_INVALID && g.surfaces[drawn].last_write > g.surfaces[i].last_write) return drawn;
          }
          if (i != ENG_INVALID) return i; }
        /* Registered but not drawn into yet: show the last frame again rather
         * than whatever intermediate target happens to be bound. */
        if (g.last_present_surface < g.n_surfaces && g.surfaces[g.last_present_surface].handle)
            return g.last_present_surface;
    }
    return eng_current_surface();
}

/* RSX_ENG_WRITEBACK=<max pixels> (experiment): at each present, colour
 * targets of at most that many pixels drawn this frame are read back and
 * written to their guest memory (A8R8G8B8, the bound pitch), for a title that
 * reads a GPU result with the CPU or an SPU. */
static void eng_writeback_small(void)
{
    static long maxpx = -1;
    if (maxpx < 0) { const char* e = getenv("RSX_ENG_WRITEBACK"); maxpx = e ? atol(e) : 0; }
    if (maxpx <= 0 || !g.be->readback) return;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        eng_surface* s = &g.surfaces[i];
        if (!s->handle || s->fmt != RSX_BE_FMT_R8G8B8A8 || !s->color_written) continue;
        if ((u64)s->w * s->h > (u64)maxpx || s->last_write <= s_frame_serial) continue;
        const u32 pitch = s->pitch ? s->pitch : s->w * 4u;
        if (pitch < s->w * 4u) continue;
        u8* dst = (u8*)eng_guest_ptr(NULL, s->location, s->offset, pitch * s->h);
        if (!dst) continue;
        u8* px = (u8*)malloc((size_t)s->w * s->h * 4u);
        if (!px) continue;
        if (g.be->readback(g.be->user, s->handle, 0, 0, s->w, s->h, px, s->w * 4u)) { free(px); continue; }
        rsx_ww_self_begin(dst, pitch * s->h);
        for (u32 y = 0; y < s->h; y++)
            for (u32 x = 0; x < s->w; x++) {
                const u8* q = px + ((size_t)y * s->w + x) * 4u;
                u8* d = dst + (size_t)y * pitch + x * 4u;
                d[0] = q[3]; d[1] = q[0]; d[2] = q[1]; d[3] = q[2];   /* RGBA -> A,R,G,B */
            }
        rsx_ww_self_end(dst, pitch * s->h);
        free(px);
        static int logs;
        if (logs < 12) { logs++; fprintf(stderr, "[rsx engine] writeback %u:0x%08X %ux%u pitch %u%c",
                                         s->location, s->offset, s->w, s->h, pitch, 10); }
    }
}

/* ---------------------------------------------------------------------------
 * Memory budgets (once per frame, from eng_present).
 *
 * The texture cache and the target lists used to evict only when their slot
 * counts filled (4096 / 1024 / 512) with no regard for bytes. A level
 * streams new (address, size, format) identities all the time, so memory
 * climbed until the counts were reached -- +140 MB/min private and +160
 * MB/min GPU at the Zolar start. Each cache now has a byte budget and the
 * texture cache a count budget below its slot count; over it, the least
 * recently used entries no draw of the last second used go first.
 * Textures may go further (anything not used this frame): their bytes are
 * still in guest memory. Targets and depth buffers never do, and below
 * twice their budget only lose-nothing ones go (see the tiers below): a
 * depth buffer has no other copy of its contents. A retired colour target
 * writes its pixels back to guest memory (eng_surface_retire), so a later
 * read of it is not noise.
 *   RSX_ENG_TEX_MB (card/6, 640..2048)  RSX_ENG_TEX_MAX (3584)  RSX_ENG_RT_MB (768)
 *   RSX_ENG_Z_MB (768)    RSX_ENG_MEMLOG=1: the budget line every 120 frames
 * Targets and depth buffers count the GPU's bytes: the backend's images are
 * RACACIT_RES_SCALE times the guest's size each way, and its depth format
 * D32_SFLOAT_S8 takes 8 bytes a pixel. v63 and older counted guest pixels at
 * 4 bytes, so at 2.0x a budget let 8x its size through for depth: an Axiom
 * fight went from 0.9 to 5.2 GB of VRAM with the depth line at "721 MB", and
 * the owner's long v60 session ran out (50 failed image allocations, targets
 * missing in the fight).
 * -------------------------------------------------------------------------*/
float    g_rsx_res_scale = 1.0f;   /* set by the backend: its internal-resolution factor */
unsigned g_rsx_vram_budget_mb = 0; /* set by the backend: the card's video memory budget, 0 = unknown */
unsigned g_rsx_tex_expand = 1;     /* set by the backend: GPU bytes per guest byte of texture, on average */
#if defined(__ANDROID__)
#include <unistd.h>
/* A phone shares its memory with the GPU and says nothing useful about a budget, and the fixed
 * budgets below come from desktop cards: on 4 GB they alone are more than the system can give,
 * and the system kills the game. In GPU bytes, by installed memory. */
static u64 eng_android_budget_mb(int tex)
{
    const long pg = sysconf(_SC_PAGESIZE), n = sysconf(_SC_PHYS_PAGES);
    const u64 ram = pg > 0 && n > 0 ? (u64)pg * (u64)n >> 20 : 0;
    if (!ram || ram > 9000u) return tex ? 640u : 768u;
    if (ram > 7000u) return tex ? 512u : 640u;
    if (ram > 5000u) return tex ? 384u : 448u;
    if (ram > 3500u) return tex ? 256u : 256u;
    return tex ? 160u : 160u;
}
#endif
unsigned g_rsx_depth_bpp = 4;      /* and its depth images' bytes per pixel */
unsigned g_rsx_depth_direct = 0;   /* and whether they can be sampled themselves: rsx_draw_backend.depth_view */
float    g_rsx_shadow_scale = 0.0f;/* set by the backend: its scale for shadow maps, 0 = the scene's */
static u64 eng_scaled(u64 b) { const double s = g_rsx_res_scale; return s == 1.0 ? b : (u64)((double)b * s * s); }

/* The scale a depth target of the guest's w x h is drawn at. A Crack in
 * Time's shadow maps are small power-of-two depth buffers -- 128x128 per
 * character, 256x256 or 512x256 for the sun -- stretched over the ground, and
 * at the scene's scale their texels stay big enough to see as steps however
 * they are filtered: the "boxy shadows". The backend draws those at
 * g_rsx_shadow_scale instead (RACACIT_SHADOW_RES), up to 2048 pixels a side;
 * the scene's depth (1280x720) and the effects pass's (512x352) are not
 * powers of two and keep the scene's scale. Shared with the backend so the
 * budgets below count the bytes it really allocates. */
int rsx_depth_target_is_map(u32 w, u32 h)
{
    return w >= 32u && h >= 32u && w <= 1024u && h <= 1024u && !(w & (w - 1u)) && !(h & (h - 1u));
}
/* The 2048 a side holds at every scene scale: at 4x a 1024x1024 map was 4096x4096,
 * cleared and copied whole however little of it a caster covered. */
float rsx_depth_target_scale(u32 w, u32 h)
{
    const float rs = g_rsx_res_scale;
    if (!rsx_depth_target_is_map(w, h)) return rs;
    const u32 m = w > h ? w : h;
    float s = g_rsx_shadow_scale > rs ? g_rsx_shadow_scale : rs;
    if ((float)m * s > 2048.0f) s = 2048.0f / (float)m;
    return s;
}
static u64 s_frame_serial_hist[64];          /* s_frame_serial at each of the last 64 frames */

static u64 eng_env_mb(const char* name, u64 def)
{
    const char* e = getenv(name);
    const long v = e ? atol(e) : -1;
    return (v > 0 ? (u64)v : def) << 20;
}

static u64 eng_surface_bytes(const eng_surface* s)
{
    if (!s->last_write) return 0;   /* never drawn or cleared: the backend has no image for it */
    const u64 bpp = s->fmt == RSX_BE_FMT_R16G16B16A16F ? 8u : s->fmt == RSX_BE_FMT_R32G32B32A32F ? 16u : 4u;
    /* A target a draw has read while drawing into it also holds a same-size
     * copy (the backend's snapshot, freed with it). Uncounted, a GitHub #4
     * log at 3x had ~5 GB in the caches' books and 14 GB in use when
     * allocations started failing. */
    const u64 b = (u64)s->w * s->h * bpp;
    return eng_scaled(s->own_snap && s->own_snap_of == s->handle ? b * 2u : b);
}

static u64 eng_zdepth_bytes(const eng_zdepth* z)
{
    /* The buffer and its snapshot at the depth target's scale, the colour
     * copies at the scene's. */
    u64 b = (u64)z->w * z->h * (g_rsx_depth_bpp ? g_rsx_depth_bpp : 4u);
    if (z->snapshot) b += (u64)(z->snap_w ? z->snap_w : z->w) * (z->snap_h ? z->snap_h : z->h) * 4u;
    u64 c = 0;
    if (z->as_color) c += (u64)(z->as_color_w ? z->as_color_w : z->w) * (z->as_color_h ? z->as_color_h : z->h) * 4u;
    if (z->as_color_spare) c += (u64)z->spare_w * z->spare_h * 4u;
    const double ds = rsx_depth_target_scale(z->w, z->h);
    return (ds == g_rsx_res_scale ? eng_scaled(b) : (u64)((double)b * ds * ds)) + eng_scaled(c);
}

/* Bytes of guest memory a colour target covers. */
static u32 eng_surface_span(const eng_surface* s)
{
    const u32 bpp = s->fmt == RSX_BE_FMT_R16G16B16A16F ? 8u : s->fmt == RSX_BE_FMT_R32G32B32A32F ? 16u : 4u;
    const u32 pitch = (s->raster == 2 || !s->pitch) ? s->w * bpp : s->pitch;
    return pitch * s->h;
}

/* eng_surface_retire can put its pixels back into guest memory, where a
 * later read decodes them: dropping it loses nothing. */
static int eng_surface_writes_back(const eng_surface* s)
{
    /* Not into main memory without the write watch (eng_surface_retire): there
     * the GPU copy is the only one, and dropping it would lose the pixels. */
    if (!rsx_ww_on() && s->location == 1) return 0;
    if (!g.be->readback || s->fmt != RSX_BE_FMT_R8G8B8A8) return 0;
    if (!(s->rsx_fmt == 4 || s->rsx_fmt == 5 || s->rsx_fmt == 8)) return 0;
    const int swz = s->raster == 2;
    if (swz && ((s->w & (s->w - 1u)) || (s->h & (s->h - 1u)))) return 0;
    const u32 pitch = swz ? s->w * 4u : (s->pitch ? s->pitch : s->w * 4u);
    return pitch >= s->w * 4u && (u64)pitch * s->h <= (64u << 20);
}

/* Another live target or depth buffer has drawn over this one's memory since
 * this one was last drawn: on the PS3 those bytes now hold that drawing (a
 * shadow pool repacked, a buffer reused at another size), so this copy can
 * never be read correctly again and dropping it loses nothing. */
static int eng_superseded(u32 loc, u32 off, u32 span, u64 last_write, const void* self)
{
    for (u32 j = 0; j < g.n_surfaces; j++) {
        const eng_surface* o = &g.surfaces[j];
        if ((const void*)o == self || !o->handle || o->location != loc || o->last_write <= last_write) continue;
        if (o->offset < off + span && off < o->offset + eng_surface_span(o)) return 1;
    }
    for (u32 j = 0; j < g.n_zdepths; j++) {
        const eng_zdepth* o = &g.zdepths[j];
        if ((const void*)o == self || !o->handle || o->location != loc || o->last_write <= last_write) continue;
        if (o->offset < off + span && off < o->offset + o->w * o->h * 4u) return 1;
    }
    return 0;
}

/* The bytes of guest memory a colour target's pixels stand for: a copy target
 * (made by a blit) holds only the rows its blits filled (copy_h, at the
 * game's pitch), not the rest of the size it was grown to. */
static u32 eng_surface_live_span(const eng_surface* s)
{
    u32 span = eng_surface_span(s);
    if (!s->rsx_fmt && s->copy_h) {
        const u32 cspan = (s->pitch ? s->pitch : s->w * 4u) * s->copy_h;
        if (cspan < span) span = cspan;
    }
    return span;
}

/* eng_superseded for a colour target, over the rows it holds. Without the
 * write watch a target that can't be written back has its only copy on the
 * GPU, so another one drawing over part of it isn't enough: only targets or
 * depth buffers drawn since that cover all of it make it worthless. */
static int eng_surface_superseded(const eng_surface* s)
{
    const u32 off = s->offset, span = eng_surface_live_span(s);
    if (rsx_ww_on() || eng_surface_writes_back(s))
        return eng_superseded(s->location, off, span, s->last_write, s);
    /* Covered from off up to `cov`: grow it with every newer range that starts
     * inside the covered part, until nothing more does. */
    u32 cov = off;
    for (int grew = 1; grew && cov < off + span;) {
        grew = 0;
        for (u32 j = 0; j < g.n_surfaces; j++) {
            const eng_surface* o = &g.surfaces[j];
            if (o == s || !o->handle || o->location != s->location || o->last_write <= s->last_write) continue;
            const u32 end = o->offset + eng_surface_live_span(o);
            if (o->offset <= cov && end > cov) { cov = end; grew = 1; }
        }
        for (u32 j = 0; j < g.n_zdepths; j++) {
            const eng_zdepth* o = &g.zdepths[j];
            if (!o->handle || o->location != s->location || o->last_write <= s->last_write) continue;
            const u32 end = o->offset + o->w * o->h * 4u;
            if (o->offset <= cov && end > cov) { cov = end; grew = 1; }
        }
    }
    return cov >= off + span;
}

/* The game has written this target's memory since our last draw into it:
 * an NV0039 copy, a CPU or SPU write over a region it drew into earlier. On
 * the PS3 that memory now holds the new bytes, so a texture read there must
 * decode them, not sample the stale GPU copy. A Crack in Time saves 7.25 MB
 * of VRAM to main memory when the pause menu opens, draws the menu in it and
 * copies the level back afterwards: every level texture whose address a
 * menu target had taken came back as that target's leftover pixels -- the
 * striped "neon" textures that stayed after a Constructo mod pickup. Once
 * per frame per target (a page scan of its span). */
static int eng_surface_overwritten(u32 i)
{
    if (i >= g.n_surfaces) return 0;
    eng_surface* s = &g.surfaces[i];
    /* Any GPU write counts -- a colour clear too (sink_clear stamps ww_epoch):
     * a target the game only cleared is as stale as a drawn one once the
     * game writes its memory. */
    if (!rsx_ww_on() || !s->handle || !s->last_write || !s->ww_epoch) return 0;
    if (s->ww_check_frame == g.frames + 1u) return s->ww_stale;
    s->ww_check_frame = g.frames + 1u;
    u32 span = eng_surface_live_span(s);
    /* A copy target holds only the rows its blits filled (copy_h, at the
     * game's pitch); the rest of the power-of-two size it was grown to is not
     * its memory. Clank's time / teleport effects copy 300-450 px patches of
     * the scene into 0x0205F100, the target grew to 512x512 = 1 MB of address
     * space, the game wrote its own data past the patch, and every read
     * decoded memory instead: a black box over the effect (owner, v54). */
    const u8* p = (const u8*)eng_guest_ptr(NULL, s->location, s->offset, span);
    s->ww_stale = (u8)eng_ww_written_inner(p, span, s->ww_epoch);
    if (s->ww_stale) { static u32 logs; if (logs++ < 16)
        fprintf(stderr, "[rsx engine] target %u:0x%08X %ux%u overwritten by the game since its last draw: reads decode memory%c",
                s->location, s->offset, s->w, s->h, 10); }
    return s->ww_stale;
}

/* The guest bytes a depth buffer's last pass covered (its zeta's pixel size;
 * the pool packs its maps at width x bytes-a-pixel pitch). */
static u32 eng_zdepth_span(const eng_zdepth* z)
{
    const u32 w = z->used_w ? z->used_w : z->w, h = z->used_h ? z->used_h : z->h;
    return w * h * (z->bpp ? z->bpp : 4u);
}

/* Shadow maps the backend draws at their own scale (rsx_depth_target_scale),
 * dropped two frames after another depth buffer was drawn over their bytes.
 * The game's shadow pool repacks every frame -- each caster's map lands at a
 * new address and size -- and the dead sweep below frees the old ones after a
 * second idle: at 4x a second of them is a lot of memory. Breaking one crate
 * in the Great Clock took the depth buffers from 13 to 133 (570 MB); the
 * owner's v96 Valkyrie fleet fight reached 288 (over 1.5 GB), past the
 * budget: 69 ms budget passes and the scene's own depth buffers dropped.
 * On the PS3 a map drawn over is gone, so nothing correct can read one. Their
 * images go to the backend's recycle bin for the next map of their size. */
static u32 eng_zdepth_shadow_sweep(u64 idle_since)
{
    static u8 drop[ENG_MAX_ZDEPTHS];
    u32 ev = 0;
    for (u32 i = 0; i < g.n_zdepths; i++) {
        drop[i] = 0;
        eng_zdepth* z = &g.zdepths[i];
        if (!z->handle || z->last_use > idle_since || !rsx_depth_target_is_map(z->w, z->h)) continue;
        int dead = !z->had_write;
        const u32 a0 = z->offset, a1 = a0 + eng_zdepth_span(z);
        for (u32 j = 0; j < g.n_zdepths && !dead; j++) {
            const eng_zdepth* o = &g.zdepths[j];
            if (j != i && o->handle && o->location == z->location && o->last_write > z->last_write &&
                o->offset < a1 && a0 < o->offset + eng_zdepth_span(o)) dead = 1;
        }
        if (!dead) continue;
        g.be->depth_target_release(g.be->user, z->handle);
        if (z->as_color) g.be->color_target_release(g.be->user, z->as_color);
        if (z->as_color_spare) g.be->color_target_release(g.be->user, z->as_color_spare);
        drop[i] = 1; ev++;
    }
    if (!ev) return 0;
    u32 j = 0;
    for (u32 i = 0; i < g.n_zdepths; i++) if (!drop[i]) { if (j != i) g.zdepths[j] = g.zdepths[i]; j++; }
    memset(&g.zdepths[j], 0, (size_t)(g.n_zdepths - j) * sizeof g.zdepths[0]);
    g.n_zdepths = j;
    g.addr_dirty = 1;
    g.bind_epoch++;
    return ev;
}

typedef struct { u64 key; u32 idx; } eng_lru_ent;
static int eng_lru_cmp(const void* a, const void* b)
{
    const u64 x = ((const eng_lru_ent*)a)->key, y = ((const eng_lru_ent*)b)->key;
    return x < y ? -1 : x > y;
}

/* Set by a backend whose video memory ran out (an image allocation failed
 * even after waiting for the GPU; rsx_vulkan_backend.c). The budgets are
 * fixed sizes, not the card's memory: at a raised internal resolution the
 * targets alone may grow past what it has. The next budget pass then evicts
 * below the budgets, and only what costs nothing to bring back -- textures
 * (decoded again from guest memory) and targets that are stale or written
 * back. */
volatile int g_rsx_vram_pressure;

static void eng_budget_enforce(void)
{
    static u64 tex_budget, rt_budget, z_budget; static u32 tex_max; static int memlog = -1;
    if (memlog < 0) {
        /* Textures: a sixth of the card's video memory, 640 MB to 2 GB (640
         * when unknown -- the old fixed size). Textures are not scaled by the
         * internal resolution, so on a big card they were the cache that ran
         * out: the owner's v93 Great Clock D session filled 640 MB in ~6
         * minutes and evicted 2,122 textures by minute 9, each one decoded
         * and uploaded again when seen next, with ~4 GB of a 7.2 GB card
         * free. RSX_ENG_TEX_MB still sets it outright. */
        { u64 def = 640;
          if (g_rsx_vram_budget_mb) {
              def = g_rsx_vram_budget_mb / 6u;
              if (def < 640) def = 640;
              if (def > 2048) def = 2048;
          }
#if defined(__ANDROID__)
          def = eng_android_budget_mb(1);
#endif
          tex_budget = eng_env_mb("RSX_ENG_TEX_MB", def);
          /* Spans are guest bytes; where blocks are decoded the GPU holds several times that. */
          if (g_rsx_tex_expand > 1u) tex_budget /= g_rsx_tex_expand;
          fprintf(stderr, "[rsx mem] texture budget %llu MB (card budget %u MB)%c",
                  (unsigned long long)(tex_budget >> 20), g_rsx_vram_budget_mb, 10); }
        /* Real bytes since v64 (eng_scaled): a higher internal resolution
         * gets a bigger budget, by the scale (not its square) -- 1.5 GB each
         * at 2.0x, so a fight's targets are not evicted (and written back,
         * a GPU wait each) all the time, and VRAM stays near 4 GB. */
        { const double sc = g_rsx_res_scale > 1.0f ? g_rsx_res_scale : 1.0;
#if defined(__ANDROID__)
          const u64 rz_def = eng_android_budget_mb(0);
#else
          const u64 rz_def = 768;
#endif
          rt_budget = (u64)((double)eng_env_mb("RSX_ENG_RT_MB", rz_def) * sc);
          z_budget = (u64)((double)eng_env_mb("RSX_ENG_Z_MB", rz_def) * sc); }
        { const char* e = getenv("RSX_ENG_TEX_MAX"); const long v = e ? atol(e) : 0;
          tex_max = v > 0 && v <= ENG_MAX_TEXTURES ? (u32)v : ENG_MAX_TEXTURES / 8u * 7u; }
        memlog = getenv("RSX_ENG_MEMLOG") ? 1 : 0;
    }
    /* eng_present has already moved s_frame_serial to this frame's end; the
     * frame began at the previous entry. Comparing against s_frame_serial
     * excluded nothing: an old second pass evicted targets and depth
     * buffers the frame had just drawn with. */
    const u64 frame_start = s_frame_serial_hist[(g.frames - 1u) & 63u];
    s_frame_serial_hist[g.frames & 63u] = s_frame_serial;
    /* A draw of the last ~second used it after this serial. */
    const u64 recent = s_frame_serial_hist[(g.frames - 60u) & 63u];
    static eng_lru_ent lru[ENG_MAX_TEXTURES > ENG_SURFACE_SLOTS ? ENG_MAX_TEXTURES : ENG_SURFACE_SLOTS];
    static unsigned long long n_tex_ev, n_rt_ev, n_z_ev;

    const int pressure = g_rsx_vram_pressure;
    if (pressure) {
        g_rsx_vram_pressure = 0;
        static u32 logs;
        if (logs < 16) { logs++; fprintf(stderr, "[rsx mem] frame %u: video memory ran out: evicting below the budgets%c", g.frames, 10); }
    }

    /* Textures. */
    u64 tex_bytes = 0;
    for (u32 i = 0; i < g.n_textures; i++) if (g.textures[i].handle) tex_bytes += g.textures[i].span;
    if ((tex_bytes > tex_budget || g.n_textures > tex_max || pressure) && g.n_textures) {
        const u64 tgt_b = pressure ? (tex_bytes < tex_budget ? tex_bytes : tex_budget) / 4u * 3u
                                   : tex_budget / 10u * 9u;
        const u32 tgt_n = tex_max / 10u * 9u;
        for (int pass = 0; pass < 2 && (tex_bytes > tgt_b || g.n_textures > tgt_n); pass++) {
            u32 n = 0;
            for (u32 i = 0; i < g.n_textures; i++) {
                const eng_texture* e = &g.textures[i];
                if (e->last_use_frame == g.frames) continue;
                if (pass == 0 && e->last_use_frame + 60u > g.frames) continue;
                lru[n].key = e->last_use_serial; lru[n].idx = i; n++;
            }
            qsort(lru, n, sizeof lru[0], eng_lru_cmp);
            static u8 drop[ENG_MAX_TEXTURES];
            memset(drop, 0, sizeof drop);
            u32 left = g.n_textures, k = 0;
            for (; k < n && (tex_bytes > tgt_b || left > tgt_n); k++) {
                eng_texture* e = &g.textures[lru[k].idx];
                eng_tex_gone(e);
                if (e->handle) { g.be->texture_release(g.be->user, e->handle); tex_bytes -= e->span; }
                drop[lru[k].idx] = 1; left--;
            }
            if (!k) continue;
            u32 j = 0;
            for (u32 i = 0; i < g.n_textures; i++) if (!drop[i]) { if (j != i) g.textures[j] = g.textures[i]; j++; }
            /* The vacated tail still holds copies of entries that moved
             * down; an append must find empty slots there. */
            memset(&g.textures[j], 0, (size_t)(g.n_textures - j) * sizeof g.textures[0]);
            g.n_textures = j;
            n_tex_ev += k;
            eng_tex_index_rebuild();
            g.bind_epoch++;
        }
    }

    /* Colour targets and depth buffers: only what no draw of the last second
     * used, and in tiers. Under the budget's hard limit (twice the budget)
     * only what loses nothing goes: superseded or never drawn, and colour
     * that eng_surface_retire writes back to guest memory. Above it, colour
     * it cannot write back and depth buffers too -- their contents are gone
     * (a static shadow map the game shows again later would come back
     * empty), so each such depth drop is logged. A scan runs at most every
     * 30 frames unless over the hard limit. */
    /* Dead sweep, once a second even under the budgets: the tier-0 ones only
     * (never drawn, or drawn over since), which cost nothing to drop. The
     * shadow-map pool's re-packing leaves hundreds of them: the owner's 9
     * minutes of Great Clock D sat at the 512-buffer cap with ~1.4 GB of
     * depth, most of it dead, until the budget forced a scan. Their images go
     * to the backend's recycle bin for the next target of their size.
     * RSX_ENG_DEAD_SWEEP=0: only over the budgets, as before. */
    static int s_dead_sweep = -1;
    if (s_dead_sweep < 0) { const char* e = getenv("RSX_ENG_DEAD_SWEEP"); s_dead_sweep = !(e && *e == '0'); }
    static u32 s_rt_scan, s_z_scan;
    u64 rt_bytes = 0;
    for (u32 i = 0; i < g.n_surfaces; i++) if (g.surfaces[i].handle) rt_bytes += eng_surface_bytes(&g.surfaces[i]);
    const u64 rt_hard = rt_budget * 2u;
    const int rt_sweep = s_dead_sweep && !pressure && rt_bytes <= rt_budget && g.frames - s_rt_scan >= 60u;
    if ((rt_bytes > rt_budget && (rt_bytes > rt_hard || g.frames - s_rt_scan >= 30u)) || (pressure && rt_bytes) || rt_sweep) {
        s_rt_scan = g.frames;
        const u64 tgt = rt_sweep ? 0u
                      : pressure && rt_bytes / 4u * 3u < rt_budget / 10u * 9u ? rt_bytes / 4u * 3u : rt_budget / 10u * 9u;
        u32 n = 0;
        for (u32 i = 0; i < g.n_surfaces; i++) {
            const eng_surface* s = &g.surfaces[i];
            if (!s->handle || i == g.last_present_surface || s->last_use > recent || s->last_use > frame_start) continue;
            u64 tier;
            if (!s->color_written || eng_surface_superseded(s) ||
                eng_surface_overwritten(i)) tier = 0;
            else if (rt_sweep) continue;
            else if (eng_surface_writes_back(s)) tier = 1;
            else if (rt_bytes > rt_hard) tier = 2;
            else continue;
            lru[n].key = (tier << 60) | (s->last_use & ((1ull << 60) - 1u)); lru[n].idx = i; n++;
        }
        qsort(lru, n, sizeof lru[0], eng_lru_cmp);
        static u8 drop[ENG_SURFACE_SLOTS];
        memset(drop, 0, sizeof drop);
        u32 ev = 0;
        for (u32 k = 0; k < n && rt_bytes > tgt; k++) {
            const u32 i = lru[k].idx;
            /* Tier 0 loses nothing and is not written back (a superseded
             * target's pixels are older than what was drawn over them). */
            if ((lru[k].key >> 60) && eng_surface_retire(i)) continue;   /* pixels not saved: keep it */
            rt_bytes -= eng_surface_bytes(&g.surfaces[i]);
            g.be->color_target_release(g.be->user, g.surfaces[i].handle);
            drop[i] = 1; ev++;
        }
        if (ev) {
            u32 j = 0, lp = g.last_present_surface;
            for (u32 i = 0; i < g.n_surfaces; i++) if (!drop[i]) {
                if (i == g.last_present_surface) lp = j;
                if (j != i) g.surfaces[j] = g.surfaces[i];
                j++;
            }
            /* eng_surface_get releases the handle of the slot it appends
             * into: left in the vacated tail, a survivor's copy there was
             * released while the survivor still used it, and the freed
             * handle came straight back as a new object (stale-handle blits,
             * VK_ERROR_DEVICE_LOST). */
            memset(&g.surfaces[j], 0, (size_t)(g.n_surfaces - j) * sizeof g.surfaces[0]);
            g.n_surfaces = j; g.last_present_surface = lp;
            n_rt_ev += ev;
            g.addr_dirty = 1;
            g.bind_epoch++;
        }
    }

    if (s_dead_sweep && g_rsx_shadow_scale > g_rsx_res_scale && !(g.frames & 1u))
        n_z_ev += eng_zdepth_shadow_sweep(s_frame_serial_hist[(g.frames - 2u) & 63u]);
    u64 z_bytes = 0;
    for (u32 i = 0; i < g.n_zdepths; i++) if (g.zdepths[i].handle) z_bytes += eng_zdepth_bytes(&g.zdepths[i]);
    const u64 z_hard = z_budget * 2u;
    const int z_sweep = s_dead_sweep && !pressure && z_bytes <= z_budget && g.frames - s_z_scan >= 60u;
    if ((z_bytes > z_budget && (z_bytes > z_hard || g.frames - s_z_scan >= 30u)) || (pressure && z_bytes) || z_sweep) {
        s_z_scan = g.frames;
        const u64 tgt = z_sweep ? 0u
                      : pressure && z_bytes / 4u * 3u < z_budget / 10u * 9u ? z_bytes / 4u * 3u : z_budget / 10u * 9u;
        u32 n = 0;
        for (u32 i = 0; i < g.n_zdepths; i++) {
            const eng_zdepth* z = &g.zdepths[i];
            if (!z->handle || z->last_use > recent || z->last_use > frame_start) continue;
            u64 tier;
            if (!z->had_write || eng_superseded(z->location, z->offset, z->w * z->h * 4u, z->last_write, z)) tier = 0;
            else if (z_sweep) continue;
            else if (z_bytes > z_hard) tier = 1;
            else continue;
            lru[n].key = (tier << 60) | (z->last_use & ((1ull << 60) - 1u)); lru[n].idx = i; n++;
        }
        qsort(lru, n, sizeof lru[0], eng_lru_cmp);
        static u8 drop[ENG_MAX_ZDEPTHS];
        memset(drop, 0, sizeof drop);
        u32 ev = 0;
        for (u32 k = 0; k < n && z_bytes > tgt; k++) {
            eng_zdepth* z = &g.zdepths[lru[k].idx];
            if (lru[k].key >> 60) eng_note_lossy_depth(z, "over the hard limit");
            z_bytes -= eng_zdepth_bytes(z);
            g.be->depth_target_release(g.be->user, z->handle);
            if (z->as_color) g.be->color_target_release(g.be->user, z->as_color);
            if (z->as_color_spare) g.be->color_target_release(g.be->user, z->as_color_spare);
            drop[lru[k].idx] = 1; ev++;
        }
        if (ev) {
            u32 j = 0;
            for (u32 i = 0; i < g.n_zdepths; i++) if (!drop[i]) { if (j != i) g.zdepths[j] = g.zdepths[i]; j++; }
            /* Same for eng_zdepth_get, which also releases the slot's
             * depth-as-colour targets. */
            memset(&g.zdepths[j], 0, (size_t)(g.n_zdepths - j) * sizeof g.zdepths[0]);
            g.n_zdepths = j;
            n_z_ev += ev;
            g.addr_dirty = 1;
            g.bind_epoch++;
        }
    }

    if ((memlog && g.frames % 120u == 0) || g.frames % 3600u == 0)
        fprintf(stderr, "[rsx mem] frame %u: textures %u (%.0f MB / %.0f), targets %u (%.0f MB / %.0f), depth %u (%.0f MB / %.0f); evicted %llu / %llu / %llu; evicted textures decoded again %llu%c",
                g.frames, g.n_textures, tex_bytes / 1048576.0, tex_budget / 1048576.0,
                g.n_surfaces, rt_bytes / 1048576.0, rt_budget / 1048576.0,
                g.n_zdepths, z_bytes / 1048576.0, z_budget / 1048576.0, n_tex_ev, n_rt_ev, n_z_ev,
                s_tex_remade, 10);
}

static void eng_present(u32 buffer_id)
{
    if (!g.ready) return;
    const u32 target = eng_present_surface(buffer_id);
    if (target == ENG_INVALID) return;
    g.surfaces[target].last_use = ++g.surf_serial;   /* RACiT: last_use is a bind serial */
    if (getenv("PS3RECOMP_METAL_FRAME_DUMP") && g.frames % 120 == 0) {
        u32 current = eng_current_surface();
        fprintf(stderr, "[rsx capture] frame=%u buffer=%u selected=%u current=%u draws=%u surfaces=%u\n",
                g.frames, buffer_id, target, current, g.guest_draws, g.n_surfaces);
        for (u32 i = 0; i < g.n_surfaces; ++i)
            fprintf(stderr, "[rsx capture] surface %u loc=%u offset=%08X size=%ux%u handle=%u\n",
                    i, g.surfaces[i].location, g.surfaces[i].offset,
                    g.surfaces[i].w, g.surfaces[i].h, g.surfaces[i].handle);
    }
    pd_present(target);
    /* RSX_ENG_PRESENT_LOG=<n>: the first n presents after level start-ish
     * (present 4000 on): which buffer was flipped and what was shown. */
    { static long n_log = -1; static long seen = 0;
      if (n_log < 0) { const char* e = getenv("RSX_ENG_PRESENT_LOG"); n_log = e ? atol(e) : 0; }
      if (n_log && ++seen > 4000 && seen <= 4000 + n_log)
          fprintf(stderr, "[rsx present] #%ld frame %u buffer %u -> surface %u off %08X: %u draws into it since, last clip %ux%u%c",
                  seen, g.frames, buffer_id, target, g.surfaces[target].offset,
                  g.surfaces[target].draws_since_present, g.surfaces[target].last_clip >> 16,
                  g.surfaces[target].last_clip & 0xFFFFu, 10); }
    g.surfaces[target].draws_since_present = 0;
    g.last_present_surface = target;
    extern unsigned long long ps3_qpc_us(void);
    const unsigned long long pt0 = ps3_qpc_us();
    eng_writeback_small();
    const unsigned long long pt1 = ps3_qpc_us();
    if (pt1 - pt0 >= 20000ull) { static int n; if (n++ < 100)
        fprintf(stderr, "[present-slow] frame %u: small-target writeback %.1f ms%c", g.frames, (pt1 - pt0) / 1e3, 10); }
    g.be->present(g.be->user, g.surfaces[target].handle);
    g.frames++;
    s_frame_serial = g.surf_serial;
    if (g.frames % 120 == 0) eng_stats_report();
    { static int tt = -1;
      if (tt < 0) tt = getenv("RSX_ENG_TRACE_TARGETS") ? 1 : 0;
      if (tt && g.frames % 120 < 2 && s_tt_n) {   /* a flip presents twice; the second has no draws */
          fprintf(stderr, "[rsx targets] frame %u, in first-use order:\n", g.frames);
          for (u32 i = 0; i < s_tt_n; i++) {
              const u32 s = s_tt[i].slot, z = s_tt[i].zslot;
              fprintf(stderr, "[rsx targets]   %5u draws -> %08X %ux%u x%u  depth %08X %ux%u  aa %u\n", s_tt[i].count,
                      g.surfaces[s].offset, g.surfaces[s].w, g.surfaces[s].h, s_tt[i].n,
                      z != ENG_INVALID && z < g.n_zdepths ? g.zdepths[z].offset : 0xFFFFFFFFu,
                      z != ENG_INVALID && z < g.n_zdepths ? g.zdepths[z].w : 0u,
                      z != ENG_INVALID && z < g.n_zdepths ? g.zdepths[z].h : 0u, s_tt[i].aa);
          }
      }
      s_tt_n = 0; }
    /* RACACIT_MSAA, latched between frames (g_racacit_msaa). */
    { const int on = __atomic_load_n(&g_racacit_msaa, __ATOMIC_RELAXED) ? 1 : 0;
      if (on != s_msaa_on) {
          s_msaa_on = on;
          fprintf(stderr, "[msaa] 2x scene anti-aliasing %s from frame %u%c", on ? "on" : "off", g.frames, 10);
          if (!on) eng_msaa_drop_wide();
      } }
    { const unsigned long long bt0 = ps3_qpc_us();
      eng_budget_enforce();
      const unsigned long long bt1 = ps3_qpc_us();
      if (bt1 - bt0 >= 20000ull) { static int n; if (n++ < 100)
          fprintf(stderr, "[present-slow] frame %u: memory budget enforcement %.1f ms%c", g.frames, (bt1 - bt0) / 1e3, 10); } }
    g.last_guest_draws = g.guest_draws;
    g.guest_draws = 0;
}

static void sink_flip(void* user, const rsx_dispatch* r, u32 arg)
{
    (void)user; (void)r;
    g.last_flip_buffer = arg & 7u;
    eng_present(g.last_flip_buffer);
}

/* ---- public API ---------------------------------------------------------- */

void rsx_draw_engine_set_backend(const rsx_draw_backend* backend)
{
    g.be = backend;
}

void rsx_draw_engine_set_default(int on)
{
    g.default_on = on;
}

int rsx_draw_engine_enabled(void)
{
    static int cached = -1;
    static int env_seen = 0;
    static int env_on = 0;
    if (!env_seen) {
        const char* e = getenv("PS3RECOMP_RSX_ENGINE");
        env_seen = 1;
        if (e && *e) env_on = (strcmp(e, "dispatch") == 0) ? 1 : -1;
    }
    /* The environment is authoritative in both directions; without it the
     * backend's own default decides. Cached after the first backend has
     * registered, so the FIFO walker pays one compare. */
    const int on = env_on > 0 ? 1 : (env_on < 0 ? 0 : g.default_on);
    if (!g.be) return 0;
    if (cached < 0) cached = on;
    return cached;
}

int rsx_draw_engine_init(u32 width, u32 height)
{
    if (!g.be) return -1;
    g.width  = width  ? width  : 1280;
    g.height = height ? height : 720;
    { const char* e = getenv("PS3RECOMP_ENG_TEXHASH_FULL");
      s_texhash_full_always = e && *e && strcmp(e, "0") != 0; }
    { const char* e = getenv("PS3RECOMP_ENG_DEPTH_VIA_GUEST");
      s_depth_via_guest = e && *e && strcmp(e, "0") != 0; }
    g.vp_cb = (u8*)calloc(1, ENG_VP_CB_BYTES);
    if (!g.vp_cb) return -1;
    s_vp_cb_changed = 1; s_vp_cb_bound = NULL;   /* a new block may reuse the old address */
    s_vp_dlo = 0; s_vp_dhi = ENG_VP_CB_BYTES;
    if (g.be->init && g.be->init(g.be->user, g.width, g.height) != 0) {
        free(g.vp_cb); g.vp_cb = NULL;
        return -1;
    }
    rsx_dispatch_sink sink;
    memset(&sink, 0, sizeof sink);
    sink.clear            = sink_clear;
    sink.begin            = sink_begin;
    sink.end              = sink_end;
    sink.draw_arrays      = sink_draw_arrays;
    sink.draw_index_array = sink_draw_index;
    sink.inline_array     = sink_inline_array;
    sink.immediate_vertex = sink_immediate_vertex;
    sink.flip             = sink_flip;
    rsx_dispatch_init(&g.rsx, &sink);
    g.rsx.no_seen = 1;   /* (0.2.0.20: nothing reads the engine's seen[] counts) */
    { const char* e = getenv("RACACIT_FP_HINT"); if (!(e && *e == '0')) rsx_dsp_fp_hint = eng_fp_hint; }
    g.ready = 1;
    /* Display buffers the title registered before the backend came up. */
    cellGcm_replay_display_buffers_to_engine();
    fprintf(stderr, "[rsx engine] register-file draw engine up (%ux%u)\n",
            g.width, g.height);
    return 0;
}

void rsx_draw_engine_shutdown(void)
{
    if (!g.be) return;
    if (g.ready && g.be->submit_and_wait)
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_SHUTDOWN);
    for (u32 i = 0; i < g.n_textures; i++)
        if (g.textures[i].handle) g.be->texture_release(g.be->user, g.textures[i].handle);
    for (u32 i = 0; i < g.n_pipelines; i++)
        if (g.pipelines[i].handle) g.be->pipeline_release(g.be->user, g.pipelines[i].handle);
    for (u32 i = 0; i < g.n_surfaces; i++) {
        if (g.surfaces[i].feedback) g.be->texture_release(g.be->user, g.surfaces[i].feedback);
        if (g.surfaces[i].handle) g.be->color_target_release(g.be->user, g.surfaces[i].handle);
    }
    for (u32 i = 0; i < g.n_zdepths; i++) {
        if (g.zdepths[i].conv) g.be->texture_release(g.be->user, g.zdepths[i].conv);
        if (g.zdepths[i].dbz_copy) g.be->texture_release(g.be->user, g.zdepths[i].dbz_copy);
        if (g.zdepths[i].handle) g.be->depth_target_release(g.be->user, g.zdepths[i].handle);
    }
    if (g.ready && g.be->shutdown) g.be->shutdown(g.be->user);

    rsx_draw_engine_set_guest_memory(NULL, NULL);
    free(dc.refs); free(dc.cuts); free(dc.verts); free(dc.immediate); free(dc.arr); free(dc.idx);
    rsx_vertex_remap_destroy(&dc.ref_remap);
    if (s_geom) {
        for (u32 i = 0; i < ENG_GEOM_SETS * ENG_GEOM_WAYS; i++) if (s_geom[i].state == 2) eng_geom_free(&s_geom[i]);
        free(s_geom); s_geom = NULL; s_geom_on = -1;
        free(s_geom_meta); s_geom_meta = NULL;
        s_gprev = s_gpred = 0; s_gk = 0;
        free(s_vb); s_vb = NULL; s_vb_on = -1; s_vb_held = 0;
    }
    memset(&dc, 0, sizeof dc);
    free(g.tex_staging); free(g.vp_cb); free(g.fp_cb); free(g.indices);
    const rsx_draw_backend* be = g.be;
    memset(&g, 0, sizeof g);
    g.be = be;
}

void rsx_draw_engine_method(u32 method, u32 arg)
{
    if (!g.ready) return;
    /* The subchannel is a binding slot, not an engine selector, and a title
     * whose SPU-built command lists bind NV4097 elsewhere would otherwise
     * store its state in the wrong register bank.  Standard NV4097 methods
     * (< 0x2000) strip the subchannel with & 0x1FFC.  Driver methods
     * (0xE9xx, 0xEBxx) encode the subchannel bits as part of the address;
     * preserve them with the wider mask. */
    u32 m = (method >= 0xE000u) ? (method & 0xFFFCu) : (method & 0x1FFCu);
    rsx_dispatch_method(&g.rsx, m, arg);
}

void rsx_draw_engine_methods(u32 method, const u8* be, u32 count, int incrementing)
{
    if (!g.ready) return;
    /* 0.2.0.20: the packet in one call (rsx_dispatch.c: the per-word body inline there,
     * the same register writes as the loop of rsx_dispatch_method calls this was). */
    rsx_dispatch_methods(&g.rsx, method, be, count, incrementing);
}

void rsx_draw_engine_set_display_buffer(u32 buffer_id, u32 location, u32 offset,
                                        u32 pitch, u32 width, u32 height)
{
    if (buffer_id >= 8) return;
    eng_display_buffer* d = &g.display_buffers[buffer_id];
    d->location = location;
    d->offset = offset;
    d->pitch = pitch;
    d->width = width;
    d->height = height;
    d->valid = width && height;
}

void rsx_draw_engine_flush(void)
{
    if (g.ready && g.be->submit_and_wait)
        g.be->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
}

void rsx_draw_engine_present(void)
{
    /* A host that drives the flip itself gets whichever buffer the guest's
     * own last flip named, and display buffer 0 before there has been one:
     * a runner that both consumes 0xE944 and calls here would otherwise
     * re-present a double-buffered title's OTHER scanout. Presenting twice is
     * harmless either way -- the engine never clears the surface, so a second
     * present just blits the same image again. The FIFO walker records the
     * buffer of each flip it decodes in cellGcm's current display buffer id:
     * without it this presented "buffer 0", which A Crack in Time never
     * registers (it uses 1 and 2), so every present fell back to whatever
     * target was bound last -- some frames showed an intermediate buffer. */
    extern u32 cellGcmGetCurrentDisplayBufferId(void);
    const u32 id = cellGcmGetCurrentDisplayBufferId();
    if (id < 8) g.last_flip_buffer = id;
    eng_present(g.last_flip_buffer);
}

/* The colour target whose pixels hold `off` (row pitch `pitch`): a blit may
 * start anywhere inside one. A Crack in Time copies the patch of scene behind
 * each heat-haze particle -- source = scene base + y*pitch + x*4 -- into a
 * small texture. *x, *y receive the position in guest pixels. */
static u32 eng_surface_containing(u32 loc, u32 off, u32 pitch, u32* x, u32* y)
{
    if (!pitch) return ENG_INVALID;
    u32 best = ENG_INVALID;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* s = &g.surfaces[i];
        if (!s->handle || s->location != loc || s->fmt != RSX_BE_FMT_R8G8B8A8 || !s->color_written) continue;
        const u32 sp = s->pitch ? s->pitch : s->w * 4u;
        if (sp != pitch || off < s->offset) continue;
        const u32 d = off - s->offset, yy = d / sp, xx = (d % sp) / 4u;   /* in samples (eng_aa_samples) */
        if (yy >= s->h * eng_smp_y(s) || xx >= s->w * eng_smp_x(s)) continue;
        if (s->copy_h && yy >= s->copy_h) continue;    /* past what was copied into it */
        if (best == ENG_INVALID || s->last_write > g.surfaces[best].last_write) { best = i; *x = xx; *y = yy; }
    }
    return best;
}

/* Rows [y, y+h) x [x, x+w) of the GPU target that holds `off` (row pitch
 * `pitch`), read back into guest memory as A8R8G8B8 when the GPU has drawn
 * there after the guest last wrote it. For a CPU-side transfer out of a
 * target -- A Crack in Time's swizzled pyramid blits (NV3089 into NV309E) --
 * which otherwise copies whatever stale bytes the guest memory held: one
 * cyan-speckled texture shared by every material that samples the pyramid.
 * Returns 1 when it read back, 0 when guest memory is already current or no
 * target holds the address. */
int rsx_draw_engine_sync_region(u32 loc, u32 off, u32 pitch, u32 x, u32 y, u32 w, u32 h)
{
    if (!g.ready || !g.be->readback || !w || !h) return 0;
    u32 ix = 0, iy = 0;
    u32 cs = eng_surface_find(loc, off, 0, 0);
    if (cs != ENG_INVALID && !(g.surfaces[cs].pitch == pitch || (!g.surfaces[cs].pitch && g.surfaces[cs].w * 4u == pitch))) cs = ENG_INVALID;
    if (cs == ENG_INVALID) cs = eng_surface_containing(loc, off, pitch, &ix, &iy);
    if (cs == ENG_INVALID) return 0;
    eng_surface* s = &g.surfaces[cs];
    if (!s->handle || !s->color_written || s->fmt != RSX_BE_FMT_R8G8B8A8) return 0;
    x += ix; y += iy;
    if (eng_smp_x(s) > 1u || eng_smp_y(s) > 1u) return 0;   /* ToD: rows here are pixels, the guest's are samples */
    if (x >= s->w || y >= s->h) return 0;
    if (x + w > s->w) w = s->w - x;
    if (y + h > s->h) h = s->h - y;
    if (s->copy_h) { if (y >= s->copy_h) return 0; if (y + h > s->copy_h) h = s->copy_h - y; }
    /* The game wrote these rows after the GPU did: guest memory is current,
     * and writing the GPU's older pixels over it would destroy its data. */
    if (eng_surface_rows_stale(cs, y, h)) return 0;
    u8* dst = (u8*)eng_guest_ptr(NULL, s->location, s->offset, pitch * s->h);
    if (!dst) return 0;
    /* Already there: nothing drawn since this region was last synced. */
    if (s->synced_serial == s->last_write) return 0;
    u8* px = (u8*)malloc((size_t)w * h * 4u);
    if (!px) return 0;
    if (g.be->readback(g.be->user, s->handle, x, y, w, h, px, w * 4u)) { free(px); return 0; }
    /* Not the game's write: no target on these pages reads as overwritten
     * by it, this one included (rsx_ww_self_begin). */
    rsx_ww_self_begin(dst + (size_t)y * pitch, pitch * h);
    for (u32 r = 0; r < h; r++)
        for (u32 c = 0; c < w; c++) {
            const u8* q = px + ((size_t)r * w + c) * 4u;
            u8* d = dst + (size_t)(y + r) * pitch + (size_t)(x + c) * 4u;
            d[0] = q[3]; d[1] = q[0]; d[2] = q[1]; d[3] = q[2];   /* RGBA -> A,R,G,B */
        }
    rsx_ww_self_end(dst + (size_t)y * pitch, pitch * h);
    free(px);
#if defined(__ANDROID__)
    s->mem_fp_ok = 0; s->mem_fp_frame = 0;   /* these rows are the engine's now: taken again at the next draw */
#endif
    if (x == 0 && y == 0 && w == s->w && h == s->h) s->synced_serial = s->last_write;
    { static unsigned long long n; n++;
      if (n <= 8 || (n & (n - 1)) == 0)
          fprintf(stderr, "[rsx engine] target %u:0x%08X %ux%u read back (%u,%u %ux%u) for a CPU transfer out of it (%llu so far)%c",
                  s->location, s->offset, s->w, s->h, x, y, w, h, n, 10); }
    return 1;
}

/* Every colour target overlapping [off, off+bytes) at `loc` that holds
 * drawing guest memory has not seen, read back into guest memory (A8R8G8B8,
 * linear or swizzled power-of-two): for a CPU copy out of that range
 * (NV0039). Returns how many were synced. */
int rsx_draw_engine_sync_range(u32 loc, u32 off, u32 bytes)
{
    if (!g.ready || !g.be->readback || !bytes) return 0;
    int n = 0, n_newer = 0;
    u32 rb_w = 0, rb_h = 0, nw_w = 0, nw_h = 0;
    /* RSX_ENG_MOVE_LOG=1: what each CPU copy out of VRAM carries -- every
     * target and depth buffer in the range, and whether its pixels reach
     * guest memory first (a copy target, a depth buffer or another format
     * does not: the copy moves stale bytes). */
    { static int ml = -1; if (ml < 0) { const char* e = getenv("RSX_ENG_MOVE_LOG"); ml = e && *e == '1'; }
      static int lines;
      if (ml && lines < 4000) {
          for (u32 i = 0; i < g.n_surfaces; i++) {
              const eng_surface* s = &g.surfaces[i];
              if (!s->handle || s->location != loc) continue;
              const u32 span = eng_surface_span(s);
              if (s->offset >= off + bytes || s->offset + span <= off) continue;
              const char* why = !s->color_written ? "never drawn" : s->fmt != RSX_BE_FMT_R8G8B8A8 ? "NOT SYNCED: format"
                              : !s->rsx_fmt ? "NOT SYNCED: copy target" : s->synced_serial == s->last_write ? "already in memory"
                              : (s->raster == 2 && ((s->w & (s->w - 1u)) || (s->h & (s->h - 1u)))) ? "NOT SYNCED: swizzled NPOT" : "synced";
              fprintf(stderr, "[rsx move] frame %u copy %u:0x%08X+0x%X holds target 0x%08X %ux%u fmt %d rsx_fmt %u raster %u copy_h %u: %s%c",
                      g.frames, loc, off, bytes, s->offset, s->w, s->h, (int)s->fmt, s->rsx_fmt, s->raster, s->copy_h, why, 10); lines++;
          }
          for (u32 j = 0; j < g.n_zdepths; j++) {
              const eng_zdepth* z = &g.zdepths[j];
              if (!z->handle || z->location != loc || z->offset >= off + bytes || z->offset + z->w * z->h * 4u <= off) continue;
              fprintf(stderr, "[rsx move] frame %u copy %u:0x%08X+0x%X holds depth 0x%08X %ux%u%s%c", g.frames, loc, off, bytes,
                      z->offset, z->w, z->h, z->had_write ? ": NOT SYNCED (written on the GPU)" : "", 10); lines++;
          }
      } }
    for (u32 i = 0; i < g.n_surfaces; i++) {
        eng_surface* s = &g.surfaces[i];
        if (!s->handle || !s->color_written || s->location != loc || s->fmt != RSX_BE_FMT_R8G8B8A8) continue;
        if (s->synced_serial == s->last_write || !s->rsx_fmt) continue;
        if (eng_surface_rows_stale(i, 0, s->h)) continue;   /* the game's bytes are newer there */
        const int swz = s->raster == 2;
        if (swz && ((s->w & (s->w - 1u)) || (s->h & (s->h - 1u)))) continue;
        const u32 pitch = swz ? s->w * 4u : (s->pitch ? s->pitch : s->w * 4u);
        const u32 span = pitch * s->h;
        if (s->offset >= off + bytes || s->offset + span <= off || pitch < s->w * 4u) continue;
        u8* dst = (u8*)eng_guest_ptr(NULL, s->location, s->offset, span);
        if (!dst) continue;
#if defined(__ANDROID__)
        /* Other bytes there than when the GPU last took the target up: the newer ones, and
         * the copy is of them (eng_surface_fp). */
        if (s->mem_fp_ok && s->mem_fp_pitch == pitch && eng_fp_rows(dst, s->w, s->h, pitch) != s->mem_fp) {
            s->synced_serial = s->last_write;
            s->mem_fp_ok = 0;
            n_newer++; nw_w = s->w; nw_h = s->h;
            continue;
        }
#endif
        u8* px = (u8*)malloc((size_t)s->w * s->h * 4u);
        if (!px) continue;
        if (g.be->readback(g.be->user, s->handle, 0, 0, s->w, s->h, px, s->w * 4u)) { free(px); continue; }
        rb_w = s->w; rb_h = s->h;
#if defined(__ANDROID__)
        s->mem_fp_ok = 0; s->mem_fp_frame = 0;   /* its memory is the engine's pixels now */
#endif
        u32 l2w = 0, l2h = 0;
        while ((1u << l2w) < s->w) l2w++;
        while ((1u << l2h) < s->h) l2h++;
        rsx_ww_self_begin(dst, span);           /* our own write is not the game's */
        for (u32 y = 0; y < s->h; y++)
            for (u32 x = 0; x < s->w; x++) {
                const u8* q = px + ((size_t)y * s->w + x) * 4u;
                u8* d = swz ? dst + (size_t)rsx_swizzle_offset(x, y, l2w, l2h) * 4u : dst + (size_t)y * pitch + x * 4u;
                d[0] = q[3]; d[1] = q[0]; d[2] = q[1]; d[3] = q[2];
            }
        rsx_ww_self_end(dst, span);
        free(px);
        s->synced_serial = s->last_write;
        n++;
    }
    if (n) { static int logs; if (logs < 16) { logs++;
        fprintf(stderr, "[rsx engine] %d target(s) in %u:0x%08X+0x%X read back for a CPU copy out of it (the last %ux%u)%c",
                n, loc, off, bytes, rb_w, rb_h, 10); } }
    if (n_newer) { static unsigned long long all; all += (unsigned long long)n_newer;
        static int logs; if (logs < 16) { logs++;
        fprintf(stderr, "[rsx engine] %d target(s) in %u:0x%08X+0x%X not read back for a CPU copy out of it: their memory holds newer bytes (the last %ux%u; %llu so far)%c",
                n_newer, loc, off, bytes, nw_w, nw_h, all, 10); } }
    return n;
}

/* A guest flip, `frame_us` after the last: RSX_HITCH=<ms> (eng_hitch_ms:
 * 50 by default on Android, off elsewhere) prints what the render thread did
 * in every frame longer than that -- draws (and their time inside the sink
 * when asked for), texture uploads, new pipelines, new targets, depth/colour
 * snapshots, GPU fence waits, read-backs (each waits for the GPU to drain),
 * image-pool blocks made and freed (a 64 MB driver allocation each), and the
 * frame-clock thread's drain and present time (the rest of the frame it
 * waited on the game). */
unsigned long long g_rt_drain_total_us, g_rt_present_total_us;
unsigned long long g_rsx_gpu_wait_us;   /* the backend's waits on the GPU (fences), for [hitch] */
unsigned long long g_rsx_readbacks, g_rsx_readback_us;              /* rsx_vulkan_backend.c vk_eng_readback */
unsigned long long g_rsx_pool_made, g_rsx_pool_freed, g_rsx_pool_us; /* rsx_vulkan_backend.c image pool */
void rsx_draw_engine_frame_mark(unsigned long long frame_us)
{
    const long thr = eng_hitch_ms();
    static unsigned long long drain0, pres0;
    /* TSC cycles per microsecond, from the frames themselves. */
    static double s_cyc_per_us; static u64 s_last_tsc;
    { const u64 now = eng_cycles();
      if (s_last_tsc && frame_us > 1000 && frame_us < 1000000) {
          const double est = (double)(now - s_last_tsc) / (double)frame_us;
          s_cyc_per_us = s_cyc_per_us > 0.0 ? s_cyc_per_us * 0.98 + est * 0.02 : est;
      }
      s_last_tsc = now; }
    const unsigned long long drain = g_rt_drain_total_us - drain0, pres = g_rt_present_total_us - pres0;
    static unsigned long long gw0; const unsigned long long gw0_prev = gw0; gw0 = g_rsx_gpu_wait_us;
    static unsigned long long rb0, rbt0, pm0, pf0, pt0;
    const unsigned long long rb = __atomic_load_n(&g_rsx_readbacks, __ATOMIC_RELAXED), rbt = __atomic_load_n(&g_rsx_readback_us, __ATOMIC_RELAXED),
                             pm = __atomic_load_n(&g_rsx_pool_made, __ATOMIC_RELAXED), pf = __atomic_load_n(&g_rsx_pool_freed, __ATOMIC_RELAXED),
                             pt = __atomic_load_n(&g_rsx_pool_us, __ATOMIC_RELAXED);
    const unsigned long long d_rb = rb - rb0, d_rbt = rbt - rbt0, d_pm = pm - pm0, d_pf = pf - pf0, d_pt = pt - pt0;
    rb0 = rb; rbt0 = rbt; pm0 = pm; pf0 = pf; pt0 = pt;
    drain0 = g_rt_drain_total_us; pres0 = g_rt_present_total_us;
    eng_park_flip();
    if (thr >= 0 && frame_us >= (unsigned long long)thr * 1000ull) {
        if (s_cyc_per_us <= 0.0) s_cyc_per_us = 3000.0;
        static unsigned n;
        if (n++ < 2000) {
            char sink[32];
            if (s_eng_hf_draw > 0) snprintf(sink, sizeof sink, "%.1f ms", s_hf.sink_cyc / s_cyc_per_us / 1e3);
            else snprintf(sink, sizeof sink, "not timed");
            fprintf(stderr, "[hitch] frame %u %.1f ms: %u draws, sink %s, %u tex uploads %.1f ms, %u new pipelines %.1f ms, %u new targets (%u depth) %.1f ms, %u snapshots %.1f ms, GPU waits %.1f ms, %llu read-backs %.1f ms, pool blocks +%llu -%llu %.1f ms | drain %.1f ms, present %.1f ms, idle %.1f ms%c",
                    g.frames, frame_us / 1e3, s_hf.draws, sink, s_hf.tex_ups, s_hf.tex_cyc / s_cyc_per_us / 1e3,
                    s_hf.pipes, s_hf.pipe_cyc / s_cyc_per_us / 1e3, s_hf.surfs, s_hf.zcreates, s_hf.create_cyc / s_cyc_per_us / 1e3,
                    s_hf.snaps, s_hf.snap_cyc / s_cyc_per_us / 1e3, (gw0 - gw0_prev) / 1e3,
                    d_rb, d_rbt / 1e3, d_pm, d_pf, d_pt / 1e3,
                    drain / 1e3, pres / 1e3, frame_us > drain + pres ? (frame_us - drain - pres) / 1e3 : 0.0, 10);
            /* A GPU-bound stall (a hang the driver recovered takes 0.3-0.6 s): the loop draws of the
             * frames before it. */
            if (gw0 - gw0_prev >= 100000ull) {
                int any = 0;
                for (u32 k = 4; k-- > 0; ) {
                    const eng_loop_frame* f = &s_lpf[(g.frames - k) & 3u];
                    if (f->frame != g.frames - k || !f->draws) continue;
                    any = 1;
                    fprintf(stderr, "[vp-loop] hitch frame %u, frame %u: %u loop draws, step >= %g, c[80].y <= %g, .z <= %g, start >= %g, <= %g rounds, %u odd%c",
                            g.frames, f->frame, f->draws, f->min_step, f->max_y, f->max_z, f->min_start, f->max_rounds, f->odd, 10);
                }
                if (!any) fprintf(stderr, "[vp-loop] hitch frame %u: no loop draws in frames %u-%u%c", g.frames, g.frames - 3u, g.frames, 10);
            }
        }
    }
    memset(&s_hf, 0, sizeof s_hf);
}

/* Rows [y, y+h) of target i, as its pitch lays them out in guest memory,
 * written by the game since the GPU last wrote the target: there the guest
 * bytes are the current ones and the GPU copy is stale, so an RSX copy out of
 * those rows has to read guest memory -- as the RSX would, since it has no
 * second copy. A Crack in Time compacts its streamed level textures with
 * NV3089 moves (32-pixel rows, 128-byte pitch) through VRAM that menu and
 * vendor targets drew into earlier; without this a move out of such memory
 * could be done on the GPU from the target's leftover pixels. (Hardening:
 * the striped textures themselves were a lifted vcmpequh., see
 * scripts/fix_vmx_alias.py.) */
static int eng_surface_rows_stale(u32 i, u32 y, u32 h)
{
    if (i >= g.n_surfaces || !rsx_ww_on()) return 0;
    const eng_surface* s = &g.surfaces[i];
    if (!s->handle || !s->ww_epoch || s->raster == 2) return 0;
    const u32 sp = s->pitch ? s->pitch : s->w * 4u;
    if (y >= s->h) return 0;
    if (y + h > s->h || y + h < y) h = s->h - y;
    const u64 len = (u64)sp * h;
    if (!len || len > (64u << 20)) return 0;
    const u8* p = (const u8*)eng_guest_ptr(NULL, s->location, s->offset + y * sp, (u32)len);
    return eng_ww_written_inner(p, (u32)len, s->ww_epoch);
}

int rsx_draw_engine_blit(u32 src_loc, u32 src_off, u32 sx, u32 sy, u32 sw, u32 sh,
                         u32 dst_loc, u32 dst_off, u32 dx, u32 dy, u32 dw, u32 dh)
{
    return rsx_draw_engine_blit_pitched(src_loc, src_off, 0, sx, sy, sw, sh, dst_loc, dst_off, 0, dx, dy, dw, dh);
}

int rsx_draw_engine_blit_pitched(u32 src_loc, u32 src_off, u32 src_pitch, u32 sx, u32 sy, u32 sw, u32 sh,
                                 u32 dst_loc, u32 dst_off, u32 dst_pitch, u32 dx, u32 dy, u32 dw, u32 dh)
{
    if (!g.ready || !g.be->blit) return 0;
    /* A depth buffer copied as 32-bit pixels is a depth copy: the bytes are
     * D24S8 either way. A Crack in Time builds its half-res effects pass's
     * depth buffer like this; without the GPU copy that pass depth-tested
     * against nothing and its result showed as a box around the player. */
    for (u32 i = 0; i < g.n_zdepths; i++) {
        if (!g.zdepths[i].handle || g.zdepths[i].location != src_loc || g.zdepths[i].offset != src_off)
            continue;
        if (eng_zdepth_overwritten(i)) return 0;      /* the game's bytes are there now */
        const u32 zd = eng_zdepth_get(dst_loc, dst_off, dx + dw, dy + dh);
        if (zd == ENG_INVALID || zd == i) return 0;
        const u32 sh_ = g.zdepths[i].handle;          /* eng_zdepth_get may move the table */
        if (!g.be->blit(g.be->user, sh_, sx, sy, sw, sh, g.zdepths[zd].handle, dx, dy, dw, dh))
            return 0;
        g.zdepths[zd].cleared = 1;
        if (!g.zdepths[zd].had_write) g.bind_epoch++;
        g.zdepths[zd].had_write = 1;
        g.zdepths[zd].last_write = ++g.surf_serial;
        { static int n = 0; if (n < 3) { n++; fprintf(stderr, "[rsx engine] GPU depth blit %08X %ux%u -> %08X %ux%u%c", src_off, sw, sh, dst_off, dw, dh, 10); } }
        if (src_pitch && src_pitch == dst_pitch && sw * 4u == src_pitch) {
            static unsigned long long n; n++;
            if (n <= 64 || (n & (n - 1)) == 0)
                fprintf(stderr, "[rsx engine] linear move %u:0x%08X -> 0x%08X (%u rows) done on the GPU from depth 0x%08X %ux%u (ww_epoch %u, now %u, last_write %llu) (%llu so far)%c",
                        src_loc, src_off, dst_off, sh, g.zdepths[i].offset, g.zdepths[i].w, g.zdepths[i].h, g.zdepths[i].ww_epoch, rsx_ww_epoch(),
                        (unsigned long long)g.zdepths[i].last_write, n, 10);
        }
        g.zdepths[zd].snapshot_valid = 0;
        g.zdepths[zd].zview_valid = 0;
        g.zdepths[zd].as_color_valid = 0;
        return 1;
    }
    u32 cs = eng_surface_find(src_loc, src_off, 0, 0);
    /* The same address with another row pitch is another image: a stale
     * target there says nothing about these bytes. */
    if (cs != ENG_INVALID && src_pitch && g.surfaces[cs].pitch && g.surfaces[cs].pitch != src_pitch)
        cs = ENG_INVALID;
    if (cs == ENG_INVALID) {                       /* from inside a target */
        u32 ix = 0, iy = 0;
        cs = eng_surface_containing(src_loc, src_off, src_pitch, &ix, &iy);
        if (cs != ENG_INVALID) {
            const u32 fw = g.surfaces[cs].w * eng_smp_x(&g.surfaces[cs]), fh = g.surfaces[cs].h * eng_smp_y(&g.surfaces[cs]);
            sx += ix; sy += iy;
            if (sx >= fw || sy >= fh) return 0;
            if (sx + sw > fw) sw = fw - sx;
            if (sy + sh > fh) sh = fh - sy;
            src_off = g.surfaces[cs].offset;
            { static int n = 0; if (n < 4) { n++; fprintf(stderr, "[rsx engine] blit source inside target 0x%08X at %u,%u %ux%u%c",
                                                         src_off, sx, sy, sw, sh, 10); } }
        }
    }
    /* ToD: the rectangle counts samples, the host target holds pixels. Its smoke, fire haze and blast distortion
     * copy the patch of the 2x scene behind each puff to a scratch address and sample it there; taken as pixels,
     * every patch came from twice its x: another part of the screen, or past its edge. */
    if (cs != ENG_INVALID && (eng_smp_x(&g.surfaces[cs]) > 1u || eng_smp_y(&g.surfaces[cs]) > 1u)) {
        const u32 kx = eng_smp_x(&g.surfaces[cs]), ky = eng_smp_y(&g.surfaces[cs]);
        const u32 x1 = (sx + sw + kx - 1u) / kx, y1 = (sy + sh + ky - 1u) / ky;
        sx /= kx; sy /= ky; sw = x1 - sx; sh = y1 - sy;
        { static int n = 0; if (n < 4) { n++; fprintf(stderr, "[rsx engine] copy out of 0x%08X, %ux%u samples a pixel: source %u,%u %ux%u pixels%c",
                                                     src_off, kx, ky, sx, sy, sw, sh, 10); } }
    }
    /* A copy target sized up to a power of two claims rows nothing was copied
     * into: those are still only in guest memory. */
    if (cs != ENG_INVALID && g.surfaces[cs].copy_h && sy + sh > g.surfaces[cs].copy_h) {
        static unsigned long long n; n++;
        if (n <= 16 || (n & (n - 1)) == 0)
            fprintf(stderr, "[rsx engine] blit out of copy target %u:0x%08X rows %u+%u, past the %u it holds -- copied from memory (%llu so far)%c",
                    src_loc, g.surfaces[cs].offset, sy, sh, g.surfaces[cs].copy_h, n, 10);
        return 0;
    }
    if (cs != ENG_INVALID && eng_surface_rows_stale(cs, sy, sh)) {
        static unsigned long long n; n++;
        if (n <= 16 || (n & (n - 1)) == 0)
            fprintf(stderr, "[rsx engine] blit out of target %u:0x%08X rows %u+%u: the game has written them since the GPU did -- copied from memory (%llu so far)%c",
                    src_loc, g.surfaces[cs].offset, sy, sh, n, 10);
        return 0;
    }
    u32 cd = eng_surface_find(dst_loc, dst_off, 0, 0);
    /* ToD: its patches go to the address its bloom (320x176) and shadow maps were drawn at earlier in the frame
     * (0x01673E80), in their own size and row pitch. A drawn target there that the copy does not fit, or with
     * another pitch, is another image: the copy was refused ("rectangle outside a target") and the effect drew
     * whatever lay there, after a full GPU wait to copy it through guest memory instead. The copy gets a copy
     * target of its own at the address; a reader finds the newest there (eng_surface_find). */
    if (cs != ENG_INVALID && cd != ENG_INVALID && cd != cs && g.surfaces[cd].rsx_fmt && eng_smp_on() &&
        (dx + dw > g.surfaces[cd].w || dy + dh > g.surfaces[cd].h ||
         (dst_pitch && g.surfaces[cd].pitch && g.surfaces[cd].pitch != dst_pitch))) {
        cd = ENG_INVALID;
        for (u32 i = eng_surf_first(dst_loc, dst_off); i != ENG_INVALID; i = eng_surf_next(i))
            if (i != cs && g.surfaces[i].handle && !g.surfaces[i].rsx_fmt && g.surfaces[i].copy_h &&
                g.surfaces[i].fmt == RSX_BE_FMT_R8G8B8A8 &&
                (cd == ENG_INVALID || g.surfaces[i].last_write > g.surfaces[cd].last_write)) cd = i;
    }
    /* A copy OUT of a target into memory no target covers: A Crack in Time
     * shrinks the scene into a small texture (128x63 at 0x0205F100) that its
     * heat haze over fires and its water refraction sample. Only the GPU has
     * the source's pixels, so the guest-memory copy the caller also makes
     * copies nothing useful -- the haze drew black boxes and the water came
     * out a flat slab. The destination becomes a target, filled on the GPU,
     * and a texture read at that address then finds it. */
    /* A copy target too small for this copy (the haze copies one patch per
     * particle, each its own size, into one address): grown in its own slot.
     * A new identity per size (32x18, 48x24 ... 144x77 at 0x0205F100) filled
     * the target list within minutes of fire and time effects, and the
     * targets it pushed out came back as noise. */
    if (cs != ENG_INVALID && cd != ENG_INVALID && !g.surfaces[cd].rsx_fmt &&
        (dx + dw > g.surfaces[cd].w || dy + dh > g.surfaces[cd].h) &&
        dx + dw <= ENG_MAX_SURFACE_DIM && dy + dh <= ENG_MAX_SURFACE_DIM) {
        eng_surface* c = &g.surfaces[cd];
        u32 nw = c->w > dx + dw ? c->w : dx + dw, nh = c->h > dy + dh ? c->h : dy + dh;
        { u32 p2 = 16u; while (p2 < nw) p2 <<= 1; nw = p2; }
        { u32 p2 = 16u; while (p2 < nh) p2 <<= 1; nh = p2; }
        const u32 hnew = g.be->color_target_create(g.be->user, RSX_BE_FMT_R8G8B8A8, nw, nh, NULL, 0);
        if (!hnew) return 0;
        g.be->color_target_release(g.be->user, c->handle);
        c->handle = hnew; c->w = nw; c->h = nh;
        c->color_written = 0;
        c->copy_h = 0;                                /* the new image holds nothing yet */
        g.bind_epoch++;
        { static int n = 0; if (n < 8) { n++; fprintf(stderr, "[rsx engine] copy target %u:0x%08X grown to %ux%u%c",
                                                     dst_loc, dst_off, nw, nh, 10); } }
    }
    if (cs != ENG_INVALID && cd == ENG_INVALID && g.surfaces[cs].color_written &&
        g.surfaces[cs].fmt == RSX_BE_FMT_R8G8B8A8 && dw && dh &&
        dx + dw <= ENG_MAX_SURFACE_DIM && dy + dh <= ENG_MAX_SURFACE_DIM) {
        const u32 src_handle = g.surfaces[cs].handle;
        u32 tw = dx + dw, th = dy + dh;
        if (dst_pitch >= 4u && dst_pitch / 4u > tw) tw = dst_pitch / 4u;   /* the whole row, as a reader declares it */
        { u32 p2 = 16u; while (p2 < tw) p2 <<= 1; tw = p2; }              /* settles after a size or two */
        { u32 p2 = 16u; while (p2 < th) p2 <<= 1; th = p2; }
        cd = eng_surface_get(dst_loc, dst_off, tw, th, RSX_BE_FMT_R8G8B8A8, dst_pitch, 0x101u);
        if (cd != ENG_INVALID && g.surfaces[cd].handle != src_handle) {
            g.surfaces[cd].pitch = dst_pitch;
            g.surfaces[cd].rsx_fmt = 0;            /* layout unknown: never written back */
            { static int n = 0; if (n < 8) { n++; fprintf(stderr, "[rsx engine] copy target %u:0x%08X %ux%u made for a blit out of 0x%08X%c",
                                                         dst_loc, dst_off, dx + dw, dy + dh, src_off, 10); } }
        }
        if (cd != ENG_INVALID && eng_surface_find(src_loc, src_off, 0, 0) != cs) return 0;   /* the table moved */
    }
    if (cs == ENG_INVALID || cd == ENG_INVALID || cs == cd) return 0;
    /* Readers' cached bindings change only when the target first holds
     * something: one epoch bump per haze particle re-resolved every unit of
     * every later draw. */
    if (!g.surfaces[cd].color_written) g.bind_epoch++;
    g.surfaces[cd].color_written = 1;
    g.surfaces[cd].last_write = ++g.surf_serial;
    g.surfaces[cd].ww_epoch = rsx_ww_epoch();
    { static int n = 0; if (n < 8) { n++; fprintf(stderr, "[rsx engine] GPU colour blit %08X %u,%u %ux%u -> %08X %u,%u %ux%u%c",
                                                  src_off, sx, sy, sw, sh, dst_off, dx, dy, dw, dh, 10); } }
    if (src_pitch && src_pitch == dst_pitch && sw * 4u == src_pitch) {
        static unsigned long long n; n++;
        const eng_surface* c = &g.surfaces[cs];
        if (n <= 64 || (n & (n - 1)) == 0)
            fprintf(stderr, "[rsx engine] linear move %u:0x%08X -> 0x%08X (rows %u+%u) done on the GPU from target 0x%08X %ux%u pitch %u fmt %u copy_h %u (ww_epoch %u, now %u) (%llu so far)%c",
                    src_loc, c->offset + sy * (c->pitch ? c->pitch : c->w * 4u), dst_off, sy, sh, c->offset, c->w, c->h, c->pitch, c->rsx_fmt, c->copy_h,
                    c->ww_epoch, rsx_ww_epoch(), n, 10);
    }
    if (!g.be->blit(g.be->user, g.surfaces[cs].handle, sx, sy, sw, sh,
                    g.surfaces[cd].handle, dx, dy, dw, dh)) return 0;
    if (!g.surfaces[cd].rsx_fmt && dy + dh > g.surfaces[cd].copy_h)
        g.surfaces[cd].copy_h = dy + dh;              /* a copy target: rows it now holds */
    return 1;
}

void rsx_draw_engine_present_buffer(u32 buffer_id)
{
    g.last_flip_buffer = buffer_id & 7u;
    eng_present(g.last_flip_buffer);
}

void rsx_draw_engine_note_flip(u32 buffer_id)
{
    g.last_flip_buffer = buffer_id & 7u;
}

u32 rsx_draw_engine_guest_draws(void)
{
    return g.last_guest_draws;
}

u32 rsx_draw_engine_readback_center(void)
{
    if (!g.ready || !g.be->readback) return 0;
    const u32 slot = g.last_present_surface;
    if (slot >= g.n_surfaces) return 0;
    const eng_surface* s = &g.surfaces[slot];
    if (!s->handle || s->fmt != RSX_BE_FMT_R8G8B8A8 || !s->w || !s->h) return 0;
    u8 px[4] = { 0, 0, 0, 0 };
    g.be->readback(g.be->user, s->handle, s->w / 2u, s->h / 2u, 1, 1, px, 4);
    /* Decoded rows are R,G,B,A; the guest's own clear colour is A8R8G8B8, and
     * a host comparing the two wants them in the same order. */
    return ((u32)px[3] << 24) | ((u32)px[0] << 16) |
           ((u32)px[1] << 8)  |  (u32)px[2];
}
