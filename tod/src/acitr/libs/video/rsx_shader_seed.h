/* rsx_shader_seed.h -- the shaders a game is known to draw with, built into the program (0.6.0).
 *
 * A shader pair met for the first time costs its draw a translation and a compile: 30-150 ms each, 50 waits and 2.0 s
 * in the owner's session of 2026-12-25 with 1557 programs recorded already, most of them in the fights. The recorded
 * lists of every other machine know 95% of what that phone had ever drawn, and 160 pairs it had not met yet. This is
 * those lists as one block: for each pair its rsx_prog_inputs and both programs' bytes (so it survives a change of the
 * shader text: rsx_draw_engine_gen_hlsl makes the text of the day), then the pipeline states each was drawn with.
 *
 *   "RACSEED1", u32 inputs version, u32 sizeof(rsx_prog_inputs), u32 programs, u32 variants, u32 program bytes,
 *   u32 variant bytes; the programs { rsx_prog_inputs, vp bytes, fp bytes, padding to 4 };
 *   the variants { u32 program, u32 state[33] } -- vk_vdesc's fields from topology to write_mask, in order.
 *
 * Only reading here, every length checked: a block that does not add up reads as empty. */
#ifndef RSX_SHADER_SEED_H
#define RSX_SHADER_SEED_H
#include <string.h>
#include "rsx_draw_engine.h"

#define RSX_SEED_STATE 33u

typedef struct rsx_seed { const u8 *prog, *var; u32 nprog, nvar, prog_bytes; } rsx_seed;
typedef struct rsx_seed_prog { rsx_prog_inputs in; const u8 *vp, *fp; } rsx_seed_prog;

static inline u32 rsx_seed_u32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }

/* The program at *off, which moves behind it. 1 read, 0 not one. */
static inline int rsx_seed_next(const rsx_seed* s, u32* off, rsx_seed_prog* out)
{
    const u32 left = s->prog_bytes - *off;
    if (*off > s->prog_bytes || left < sizeof out->in) return 0;
    memcpy(&out->in, s->prog + *off, sizeof out->in);
    const u32 room = left - (u32)sizeof out->in, a = out->in.vp_bytes, b = out->in.fp_bytes;
    if (a > room || b > room - a) return 0;
    out->vp = s->prog + *off + sizeof out->in;
    out->fp = out->vp + a;
    const u32 n = ((u32)sizeof out->in + a + b + 3u) & ~3u;
    if (n > left) return 0;
    *off += n;
    return 1;
}

/* 1 when the block is whole and for this build's rsx_prog_inputs. */
static inline int rsx_seed_open(const void* data, size_t size, rsx_seed* s)
{
    const u8* b = (const u8*)data;
    memset(s, 0, sizeof *s);
    if (!b || size < 32u || memcmp(b, "RACSEED1", 8) != 0) return 0;
    if (rsx_seed_u32(b + 8) != RSX_PROG_INPUTS_VERSION || rsx_seed_u32(b + 12) != (u32)sizeof(rsx_prog_inputs)) return 0;
    rsx_seed t;
    t.nprog = rsx_seed_u32(b + 16); t.nvar = rsx_seed_u32(b + 20); t.prog_bytes = rsx_seed_u32(b + 24);
    const u32 vb = rsx_seed_u32(b + 28);
    if ((u64)t.prog_bytes + vb + 32u != (u64)size || (u64)t.nvar * (4u + 4u * RSX_SEED_STATE) != vb) return 0;
    t.prog = b + 32; t.var = t.prog + t.prog_bytes;
    u32 off = 0;
    for (u32 i = 0; i < t.nprog; i++) { rsx_seed_prog p; if (!rsx_seed_next(&t, &off, &p)) return 0; }
    if (off != t.prog_bytes) return 0;
    for (u32 i = 0; i < t.nvar; i++) if (rsx_seed_u32(t.var + (size_t)i * (4u + 4u * RSX_SEED_STATE)) >= t.nprog) return 0;
    *s = t;
    return 1;
}

/* Variant i: its program, its state. */
static inline u32 rsx_seed_variant(const rsx_seed* s, u32 i, u32 state[RSX_SEED_STATE])
{
    const u8* p = s->var + (size_t)i * (4u + 4u * RSX_SEED_STATE);
    memcpy(state, p + 4, 4u * RSX_SEED_STATE);
    return rsx_seed_u32(p);
}
#endif
