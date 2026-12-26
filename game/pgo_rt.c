/* Profile runtime for a training build (cmake -DRACACIT_PGO_GEN=ON).
 *
 * zig ships no clang_rt.profile, so this is the little of it that is needed: the symbol the
 * instrumented objects ask for, the bounds of their sections, and a dump. Every
 * RACACIT_PGO_DUMP_S seconds (default 15) the counters go to RACACIT_PGO_FILE (default
 * racacit.pgoraw), a private layout that the merge script turns into a .profdata.
 * Not compiled into a normal build. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

int __llvm_profile_runtime;

typedef struct {
    uint64_t name, hash;
    int64_t  rel_counters, rel_bitmap;   /* a COFF object holds 32 bits of it (REL32): sign-extend those */
    void    *fn, *values;
    uint32_t n_counters;
    uint16_t n_sites[3];
    uint32_t n_bitmap;
} prof_data;                     /* __llvm_profile_data, LLVM 21 (raw version 10) */
_Static_assert(sizeof(prof_data) == 64, "profile record layout");

__attribute__((section(".lprfd$A"), used, aligned(8))) static prof_data d_a = {0};
__attribute__((section(".lprfd$Z"), used, aligned(8))) static prof_data d_z = {0};
/* const: the names are read-only; a writable marker lands in a section of its own */
__attribute__((section(".lprfn$A"), used)) static const char n_a = 0;
__attribute__((section(".lprfn$Z"), used)) static const char n_z = 0;

static void put(FILE *f, const void *p, size_t n) { fwrite(p, 1, n, f); }

static int dump(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    static char buf[1 << 20];
    setvbuf(f, buf, _IOFBF, sizeof buf);
    const prof_data *b = &d_a + 1, *e = &d_z;
    uint64_t names = (uint64_t)(&n_z - (&n_a + 1)), live = 0, all = 0;
    for (const prof_data *d = b; d < e; d++) {
        if (!d->n_counters) continue;
        const uint64_t *c = (const uint64_t *)((const char *)d + (int32_t)d->rel_counters);
        int hit = 0;
        for (uint32_t i = 0; i < d->n_counters && !hit; i++) hit = c[i] != 0;
        all++;
        live += hit;
    }
    put(f, "NXPGO1\0\0", 8);
    put(f, &names, 8);
    put(f, &n_a + 1, (size_t)names);
    put(f, &all, 8);
    for (const prof_data *d = b; d < e; d++) {
        if (!d->n_counters) continue;
        const uint64_t *c = (const uint64_t *)((const char *)d + (int32_t)d->rel_counters);
        uint64_t h[3] = { d->name, d->hash, d->n_counters };
        put(f, h, sizeof h);
        put(f, c, 8u * (size_t)d->n_counters);
    }
    int bad = ferror(f);
    bad |= fclose(f);
    if (bad || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return -1;
    fprintf(stderr, "[pgo] %llu of %llu functions ran, written to %s\n",
            (unsigned long long)live, (unsigned long long)all, path);
    fflush(stderr);
    return 0;
}

static DWORD WINAPI dumper(void *u)
{
    (void)u;
    const char *path = getenv("RACACIT_PGO_FILE"), *s = getenv("RACACIT_PGO_DUMP_S");
    int secs = s ? atoi(s) : 15;
    if (secs < 1) secs = 1;
    if (!path || !*path) path = "racacit.pgoraw";
    for (;;) {
        Sleep((DWORD)secs * 1000u);
        dump(path);
    }
}

__attribute__((constructor)) static void pgo_start(void)
{
    HANDLE h = CreateThread(NULL, 0, dumper, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
