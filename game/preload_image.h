/* Reads the program itself in ahead of time (Windows).
 *
 * Windows brings an exe in page by page, when a piece of code first runs. This one is 120+ MB
 * of lifted code, and most of it first runs when a level, an enemy or a menu first needs it: a
 * disk read in the middle of a frame. Measured on a hard disk with nothing cached (2026-12-24,
 * 300 random code pages): 9 ms typical, 1 in 10 over 44 ms, 138 ms the longest. Read ahead in
 * one go the whole 304 MB image of that build took 1.2 s, and no page took 0.1 ms after it.
 * The pages stay in Windows' standby list, so they count as available memory. */
#pragma once
#include <windows.h>
#include <string.h>

/* Returns the bytes asked for, 0 when there was nothing to do or Windows is too old. */
static size_t racacit_preload_image(const unsigned char* base)
{
    struct Range { void* at; size_t n; };                          /* WIN32_MEMORY_RANGE_ENTRY */
    typedef BOOL (WINAPI* Prefetch)(HANDLE, ULONG_PTR, Range*, ULONG);   /* Windows 8 and later */
    const Prefetch prefetch = (Prefetch)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "PrefetchVirtualMemory");
    if (!prefetch || !base) return 0;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    Range r[16];
    ULONG_PTR n = 0;
    size_t total = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections && n < 16; i++) {
        size_t bytes = s[i].Misc.VirtualSize;
        if (bytes > s[i].SizeOfRawData) bytes = s[i].SizeOfRawData;   /* zeroed memory is not in the file */
        if (!bytes || (s[i].Characteristics & IMAGE_SCN_MEM_DISCARDABLE)) continue;
        r[n].at = (void*)(base + s[i].VirtualAddress);
        r[n++].n = bytes;
        total += bytes;
    }
    return n && prefetch(GetCurrentProcess(), n, r, 0) ? total : 0;
}
