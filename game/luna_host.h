/*
 * luna_host.h -- between mods.cpp (the game), luna_compat.cpp (LunaSDK's API)
 * and luna_sprx.cpp (mods in their PS3 form).
 */
#ifndef LUNA_HOST_H
#define LUNA_HOST_H

#include <cstdint>
#include "racit_mod.h"
#include "luna/loader_api.h"

/* What the game gives the LunaSDK layer (mods.cpp). */
struct LunaEngine {
    racit_func (*entry_of)(uint32_t code);        /* a function's entry, through its hooks */
    void (*drain)(racit_ppu* c);                  /* finish the tail calls a recompiled function left pending */
    uint32_t (*guest_alloc)(uint32_t size);       /* zeroed guest memory for mods, 64 KB aligned; 0 = none left */
    void (*syscall)(racit_ppu* c);                /* lv2, on a game thread */
};

/* luna_compat.cpp, for luna_sprx.cpp */
const LunaEngine& luna_engine();
const LunaApi& luna_api();
const racit_api& luna_racit();
racit_ppu* luna_current();                        /* the game thread's registers inside a hook, or nullptr */
void luna_log(LunaMod* m, const char* fmt, ...);

/* luna_sprx.cpp: loads the module file, runs its module_start. Its result, or
 * -1 with the reason logged. */
int luna_sprx_start(LunaMod* m, const char* path);

#endif
