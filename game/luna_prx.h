/*
 * luna_prx.h -- reads a PS3 module (.sprx, .prx) into guest memory.
 */
#ifndef LUNA_PRX_H
#define LUNA_PRX_H

#include <cstddef>
#include <cstdint>
#include <string>

struct LunaPrx {
    std::string name;
    uint32_t base = 0, size = 0;          /* where the module is in guest memory */
    uint32_t code_lo = 0, code_hi = 0;    /* its code */
    uint32_t start_code = 0, start_toc = 0;   /* module_start */
};

/* alloc: guest memory, zeroed and 64 KB aligned (0 = none). false: *error says
 * why, in words for the player's log. */
bool luna_prx_load(const uint8_t* file, size_t size, uint8_t* guest_base, uint32_t (*alloc)(uint32_t),
                   LunaPrx* out, std::string* error);

#endif
