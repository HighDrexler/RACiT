/*
 * A Crack in Time's draw engine (libs/video/rsx_draw_engine.c, unchanged) built through this file, with what
 * Tools of Destruction needs of it that it does not have, written beside it instead of into it:
 *
 *   rsx_draw_engine_seed_state   the register file, transform program and constants a frame capture starts
 *                                from (ToD's rsx_replay.c replays its captures through the bridge).
 *
 * Every name is acitr_-prefixed by acitr_names.h, like the rest of src/acitr/.
 */
#include "libs/video/rsx_draw_engine.c"

void rsx_draw_engine_seed_state(const u32* regs, u32 nregs, const u32* vp, u32 nvp,
                                const u32* constants, u32 nconst_words)
{
    if (regs) rsx_dispatch_seed_registers(&g.rsx, regs, nregs);
    if (vp) { rsx_dispatch_seed_transform_program(&g.rsx, vp, nvp); g.rsx.vp_gen++; }
    if (constants) rsx_dispatch_seed_transform_constants(&g.rsx, constants, nconst_words);
    for (u32 i = 0; i < RSX_DSP_NUM_TEXTURES; i++) g.rsx.tex_gen[i]++;
    g.rsx.tex_gen_all++;
    g.rsx.vtex_gen++;
}
