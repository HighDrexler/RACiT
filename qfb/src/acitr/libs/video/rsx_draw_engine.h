/*
 * ps3recomp - platform-neutral RSX draw engine over the register file
 *
 * The vtable backends in rsx_commands.c are driven by rsx_state, a curated
 * dirty-flag struct that models no primitive restart, no vertex textures and
 * no two-sided stencil, and whose setters fire only at SET_BEGIN_END. The
 * register-file dispatcher in rsx_dispatch.c has all of it already, in
 * portable C, behind the rsx_dispatch_sink interface. This engine implements
 * that sink and drives a backend through the record-oriented interface below,
 * so a title's frame reaches the host API the way the hardware issued it.
 *
 * The engine logic is carried across from libs/video/rsx_live_draw.c, the
 * NV4097 -> D3D12 engine a title has actually shipped on. That file is
 * vendored and is NOT touched: what moves here is the orchestration, and the
 * comments name the reference line numbers so the two can be compared. The
 * mathematics is already shared and already portable -- rsx_vertex_compact.c,
 * rsx_restart_cuts.h, rsx_texture_layout.c, the two decompilers.
 *
 * The split between engine and backend is semantic, at the granularity the
 * engine thinks in, not a 1:1 wrapper over one host API's calls: resources by
 * what they are for, pipelines from the two HLSL strings plus render state
 * plus the vertex layout, and per-draw binding of what a draw names. Resource
 * state tracking, descriptor lifetime and command encoding belong entirely to
 * the backend, which is why nothing here mentions a barrier.
 *
 * Handles are small integers owned by the backend; 0 always means "none".
 */
#ifndef PS3RECOMP_RSX_DRAW_ENGINE_H
#define PS3RECOMP_RSX_DRAW_ENGINE_H

#include "rsx_dispatch.h"
#include "rsx_primitives.h"
#include "rsx_texture_layout.h"
#include "rsx_vertex_compact.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- what the engine hands a backend ------------------------------------ */

/* Surface and texture formats the engine asks for. The texture side is
 * rsx_texfmt's classification, which rsx_texture_decode already produces host
 * rows for, so a backend maps one enum rather than two. */
typedef enum {
    RSX_BE_FMT_NONE = 0,
    RSX_BE_FMT_R8,
    RSX_BE_FMT_R8G8,
    RSX_BE_FMT_R8G8B8A8,      /* decoded colour: always R,G,B,A byte order */
    RSX_BE_FMT_BC1,
    RSX_BE_FMT_BC2,
    RSX_BE_FMT_BC3,
    RSX_BE_FMT_R16,
    RSX_BE_FMT_R16G16,
    RSX_BE_FMT_R16G16F,
    RSX_BE_FMT_R16G16B16A16F, /* SET_SURFACE_FORMAT 0xB, the HDR target    */
    RSX_BE_FMT_R32F,
    RSX_BE_FMT_R32G32B32A32F
} rsx_be_format;

/* One texture unit's sampler, decoded out of SET_TEXTURE_FILTER,
 * SET_TEXTURE_ADDRESS and SET_TEXTURE_CONTROL0 the way rsx_live_draw.c's
 * decode_sampler (1464-1487) reads them. The wrap fields stay as the guest's
 * own 1..8 codes because that is what both backends already translate. */
typedef struct rsx_be_sampler_desc {
    u8  min_linear, mag_linear, mip_linear, mip_present;
    u8  wrap_s, wrap_t, wrap_r;
    /* What the BORDER wrap returns outside 0..1, reduced to the colours
     * every backend can express: SET_TEXTURE_BORDER_COLOR read the way the
     * unit's format reads it (a depth format takes its depth from the low 24
     * bits). 0 transparent black (also the old behaviour), 1 opaque black,
     * 2 opaque white, 3 any other colour, which the backend clamps to the
     * edge texel instead -- nearer than black for the colours seen (a video
     * title's chroma planes border at 0x80, neutral). RACiT: renamed from
     * upstream's `border`, which here is the raw colour below. */
    u8  border_class;
    float min_lod, max_lod;
    u32 border;          /* SET_TEXTURE_BORDER_COLOR, A8R8G8B8 */
} rsx_be_sampler_desc;

/* The NV4097 render state a pipeline is built from: rsx_live_draw.c's
 * render_state_t (1312-1327) with the D3D12 enums left undecoded, since the
 * guest values are the portable form and each backend has its own table.
 * The stencil REFERENCE is deliberately absent -- it is set on the encoder,
 * not baked into the pipeline, and so is not part of the pipeline key. */
typedef struct rsx_be_render_state {
    u32 alpha_test_enable, alpha_func, alpha_ref_raw, alpha_ref_format;
    u32 blend_enable, sf_rgb, df_rgb, sf_a, df_a, eq_rgb, eq_a;
    u32 depth_test, depth_write, depth_func;
    u32 cull_enable, cull_face, front_face;
    u32 color_mask;
    /* Targets 1..3 of an MRT set: COLOR_MASK_MRT (0x0370), one nibble per
     * target at [4i..4i+3] = A,R,G,B, and BLEND_ENABLE_MRT (0x036C), bit i.
     * Target 0 keeps color_mask/blend_enable. Both reset to 0 (RPCS3). */
    u32 color_mask_mrt, blend_mrt;
    u32 rt_fp16;                    /* the target is an FP16 HDR surface */
    u32 stencil_enable, stencil_two_sided;
    u32 depth_bounds_test;          /* SET_DEPTH_BOUNDS_TEST_ENABLE */
    /* 1: clamp the depth to [0, 1] instead of clipping at the near and far
     * planes (SET_ZMIN_MAX_CONTROL 0x1D78: clamp set, or near/far clipping
     * off). A backend without depth clamping draws it clipped. */
    u32 depth_clamp;
    u32 s_func, s_func_mask, s_write_mask, s_fail, s_zfail, s_zpass;
    u32 bs_func, bs_fail, bs_zfail, bs_zpass;
    /* Polygon offset (NV4097 0x0A68 fill enable, 0x0A78 slope factor, 0x0A7C
     * units): only the enable is pipeline identity; the two values reach the
     * backend per draw through set_depth_bias. */
    u32 poly_offset_fill;
    float poly_scale, poly_bias;
} rsx_be_render_state;

/* submit_and_wait reasons, for a backend that wants to log or count them. */
#define RSX_BE_FLUSH_VERTEX_RING     0
#define RSX_BE_FLUSH_GUEST_REFERENCE 1
#define RSX_BE_FLUSH_SHUTDOWN        2

/* clear_depth_stencil flags */
#define RSX_BE_CLEAR_DEPTH   0x1u
#define RSX_BE_CLEAR_STENCIL 0x2u

#define RSX_BE_MAX_TEXTURES        RSX_DSP_NUM_TEXTURES
#define RSX_BE_MAX_VERTEX_TEXTURES RSX_DSP_NUM_VERTEX_TEXTURES
/* Colour targets a draw can name: A alone, or an MRT set of A, B, C and D. */
#define RSX_BE_MAX_COLOR_TARGETS   4

/* How many distinct guest textures the engine keeps before it evicts the
 * least recently used one. Public so the eviction test can be exact about
 * where the boundary is rather than assuming a number. */
#define RSX_DRAW_ENGINE_TEXTURE_CACHE 16384  /* Zolar Forest filled 1024 and churned; Krell Canyon's
                                                * caves filled 4096 (3584 by count) at 80 MB: textures
                                                * still in use were evicted and uploaded again, up to
                                                * 1900 a frame (owner, v66). The byte budget
                                                * (RSX_ENG_TEX_MB) is the limit that matters. */

/* ---- the backend interface ---------------------------------------------- */

typedef struct rsx_draw_backend {
    void* user;

    /* Lifecycle and submission. submit_and_wait is fully synchronous: the
     * engine recycles its staging the moment it returns, which is the same
     * contract as rsx_live_draw.c's ld_flush (1659-1736). */
    int  (*init)(void* user, u32 width, u32 height);
    void (*shutdown)(void* user);
    void (*submit_and_wait)(void* user, u32 reason);

    /* Textures. `remap` is the raw TEXTURE_CONTROL1 crossbar and `rsx_fmt`
     * the SET_TEXTURE_FORMAT byte it is decoded against, because the crossbar
     * is a property of the view rather than of the pixels. Levels arrive one
     * upload each, already decoded to host rows by rsx_texture_decode. */
    u32  (*texture_create)(void* user, rsx_be_format fmt, u32 w, u32 h,
                           u32 mips, u32 faces, u32 remap, u32 rsx_fmt);
    void (*texture_upload)(void* user, u32 texture, u32 face, u32 mip,
                           u32 w, u32 h, const void* src, u32 row_bytes,
                           u32 rows);
    void (*texture_release)(void* user, u32 texture);

    /* Colour targets. `seed` is the guest's own bytes for the surface,
     * decoded to R,G,B,A rows, or NULL when they could not be resolved: a
     * title CPU-initialises its render targets and then samples them before
     * anything draws into them, which is why the D3D12 backend's off_rt_get
     * seeds a new target the same way. */
    u32  (*color_target_create)(void* user, rsx_be_format fmt, u32 w, u32 h,
                                const void* seed, u32 seed_row_bytes);
    void (*color_target_release)(void* user, u32 surface);
    /* Optional. Write R,G,B,A rows into a rectangle of a colour target: pixels
     * the guest put there outside any draw, with a 2D transfer. NULL when the
     * backend cannot, and the engine then leaves the target as it is. */
    void (*color_target_write)(void* user, u32 surface, u32 x, u32 y, u32 w,
                               u32 h, const void* rows, u32 row_bytes);
    /* A texture handle for a colour target a texture unit names, wearing that
     * unit's TEXTURE_CONTROL1 crossbar. An uploaded texture bakes the crossbar
     * in when it is decoded, so only a surface bind needs this; 0 means the
     * backend has no view and the engine binds the target itself. */
    u32  (*surface_view)(void* user, u32 surface, u32 remap, u32 rsx_format);

    /* One depth target per guest zeta address. */
    u32  (*depth_target_create)(void* user, u32 w, u32 h);
    void (*depth_target_release)(void* user, u32 depth);
    /* Resolve a depth target into a sampleable texture and return it; 0 when
     * the backend cannot. The engine only asks after a depth-writing draw. */
    u32  (*depth_snapshot)(void* user, u32 depth, u32 w, u32 h);
    /* Copy a colour target into a sampleable texture and return it; 0 when
     * the backend cannot. For a draw that samples the target it writes. */
    u32  (*color_snapshot)(void* user, u32 color, u32 w, u32 h);
    /* Scaled point-sampled copy between two targets of the same kind (colour
     * to colour of one format, or depth to depth), recorded in stream order:
     * the RSX's NV3089 scaled-image blit when both ends live on the GPU.
     * Returns 0 when the backend cannot. */
    int  (*blit)(void* user, u32 src, u32 sx, u32 sy, u32 sw, u32 sh,
                 u32 dst, u32 dx, u32 dy, u32 dw, u32 dh);

    /* Pipelines, from the decompilers' HLSL plus the state that selects a
     * variant. This is the one call that hides D3DCompile against glslang
     * plus spirv-cross plus -newLibraryWithSource:, and the input layout with
     * it. 0 means the pair could not be built; the engine caches that.
     *
     * `rt_count` is how many colour attachments the pass will have, and every
     * one of them takes target A's blend and colour mask: a zero-initialised
     * secondary attachment writes nothing at all, which would leave a
     * deferred pass with only its first G-buffer plane. It is part of the
     * engine's pipeline key, because a host API matches a pipeline's
     * attachments against the pass it is encoded in. */
    u32  (*pipeline_create)(void* user, const char* vs_hlsl, const char* ps_hlsl,
                            const rsx_be_render_state* rs,
                            const rsx_vertex_layout_plan* layout,
                            u32 vertex_stride, rsx_be_format rt_fmt,
                            u32 rt_count);
    void (*pipeline_release)(void* user, u32 pipeline);

    /* Per-draw binding. The backend owns every ring the D3D12 engine used to
     * own itself, so the engine hands over CPU-side arrays and never mentions
     * a descriptor. */
    /* The colour targets this draw writes, and the depth attachment under
     * them. `count` is 1 for an ordinary draw and up to
     * RSX_BE_MAX_COLOR_TARGETS for an MRT set, whose members are all target
     * A's size and format -- the rule both render paths bind by, and the one
     * a host API enforces on a pass's attachments. */
    void (*bind_targets)(void* user, const u32* surfaces, u32 count, u32 depth);
    void (*bind_pipeline)(void* user, u32 pipeline);
    void (*bind_vs_constants)(void* user, const void* data, u32 bytes);
    void (*bind_ps_constants)(void* user, const void* data, u32 bytes);
    void (*bind_textures)(void* user, const u32* textures,
                          const rsx_be_sampler_desc* samplers, u32 mask);
    void (*bind_vertex_textures)(void* user, const u32* textures,
                                 const rsx_be_sampler_desc* samplers, u32 mask);
    void (*set_viewport)(void* user, float x, float y, float w, float h);
    void (*set_scissor)(void* user, u32 x, u32 y, u32 w, u32 h);
    void (*set_stencil_ref)(void* user, u32 ref);
    /* Optional: the next draws shade once per 2x2 pixels, as a 4x surface does on the RSX. */
    void (*set_half_rate)(void* user, u32 on);
    /* Optional: the depth bounds for the next draw, called before every
     * draw like the stencil reference. The test itself is pipeline state
     * (rsx_be_render_state.depth_bounds_test); a backend that leaves this
     * NULL draws as if the test were off. */
    void (*set_depth_bounds)(void* user, float min, float max);
    /* One draw. `indices` is NULL for a non-indexed one. Everything the
     * hardware has and the host does not -- quads, quad strips, fans,
     * polygons -- has already been expanded into a triangle list by the time
     * it gets here, so the topology is only ever one a host API has. */
    void (*draw)(void* user, rsx_topology topology, const void* vertices,
                 u32 vertex_count, u32 stride, const u32* indices,
                 u32 index_count);

    /* Clears, which are ordered against draws rather than folded into a pass:
     * a title draws the world, clears depth, and draws the weapon over it. */
    void (*clear_color)(void* user, u32 surface, const float rgba[4]);
    void (*clear_depth_stencil)(void* user, u32 depth, u32 flags,
                                float depth_value, u8 stencil);

    /* Present the named surface, and read a rectangle of one back. The rows
     * come back in the format the target was created with, so R,G,B,A for an
     * ordinary colour surface. */
    void (*present)(void* user, u32 surface);
    /* 0 = `out` holds the pixels; nonzero = nothing was written (no such
     * target, region out of range, no memory, device lost) -- callers that
     * copy `out` into guest memory must not. */
    int (*readback)(void* user, u32 surface, u32 x, u32 y, u32 w, u32 h,
                    void* out, u32 out_pitch);

    /* Optional: depth_snapshot into a tex_w x tex_h texture, the w x h
     * rendered area at its origin and the rest at the far plane -- a depth
     * buffer read back at another size than the pass drew it: a swizzled
     * 512x256 shadow map is the top half of the 512x512 texture over it. */
    u32  (*depth_snapshot_sized)(void* user, u32 depth, u32 w, u32 h, u32 tex_w, u32 tex_h);

    /* Optional: geometry the engine has cached, kept on the GPU side so a
     * draw of it copies nothing. geom_upload returns a handle (0 = no room:
     * draw as before). It copies the supplied data before returning, so the
     * caller may reuse those buffers; geom_release frees the backend copy
     * once the GPU is done with it; `stride`: the size of one vertex (0 = not known);
     * draw_cached draws it like draw() with the bound state. */
    u32  (*geom_upload)(void* user, const void* vertices, u32 vbytes, const u32* indices, u32 ibytes, u32 stride);
    void (*geom_release)(void* user, u32 geom);
    void (*draw_cached)(void* user, rsx_topology topology, u32 geom, u32 vertex_count,
                        u32 stride, u32 index_count);

    /* Optional: bind_vs_constants when only bytes [lo, hi) of `data` differ
     * from the block bound last (the same block, the same size). For a
     * backend that copies the block per bind, as a command queue does. */
    void (*bind_vs_constants_delta)(void* user, const void* data, u32 bytes, u32 lo, u32 hi);

    /* Optional: draw_cached of a block that holds vertices only (geom_upload
     * without indices), with this draw's own indices into it; vertex i of the
     * block is index i - vertex_offset (a host draw's base vertex). */
    void (*draw_cached_vi)(void* user, rsx_topology topology, u32 geom, u32 vertex_count,
                           u32 stride, const u32* indices, u32 index_count, int vertex_offset);
    /* Optional: the same with 16-bit indices that already name the block's vertices (no offset). */
    void (*draw_cached_vi16)(void* user, rsx_topology topology, u32 geom, u32 vertex_count,
                             u32 stride, const u16* indices, u32 index_count);
    /* Optional (0.5.7, RACACIT_PIPE_AHEAD): while a draw waits for the driver to compile its pipeline, the
     * backend calls `scan` again and again (its own thread). The scan looks through the commands queued behind
     * that draw, creates the pipelines they create and names every (pipeline, topology) they draw with to
     * pipeline_ahead, so that all of them compile side by side. scan: 1 = call again at once, 0 = nothing more now.
     * pipeline_ahead: 1 = its build was queued, 0 = nothing to do, -1 = no room, ask again later. */
    void (*set_look_ahead)(void* user, int (*scan)(void));
    int  (*pipeline_ahead)(void* user, u32 pipeline, rsx_topology topology, u32 stride);
    /* Optional (0.5.8, RACACIT_DEPTH_DIRECT): the depth target itself as a texture, without a copy: the whole
     * image at its own size, depth in R, G and B, 1 in A. What it shows is the target's content at the draw
     * that samples it. One handle for the target's life, released with it; asked for again after every write
     * (a clear may still be waiting). A draw that has the same target bound as its depth gets a copy instead.
     * g_rsx_depth_direct, set by the backend: 1 = for texel reads (Load), 2 = for filtered reads too. */
    u32  (*depth_view)(void* user, u32 depth);
    /* Optional: geom_upload from another thread than the backend's own (rsx_be_proxy.c's caller
     * writes the block itself, one copy instead of two). 0 = not now: use geom_upload. */
    u32  (*geom_upload_mt)(void* user, const void* vertices, u32 vbytes, const u32* indices, u32 ibytes, u32 stride);

    /* Optional (0.2.0.29, RACACIT_VTX_RAW): where each slot of a raw-layout pipeline
     * (rsx_vertex_layout_plan.raw) starts in the vertex data of the draws that follow,
     * in bytes; slot s is read from its own binding at that offset. */
    void (*set_raw_offsets)(void* user, const u32* offsets, u32 count);

    /* Optional: the polygon offset of the draws that follow (GL glPolygonOffset
     * units and factor), applied when the pipeline has poly_offset_fill. */
    void (*set_depth_bias)(void* user, float units, float factor);

    /* Optional: SET_BLEND_COLOR as RGBA, for the draws that follow whose blend
     * factors use a constant. */
    void (*set_blend_color)(void* user, const float* rgba);

    /* Optional: nonzero when `texture` (a handle texture_create returned) has
     * no image behind it after all -- a backend that creates them later (the
     * proxy's worker thread) hands the handle out first, and the create can
     * still fail (out of video memory). The engine then makes it again. */
    int  (*texture_failed)(void* user, u32 texture);


    /* Optional: read a rectangle of a depth target back as floats in [0, 1],
     * `out_pitch` bytes per row. Returns 0 on success. The engine uses it to
     * store a depth buffer into guest memory when a texture reads those bytes
     * in a format of its own (a D24S8 buffer as A8R8G8B8, a Z16 shadow map as
     * DEPTH16); left NULL, such a texture reads guest memory as it is. */
    int  (*depth_readback)(void* user, u32 depth, u32 x, u32 y, u32 w, u32 h,
                           float* out, u32 out_pitch);

    /* Optional. 3D textures (SET_TEXTURE_FORMAT dimension 3, CONTROL3 depth):
     * a volume of `depth` slices per level, each slice one upload of decoded
     * rows. A backend that leaves these NULL gets the first slice as a 2D
     * texture through texture_create/texture_upload, as before. */
    u32  (*texture_create_3d)(void* user, rsx_be_format fmt, u32 w, u32 h,
                              u32 depth, u32 mips, u32 remap, u32 rsx_fmt);
    void (*texture_upload_3d)(void* user, u32 texture, u32 z, u32 mip,
                              u32 w, u32 h, const void* src, u32 row_bytes);
    /* Nonzero when texture_upload is ordered after every draw already handed
     * to the backend, so rewriting a texture those draws sample is safe. The
     * engine then refreshes a changed 2D texture in place instead of creating
     * a new one and releasing the old (an allocation, a free and a wait for
     * the GPU each time). Zero keeps the create-and-swap. */
    int texture_upload_ordered;
    /* Optional. A depth target's top-left w x h read as a texture of base
     * format `rsx_fmt` reads the bytes the zeta holds: a fresh texture (a
     * colour target for surface_view) whose texel is what depth_readback,
     * stored as eng_zdepth_to_guest stores it and decoded, gives.
     *  - A8R8G8B8 (0x85) of a Z24S8 zeta: R8G8B8A8, R = depth bits 15..8,
     *    G = bits 7..0, B = 0 (the stencil byte), A = bits 23..16, with
     *    round(depth * 0xFFFFFF) taken exactly;
     *  - DEPTH16 (0x92) of a Z16 zeta: R16 unorm of round(depth * 0xFFFF).
     * Any other format: 0. Made in command order, like
     * depth_snapshot, so no wait, and from the depth the draws so far left,
     * which may be the target the current pass still attaches; the engine
     * owns the handle. 0 when the backend cannot; NULL keeps the store
     * through guest memory. */
    u32  (*depth_as_color)(void* user, u32 depth, u32 w, u32 h, u32 rsx_fmt);

    /* Optional, both or neither: clear_color and clear_depth_stencil limited
     * to the rectangle (x, y, w, h) of the target, in the engine's pixels
     * (the sample grid of an antialiased surface), w and h never 0. RSX
     * clears only what the scissor and the surface clip let through: a
     * split-screen title renders the left view, then clears and renders the
     * right one in the same target with the scissor on that half. The engine
     * calls these only for a clear whose scissor leaves part of the clip
     * alone; left NULL, such a clear covers the whole target, as before. */
    void (*clear_color_rect)(void* user, u32 surface, const float rgba[4],
                             u32 x, u32 y, u32 w, u32 h);
    void (*clear_depth_stencil_rect)(void* user, u32 depth, u32 flags,
                                     float depth_value, u8 stencil,
                                     u32 x, u32 y, u32 w, u32 h);

} rsx_draw_backend;

/* ---- the engine --------------------------------------------------------- */

/* Register the backend the engine drives. Passing NULL unregisters it. */
void rsx_draw_engine_set_backend(const rsx_draw_backend* backend);

/* A scaled-image blit with its row pitches: a source that starts inside a
 * colour target (not at its base) is found by its pitch. */
int rsx_draw_engine_blit_pitched(u32 src_loc, u32 src_off, u32 src_pitch, u32 sx, u32 sy, u32 sw, u32 sh,
                                 u32 dst_loc, u32 dst_off, u32 dst_pitch, u32 dx, u32 dy, u32 dw, u32 dh);

/* Unless RSX_BACKEND_THREAD=0: `real` driven from a worker thread through a command
 * queue (rsx_be_proxy.c); otherwise `real` itself. */
const rsx_draw_backend* rsx_be_proxy_wrap(const rsx_draw_backend* real);

/* Is the engine the path this run takes? True when PS3RECOMP_RSX_ENGINE names
 * "dispatch" (or the backend asked for it by default) and a backend has been
 * registered. Read once and cached, so it is cheap in the FIFO walker. */
int  rsx_draw_engine_enabled(void);

/* Called by a backend that wants the engine to be the default path with no
 * environment set. PS3RECOMP_RSX_ENGINE=vtable still turns it off. */
void rsx_draw_engine_set_default(int on);

/* A runner with its own RSX IO map supplies its address resolver before init.
 * NULL restores the toolkit's cellGcm mapping. */
void rsx_draw_engine_set_guest_memory(rsx_vertex_guest_ptr_fn reader, void* user);

int  rsx_draw_engine_init(u32 width, u32 height);
void rsx_draw_engine_shutdown(void);

/* One FIFO method, with its subchannel bits still on: the engine masks them
 * out itself, as rsx_live_draw_method (6902-6976) does, because a title whose
 * SPU-built command lists bind NV4097 to another subchannel would otherwise
 * write its state into the wrong register bank. */
void rsx_draw_engine_method(u32 method, u32 arg);
/* A whole subchannel-0 packet, its `count` data words big-endian at `be`:
 * rsx_draw_engine_method for each (incrementing or not). */
void rsx_draw_engine_methods(u32 method, const u8* be, u32 count, int incrementing);

/* cellGcmSetDisplayBuffer, so the flip can resolve a buffer id to a surface
 * the engine has actually rendered rather than to whatever is bound. */
void rsx_draw_engine_set_display_buffer(u32 buffer_id, u32 location, u32 offset,
                                        u32 pitch, u32 width, u32 height);

/* The guest's SET_REFERENCE sync point: submit and wait, so a title spinning
 * on its fence sees the GPU catch up. */
void rsx_draw_engine_flush(void);

/* Present whatever the frame has recorded, for a host that drives the flip
 * itself rather than through the FIFO's 0xE944. */
void rsx_draw_engine_present(void);
/* A runner retiring a queued flip names the buffer explicitly. */
void rsx_draw_engine_present_buffer(u32 buffer_id);
/* A flip the engine never sees as 0xE944 (a 0xFEAD driver word or the SetFlip
 * HLE, both handled by cellGcmSys): remember the buffer for the host's next
 * rsx_draw_engine_present() without presenting now. */
void rsx_draw_engine_note_flip(u32 buffer_id);

/* Guest memory and the surfaces the engine renders on the host GPU, kept
 * coherent around a 2D transfer (NV3089) that the FIFO walker performs on
 * guest memory. A title copies its rendered scene out to main memory for
 * post-processing, back into VRAM, and into its display buffer with such
 * transfers; on the engine those pixels exist only on the GPU.
 *
 * Before the transfer reads guest bytes, guest_read writes the pixels of any
 * engine surface in that rectangle back to guest memory. After it writes,
 * guest_wrote pushes the guest bytes into any engine surface the rectangle
 * falls in. `offset` is the rectangle's first byte, `pitch` the guest row
 * pitch, `w` and `h` in 32-bit pixels. Only 8-bit-per-channel surfaces laid
 * out with the same pitch take part; anything else is left alone. */
void rsx_draw_engine_guest_read(u32 location, u32 offset, u32 pitch, u32 w, u32 h);
void rsx_draw_engine_guest_wrote(u32 location, u32 offset, u32 pitch, u32 w, u32 h);
/* An NV3089 scaled-image blit whose ends may be GPU targets (locations are
 * RSX_LOCATION_*; rectangles in pixels). Copies depth to depth when the
 * source is a tracked depth buffer, else colour to colour when both ends are
 * colour targets. Returns 1 when it copied on the GPU. */
int rsx_draw_engine_sync_region(u32 loc, u32 off, u32 pitch, u32 x, u32 y, u32 w, u32 h);
int rsx_draw_engine_sync_range(u32 loc, u32 off, u32 bytes);
/* Parked-VRAM watch (RSX_PARK_WATCH): an NV0039 copy about to run, and the
 * park being watched (0 = none). */
void rsx_draw_engine_park_note(u32 src_loc, u32 src_off, u32 dst_loc, u32 dst_off, u32 bytes);
u32 rsx_draw_engine_park_id(void);
void rsx_draw_engine_frame_mark(unsigned long long frame_us);
extern unsigned long long g_rt_drain_total_us, g_rt_present_total_us;
int rsx_draw_engine_blit(u32 src_loc, u32 src_off, u32 sx, u32 sy, u32 sw, u32 sh,
                         u32 dst_loc, u32 dst_off, u32 dx, u32 dy, u32 dw, u32 dh);

/* --- test hooks ---------------------------------------------------------- */

/* Draws that ran the guest's OWN programs in the last presented frame. A draw
 * through the built-in pair is not one of them. */
u32  rsx_draw_engine_guest_draws(void);

/* The centre pixel of the surface the last flip presented, as A8R8G8B8 --
 * the convention the RSX clear colour arrives in, so a host can compare the
 * two. Zero when nothing has been presented or the surface is not an
 * 8-bit-per-channel one. */
u32  rsx_draw_engine_readback_center(void);

/* ---- pieces the engine exposes for its own tests ------------------------ */
/*
 * These are the neutral parts the unit tests in libs/video/tests exercise
 * without a GPU: the surface set's keying, the texture cache's revalidation
 * and eviction, the pipeline key's stability, and restart-cut expansion.
 */

/* Decode the NV4097 render state out of the register file. */
void rsx_draw_engine_decode_render_state(const rsx_dispatch* rsx,
                                         rsx_be_render_state* out);

/* Fold the structural render state into a pipeline key. The alpha REFERENCE
 * and everything else that lives in a constant buffer are deliberately left
 * out, so a title changing constants per draw does not multiply pipelines --
 * rsx_live_draw.c's ld_hash_structural_render_state (3148-3187). */
u64  rsx_draw_engine_hash_render_state(const rsx_be_render_state* rs, u64 hash);

/* How many indices the topology expansion produces for `source_refs`
 * references cut at `cuts`, and the indices themselves. `indices` must have
 * room for the count. Triangle strips alternate winding per segment; a quad
 * strip pairs its vertices from each segment's own start, and a polygon is a
 * fan around each segment's own first vertex. */
u32  rsx_draw_engine_topology_index_count(u32 primitive, u32 source_refs,
                                          const u32* cuts, u32 cut_count);
void rsx_draw_engine_write_topology_indices(u32 primitive, u32 source_refs,
                                            const u32* cuts, u32 cut_count,
                                            const u32* occurrence_to_unique,
                                            u32* indices);

/* What a pipeline's shader text is generated from besides the two programs' bytes: the
 * texture-derived masks, SHADER_CONTROL, the input layout mask, branch bits and alpha test.
 * The Vulkan backend records it with the bytes (programlist.bin) while the game plays, and
 * the shader prepare regenerates the text from it with the current translator, so a
 * translator change rebuilds the cache instead of missing it. Bump the version when a
 * field changes meaning (old records are then skipped). Same layout as the Android tree. */
#define RSX_PROG_INPUTS_VERSION 2u
typedef struct rsx_prog_inputs {
    u32 version, fixed, vp_bytes, fp_bytes;
    u32 vtex_mask, layout_mask, branch_bits;
    u32 fp_ctrl, cube_mask, shadow_mask, biased_mask, dyn_tex, t3d, srgb_out;
    u64 gamma_mask;
    u32 alpha_test, alpha_func;
    u32 unnorm_mask;
    u32 unnorm_dim[16][3];       /* v2: width, height, depth (ps3recomp v0.19's 3D scale) */
    u8  shadow_func[16];
    u32 vol_mask, ucp, dbz;      /* v2: ps3recomp v0.19's volume units, user clip key, depth-bounds unit + 1 */
    u32 wpos_grid[2];            /* v2: 0 unless WPOS is scaled */
} rsx_prog_inputs;

/* Set by the engine around each backend pipeline_create call (NULL otherwise).
 * Thread-local: with the backend on its own thread (rsx_be_proxy.c) the walker
 * sets them around p_pipe_create while the backend worker sets and clears them
 * around the real call it replays. As plain globals the worker's clear could land
 * between p_pipe_create's NULL check and its memcpy: a NULL read on the walker
 * (seen on an AMD iGPU during a level load, where creates are slow), or a
 * program record copied from the wrong pipeline. */
extern _Thread_local const rsx_prog_inputs* rsx_draw_engine_cur_prog;
extern _Thread_local const u8* rsx_draw_engine_cur_vp;
extern _Thread_local const u8* rsx_draw_engine_cur_fp;

/* The vertex and pixel shader text for `in` and its programs, as the engine builds it.
 * *vi / *fi: the decompilers' results (> 0 ok); *nconst: the fragment constants it reads. */
void rsx_draw_engine_gen_hlsl(const rsx_prog_inputs* in, const u8* vp, const u8* fp,
                              char* vs, u32 vs_size, char* ps, u32 ps_size,
                              int* vi, int* fi, u32* nconst, u32* dbz_bit);

#ifdef __cplusplus
}
#endif
#endif /* PS3RECOMP_RSX_DRAW_ENGINE_H */
