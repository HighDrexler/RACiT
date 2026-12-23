/* A mod in LunaSDK's C API: logs what compute.c computes. */
#include "loader_api.h"

typedef void (*Emit)(void* u, const char* name, uint64_t v);
void compute(Emit emit, void* u, uint64_t seed);

static const LunaApi* s_api; static LunaMod* s_mod;
static void emit(void* u, const char* name, uint64_t v)
{
    char b[64]; char* p = b;
    (void)u;
    while (*name) *p++ = *name++;
    *p++ = '=';
    for (int i = 60; i >= 0; i -= 4) *p++ = "0123456789abcdef"[v >> i & 15];
    *p = 0;
    s_api->log(s_mod, b);
}
int module_start(uint64_t argc, void* argp)
{
    const LunaStart* s = argp;
    (void)argc;
    if (s->magic != LUNA_START_MAGIC || s->api->size < sizeof(LunaApi)) return -1;
    s_api = s->api; s_mod = s->mod;
    compute(emit, 0, 0x1234567);
    compute(emit, 0, 0xFEDCBA9876543ull);
    return 0;
}
