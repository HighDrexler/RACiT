/*
 * racit_luna.h -- what RACiT adds to LunaSDK's loader API (luna/loader_api.h).
 *
 * A LunaSDK mod built for Windows is a DLL that exports, as on the PS3,
 *
 *     int module_start(uint64_t argc, void* argp);
 *
 * argp is a LunaStart. Its `size` is sizeof(LunaStartRacit): past the PS3
 * fields comes `racit`, the calls a mod running as native code needs and
 * the PS3 loader does not have. LunaApi itself is LunaSDK's, unchanged.
 *
 * Names are translated to this game's addresses (BCUS98124, the US disc):
 * scripts/luna_symbols.py, game/luna_symbols.inc.
 */
#ifndef RACIT_LUNA_H
#define RACIT_LUNA_H

#include <stdint.h>
#include "loader_api.h"

#ifdef __cplusplus
extern "C" {
#endif

struct racit_api;

typedef struct LunaRacit {
    uint32_t size;                  /* sizeof(LunaRacit) in the game: newer games append only */
    const struct racit_api* racit;  /* game/racit_mod.h: guest_base, guest_valid, ... */
    uint8_t* guest_base;            /* host pointer = guest_base + guest address */

    /* Runs the game function whose code (or descriptor) is at `address`, with
     * ctx->gpr (r3..r10) and ctx->fpr (f1..f13) as its arguments; the result
     * is in ctx->ret / ctx->fret on return. Its hooks run, this mod's too.
     * Only on a game thread inside a hook (LUNA_ON_FRAME and LUNA_ON_LEVEL_LOAD
     * are hooks): LUNA_E_ARGS elsewhere. */
    int32_t (*call)(LunaMod* mod, uint32_t address, LunaHookContext* ctx);
} LunaRacit;

typedef struct LunaStartRacit {
    LunaStart start;                /* start.size == sizeof(LunaStartRacit) */
    const LunaRacit* racit;
} LunaStartRacit;

#ifdef __cplusplus
}
#endif
#endif /* RACIT_LUNA_H */
