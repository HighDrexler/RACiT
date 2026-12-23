/*
 * luna_ppu.h -- a PowerPC interpreter for the code of LunaSDK mods (.sprx).
 *
 * The game is recompiled; a mod's own module is not, and it runs here on the
 * calling game thread's registers. A branch out of the module goes to
 * LunaPpuHost::call (a game function, or one of the loader's own functions).
 */
#ifndef LUNA_PPU_H
#define LUNA_PPU_H

#include <cstdint>
#include "racit_mod.h"

/* Why a mod's code stopped. */
struct LunaPpuFault {
    const char* what = nullptr;
    uint32_t pc = 0, insn = 0, ea = 0;
};

struct LunaPpuHost {
    uint8_t* base = nullptr;              /* guest memory */
    uint32_t code_lo = 0, code_hi = 0;    /* the module's code */
    void* user = nullptr;
    /* A branch to `target`, outside the module: run it on c, as a function.
     * The interpreter goes on at the link register the branch left. nullptr,
     * or why it cannot be called. */
    const char* (*call)(void* user, racit_ppu* c, uint32_t target) = nullptr;
    /* sc: number in gpr[11], arguments from gpr[3]. Same result. */
    const char* (*syscall)(void* user, racit_ppu* c) = nullptr;
};

/* Runs the function at `code` until it returns. Arguments, r1 and r2 are the
 * caller's to set. false: it stopped, *fault says where. */
bool luna_ppu_run(const LunaPpuHost& h, racit_ppu* c, uint32_t code, LunaPpuFault* fault);

#endif
