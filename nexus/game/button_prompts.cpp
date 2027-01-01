/*
 * Button prompts that name the buttons the player presses (Into the Nexus).
 *
 * Ported from RACiT game/button_prompts.cpp (2026-11-11), font part only.
 * With a DualSense in the DualSense Plus layout (or another pad in the swapped
 * layout, cellPad.c pad_swap) the port swaps R1<->R2 and L1<->L2: R2 fires,
 * L2 aims. The game's text still says R1. Its strings carry each button as a
 * private-use character (E007 L1, E008 L2, E00B R1, E00C R2, ...) and its
 * fonts (font.dat, IGHW, 16-byte glyph records in section 0x29400: code point
 * u16, x u16, y u16, page u16, ..., width/height bytes at +10/+11) draw them
 * as pictures. The E007..E00C records are consecutive (+0, +16, ..., +80).
 * While the layout is swapped the L1/L2 and R1/R2 records trade their
 * pictures (everything but the code point), so "R1" text draws R2.
 *
 * Into the Nexus has two such fonts (global_cached.psarc, tuids 243c96e8...
 * and a31bfeab...), the button pictures 54x32 at different places than in A
 * Crack in Time (87x52 on one row):
 *   243c96e8: L1 0x88,0x04  L2 0xC2,0x04  R1 0x04,0x28  R2 0x3E,0x28
 *   a31bfeab: L1 0x04,0x10  L2 0x3E,0x10  R1 0x78,0x10  R2 0xB2,0x10
 * A record's own x/y say which picture it holds, so a re-scan never swaps
 * twice and nothing is remembered across a reload.
 *
 * Not ported: RACiT's HUD pictures (the Kinetic Tether's "R2 + square", the
 * quick select ring's badges) and its letter-font fix -- A Crack in Time's own.
 * The menus are Scaleform (gfxfontlib*.swf); their button pictures are not
 * these records and are not swapped.
 * RACACIT_PROMPT_SWAP=0 turns it off; RACACIT_PROMPT_LAYOUT=<n> forces a layout (tests).
 *
 * 2026-12-08 (owner: "include controller/prompt work in nexus"): an Xbox-style or
 * Switch pad (cellPad.c g_racacit_pad_family 1 / 2) gets the button glyphs drawn as
 * its own pictures, as RACiT does (desktop_prompts.h, controller_icons.h: Kenney Input
 * Prompts, CC0, both copied from RACiT): each glyph E001-E014 big enough to draw in
 * (the face buttons 64x64 and the shoulders 54x32; the rest are 8x8 stubs in these
 * fonts) is redrawn in its font page (DXT5, every mip level) with the picture of
 * whatever presses that button now (cellPad.c racacit_pad_input_for: Fire on R2
 * makes the right trigger the game's R1). The records are then left unswapped. A
 * PlayStation pad keeps the game's pictures and the R1/R2 swap above.
 * RACACIT_TEST_PAD_FAMILY=<n> (cellPad.c) forces a family for tests.
 */
#include <algorithm>
#if defined(__linux__)
#include <sys/uio.h>
#include <unistd.h>
#endif
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "win32_compat.h"   /* VirtualQuery, CreateThread, Sleep (the runtime's shim off Windows) */
#include "controller_icons.h"   /* the Xbox, Switch and PlayStation pictures (copied from RACiT) */

extern "C" uint8_t* vm_base;
extern "C" volatile int g_racacit_pad_layout;        /* cellPad.c: 0 PS3 layout, 1 PS pad swapped, 2 other pad swapped */
extern "C" volatile int g_racacit_ctx_quickselect;   /* cellPad.c: the quick select ring is open (TRIANGLE held) */
extern "C" volatile int g_racacit_pad_family;        /* cellPad.c: port 0 is 0 PlayStation (or none), 1 Xbox-style, 2 Nintendo Switch */
extern "C" int racacit_pad_input_for(unsigned btn);  /* cellPad.c: the controller input that presses the game's button `btn` now */
extern "C" uint32_t cellGcmResolveLocated(int local, uint32_t offset);   /* cellGcmSys.c: RSX offset -> guest address */
extern "C" unsigned char g_vm_page_bitmap[65536 / 8];   /* runtime/spu/spu_vm_pagemap.c: committed 64 KB pages */

namespace {

struct Layout { uint16_t l1x, l1y, l2x, l2y, r1x, r1y, r2x, r2y; uint8_t w, h; };
const Layout kLayouts[] = {
    { 0x88, 0x04, 0xC2, 0x04, 0x04, 0x28, 0x3E, 0x28, 0x36, 0x20 },   /* font 243c96e8... */
    { 0x04, 0x10, 0x3E, 0x10, 0x78, 0x10, 0xB2, 0x10, 0x36, 0x20 },   /* font a31bfeab... */
};

uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* ---- guest memory checks and DXT5, as RACiT's button_prompts.cpp has them ----
 * The runtime's committed-page cache (one bit per 64 KB page, set once the page is seen
 * committed; guest memory is never decommitted while the game runs): a known page takes two
 * bit tests instead of a VirtualQuery, which takes the process's address-space lock that the
 * render thread's write-watch poll needs too (RACiT: 42 -> 60 fps with prompts drawn). */
bool page_known(uint64_t pg) { return (g_vm_page_bitmap[pg >> 3] >> (pg & 7)) & 1; }
#if defined(__linux__)
/* Whether every 4 KB page of guest [ea, end) can be read, asked of the kernel by reading one byte of each. VirtualQuery
 * here parses /proc/self/maps, thousands of lines once the write watch has split the mappings, and no 64 KB page came
 * out as one region, so none was ever remembered: 25 % of a core for the whole session (Thor profile, 2026-12-22). */
bool pages_readable(uint64_t ea, uint64_t end)
{
    while (ea < end) {
        uint8_t got[16];
        struct iovec there[16], here = { got, 0 };
        int n = 0;
        for (; n < 16 && ea < end; n++, ea = (ea | 0xFFFu) + 1) there[n] = { vm_base + ea, 1 };
        here.iov_len = (size_t)n;
        if (process_vm_readv(getpid(), &here, 1, there, (unsigned long)n, 0) != n) return false;
    }
    return true;
}
/* The 64 KB page `pg`: known, or asked now and remembered. */
bool page_ok(uint64_t pg)
{
    if (page_known(pg)) return true;
    if (!pages_readable(pg << 16, (pg + 1) << 16)) return false;
    __atomic_fetch_or(&g_vm_page_bitmap[pg >> 3], (unsigned char)(1u << (pg & 7)), __ATOMIC_RELAXED);
    return true;
}
bool readable(uint32_t ea, uint32_t n)
{
    if (!n) return true;
    const uint64_t end = (uint64_t)ea + n;
    if (end > 0x100000000ull) return false;
    for (uint64_t pg = ea >> 16; pg <= (end - 1) >> 16; pg++)
        if (!page_ok(pg) && !pages_readable(std::max<uint64_t>(ea, pg << 16), std::min<uint64_t>(end, (pg + 1) << 16))) return false;
    return true;
}
uint32_t readable_end(uint32_t ea)
{
    uint64_t a = ea;
    while (a < 0x100000000ull && a - ea < 0x20000u) {
        if (!page_ok(a >> 16)) return a == ea ? 0u : (uint32_t)a;
        a = ((a >> 16) + 1) << 16;
    }
    return a >= 0x100000000ull ? 0xFFFFFFFFu : (uint32_t)a;
}
#else
void page_remember(uint64_t pg)
{
    MEMORY_BASIC_INFORMATION mbi;
    uint8_t* const p = vm_base + (pg << 16);
    if (VirtualQuery(p, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
        !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && (uint8_t*)mbi.BaseAddress + mbi.RegionSize >= p + 0x10000)
        __atomic_fetch_or(&g_vm_page_bitmap[pg >> 3], (unsigned char)(1u << (pg & 7)), __ATOMIC_RELAXED);
}
/* Whether guest [ea, ea + n) is committed and readable. */
bool readable(uint32_t ea, uint32_t n)
{
    if (!n) return true;
    const uint64_t end = (uint64_t)ea + n;
    if (end > 0x100000000ull) return false;
    for (uint64_t pg = ea >> 16; pg <= (end - 1) >> 16; pg++) {
        if (page_known(pg)) continue;
        const uint64_t lo = std::max<uint64_t>(ea, pg << 16), hi = std::min<uint64_t>(end, (pg + 1) << 16);
        for (uint64_t a = lo; a < hi; ) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(vm_base + a, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
            a = (uint64_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
        }
        page_remember(pg);
    }
    return true;
}
/* Where the readable, committed memory that holds `ea` ends (0: none), at least 128 KB on. */
uint32_t readable_end(uint32_t ea)
{
    uint64_t a = ea;
    for (;;) {
        const uint64_t pg = a >> 16;
        if (page_known(pg)) {
            a = (pg + 1) << 16;
        } else {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(vm_base + a, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return a == ea ? 0u : (uint32_t)a;
            a = (uint64_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
            page_remember(pg);
        }
        if (a >= 0x100000000ull) return 0xFFFFFFFFu;
        if (a - ea >= 0x20000u) return (uint32_t)a;
    }
}
#endif


void dxt5_decode(const uint8_t* b, uint8_t px[16][4])
{
    const int a0 = b[0], a1 = b[1];
    int al[8] = { a0, a1 };
    if (a0 > a1) for (int i = 1; i < 7; i++) al[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    else { for (int i = 1; i < 5; i++) al[i + 1] = ((5 - i) * a0 + i * a1) / 5; al[6] = 0; al[7] = 255; }
    uint64_t ab = 0; for (int i = 0; i < 6; i++) ab |= (uint64_t)b[2 + i] << (8 * i);
    const int c0 = b[8] | b[9] << 8, c1 = b[10] | b[11] << 8;
    int cl[4][3] = { { (c0 >> 11) * 255 / 31, ((c0 >> 5) & 63) * 255 / 63, (c0 & 31) * 255 / 31 },
                     { (c1 >> 11) * 255 / 31, ((c1 >> 5) & 63) * 255 / 63, (c1 & 31) * 255 / 31 } };
    for (int k = 0; k < 3; k++) { cl[2][k] = (2 * cl[0][k] + cl[1][k]) / 3; cl[3][k] = (cl[0][k] + 2 * cl[1][k]) / 3; }
    const uint32_t ci = (uint32_t)b[12] | (uint32_t)b[13] << 8 | (uint32_t)b[14] << 16 | (uint32_t)b[15] << 24;
    for (int i = 0; i < 16; i++) {
        const int* c = cl[(ci >> (2 * i)) & 3];
        px[i][0] = (uint8_t)c[0]; px[i][1] = (uint8_t)c[1]; px[i][2] = (uint8_t)c[2];
        px[i][3] = (uint8_t)al[(ab >> (3 * i)) & 7];
    }
}

/* Endpoints from the block's extremes (the pictures are black and white
 * with grey edges), nearest palette entry per pixel. */
void dxt5_encode(const uint8_t px[16][4], uint8_t* b)
{
    int amin = 255, amax = 0;
    for (int i = 0; i < 16; i++) { if (px[i][3] < amin) amin = px[i][3]; if (px[i][3] > amax) amax = px[i][3]; }
    b[0] = (uint8_t)amax; b[1] = (uint8_t)amin;
    int al[8] = { amax, amin };
    for (int i = 1; i < 7; i++) al[i + 1] = ((7 - i) * amax + i * amin) / 7;
    uint64_t ab = 0;
    for (int i = 0; i < 16; i++) {
        int best = 0;
        if (amax > amin) for (int k = 1; k < 8; k++) if (abs(al[k] - px[i][3]) < abs(al[best] - px[i][3])) best = k;
        ab |= (uint64_t)best << (3 * i);
    }
    for (int i = 0; i < 6; i++) b[2 + i] = (uint8_t)(ab >> (8 * i));
    /* colour: the two most distant visible pixels (any pixel if none is) */
    int lo = -1, hi = -1, dmax = -1;
    for (int i = 0; i < 16; i++) for (int j = i; j < 16; j++) {
        if ((px[i][3] == 0 || px[j][3] == 0) && amax > 0) continue;
        const int d = (px[i][0] - px[j][0]) * (px[i][0] - px[j][0]) + (px[i][1] - px[j][1]) * (px[i][1] - px[j][1]) +
                      (px[i][2] - px[j][2]) * (px[i][2] - px[j][2]);
        if (d > dmax) { dmax = d; lo = i; hi = j; }
    }
    if (lo < 0) lo = hi = 0;
    const int c0 = (px[hi][0] >> 3) << 11 | (px[hi][1] >> 2) << 5 | px[hi][2] >> 3;
    const int c1 = (px[lo][0] >> 3) << 11 | (px[lo][1] >> 2) << 5 | px[lo][2] >> 3;
    b[8] = (uint8_t)c0; b[9] = (uint8_t)(c0 >> 8); b[10] = (uint8_t)c1; b[11] = (uint8_t)(c1 >> 8);
    int cl[4][3] = { { (c0 >> 11) * 255 / 31, ((c0 >> 5) & 63) * 255 / 63, (c0 & 31) * 255 / 31 },
                     { (c1 >> 11) * 255 / 31, ((c1 >> 5) & 63) * 255 / 63, (c1 & 31) * 255 / 31 } };
    for (int k = 0; k < 3; k++) { cl[2][k] = (2 * cl[0][k] + cl[1][k]) / 3; cl[3][k] = (cl[0][k] + 2 * cl[1][k]) / 3; }
    uint32_t ci = 0;
    for (int i = 0; i < 16; i++) {
        int best = 0, bd = 1 << 30;
        for (int k = 0; k < 4; k++) {
            const int d = (cl[k][0] - px[i][0]) * (cl[k][0] - px[i][0]) + (cl[k][1] - px[i][1]) * (cl[k][1] - px[i][1]) +
                          (cl[k][2] - px[i][2]) * (cl[k][2] - px[i][2]);
            if (d < bd) { bd = d; best = k; }
        }
        ci |= (uint32_t)best << (2 * i);
    }
    b[12] = (uint8_t)ci; b[13] = (uint8_t)(ci >> 8); b[14] = (uint8_t)(ci >> 16); b[15] = (uint8_t)(ci >> 24);
}

/* A font's texture page `page`: the IGHW texture header the game loads with the font (section
 * 0x5200, 32-byte entries: RSX local offset at +0, mip levels at +5, format at +6, width /
 * height at +0x18 / +0x1A), looked for from the font's E007 record `rec` on, as in RACiT.
 * Host pointer to a DXT5 page and its pitch, or NULL. (Both Nexus fonts keep their button
 * glyphs on DXT5 pages: 243c96e8 pages 1-3, a31bfeab pages 5-6; page 0 is DXT1 letters.) */
const uint8_t* font_page_at(uint32_t rec, int page, uint32_t* pitch, int* width = nullptr, int* height = nullptr, int* levels = nullptr)
{
    const uint32_t a0 = (rec + 255u) & ~255u, re = readable_end(a0);
    for (uint32_t a = a0, end = rec + 0x10000u; a < end; a += 16) {
        if (a + 0x30u > re) return nullptr;
        const uint8_t* h = vm_base + a;
        if (be32(h) != 0x49474857u || be32(h + 0x20) != 0x5200u) continue;   /* "IGHW", textures */
        const uint32_t n = be32(h + 0x28) & 0xFFFFu, e = a + be32(h + 0x24) + 32u * (uint32_t)page;
        if ((uint32_t)page >= n || !readable(e, 32)) return nullptr;
        const uint8_t* t = vm_base + e;
        const int w = be16(t + 0x18), hh = be16(t + 0x1A);
        if (t[6] != 0x88 || w < 8 || hh < 8) return nullptr;   /* DXT5 */
        const uint32_t ea = cellGcmResolveLocated(1, be32(t));
        *pitch = (uint32_t)w / 4u * 16u;
        if (!ea || !readable(ea, *pitch * (uint32_t)(hh / 4))) return nullptr;
        if (width) *width = w;
        if (height) *height = hh;
        if (levels) *levels = t[5] ? t[5] : 1;
        return vm_base + ea;
    }
    return nullptr;
}

/* Which picture a record holds: 0 its own (a), 1 its partner's (b), -1 neither. */
int holds(const uint8_t* r, uint16_t ax, uint16_t ay, uint16_t bx, uint16_t by)
{
    const uint16_t x = be16(r + 2), y = be16(r + 4);
    return x == ax && y == ay ? 0 : x == bx && y == by ? 1 : -1;
}

/* A font's E007 record at guest address `ea`, read against layout L. Returns 0
 * not that font (any more), else 1 + (L1/L2 traded) + 2 * (R1/R2 traded). */
int font_state_in(uint32_t ea, const Layout& L)
{
    const uint8_t* r = vm_base + ea;
    if (be16(r) != 0xE007 || be16(r + 16) != 0xE008 || be16(r + 64) != 0xE00B || be16(r + 80) != 0xE00C) return 0;
    for (int k : { 0, 16, 64, 80 }) if (r[k + 10] != L.w || r[k + 11] != L.h) return 0;
    const int l1 = holds(r, L.l1x, L.l1y, L.l2x, L.l2y), l2 = holds(r + 16, L.l2x, L.l2y, L.l1x, L.l1y);
    const int r1 = holds(r + 64, L.r1x, L.r1y, L.r2x, L.r2y), r2 = holds(r + 80, L.r2x, L.r2y, L.r1x, L.r1y);
    if (l1 < 0 || l1 != l2 || r1 < 0 || r1 != r2) return 0;
    return 1 + l1 + 2 * r1;
}

/* A font not in kLayouts (2026-11-18: the owner's vendor / upgrade screens kept
 * the PS3 R1/R2 pictures with DualSense Plus on; only one of the two known fonts
 * was ever found, scanned in the first minute only). Any E007/E008 ... E00B/E00C
 * block whose L1/L2 and R1/R2 pictures are the same size is taken, its pictures
 * as found (unswapped: nothing swaps a font before it is in s_font). */
bool font_layout_new(uint32_t ea, Layout* out)
{
    const uint8_t* r = vm_base + ea;
    if (be16(r) != 0xE007 || be16(r + 16) != 0xE008 || be16(r + 64) != 0xE00B || be16(r + 80) != 0xE00C) return false;
    for (const Layout& L : kLayouts) if (font_state_in(ea, L)) { *out = L; return true; }
    if (r[10] != r[26] || r[11] != r[27] || r[74] != r[90] || r[75] != r[91] || r[10] != r[74] || r[11] != r[75] || !r[10] || !r[11]) return false;
    Layout L = { be16(r + 2), be16(r + 4), be16(r + 18), be16(r + 20), be16(r + 66), be16(r + 68), be16(r + 82), be16(r + 84), r[10], r[11] };
    if ((L.l1x == L.l2x && L.l1y == L.l2y) || (L.r1x == L.r2x && L.r1y == L.r2y)) return false;
    *out = L; return true;
}

void swap_records(uint32_t a, uint32_t b)
{
    uint8_t t[14];
    memcpy(t, vm_base + a + 2, 14);
    memcpy(vm_base + a + 2, vm_base + b + 2, 14);
    memcpy(vm_base + b + 2, t, 14);
}

uint32_t s_font[16];
Layout s_lay[16];
int s_nfont;
int font_state(int i) { return font_state_in(s_font[i], s_lay[i]); }

#include "desktop_prompts.h"   /* the glyphs drawn as a controller's pictures (from RACiT) */

/* ---- The HUD pack's button pictures (2026-12-08) ----
 * Not every button the Nexus shows is a font glyph. The menus' button legends ("BACK" in the
 * inventory, the vendor's, ...) are text with "|img src='img://%s' {%d}|" in it, which the game
 * code fills from its token table (BACK -> key_circle, ENTER -> key_x, SQUARE -> key_square, ...),
 * and the in-world prompts use the same pictures: entries of the HUD texture pack
 * ba41d5ae0791cf45 (global_cached.psarc; IGHW texture table, 32-byte entries as the fonts': RSX
 * offset at +0, format at +6, width / height at +0x18 / +0x1A, pitch at +0x1E). Five are buttons,
 * linear DXT5 (format 0xA8), one level each: 52x52 white cross, circle, triangle and square, and the
 * 183x52 "R2 + square" (Kinetic Tether) listed between them. The scan finds the 183x52 entry; its
 * neighbours (8 entries either side) are told apart by an FNV-1a hash of the game's own bytes, so
 * nothing but those exact pictures is ever written. They are drawn as the pad's pictures with the
 * glyphs' code (desktop_make), each picture (or part: the tether's R2 badge, columns 3-84, and its
 * square, 131-182; the "+" stays) as one more glyph, and put back for a PlayStation pad. */
struct HudPart { unsigned key; int x, w; };   /* key: as the glyphs (E001 + key) */
const struct { uint32_t fnv; int w; const char* name; HudPart part[2]; int nparts; } kHudPics[] = {
    { 0x3F23287Eu, 52, "circle",   { { 0, 0, 52 } }, 1 },
    { 0x32F681DBu, 52, "square",   { { 1, 0, 52 } }, 1 },
    { 0xFAD0D0D8u, 52, "cross",    { { 2, 0, 52 } }, 1 },
    { 0xAF00B6FCu, 52, "triangle", { { 3, 0, 52 } }, 1 },
    { 0x0D9E42E6u, 183, "R2 + square", { { 11, 2, 84 }, { 1, 131, 52 } }, 2 },
};
const int kHudPicH = 52;
uint32_t hud_fnv(const uint8_t* p, size_t n)
{
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x01000193u;
    return h;
}
struct HudSlot { uint32_t entry, ea; int loc, pic; };
HudSlot s_hud_slot[8];
DesktopGlyph s_hud_glyph[8][2];
int s_hud_n;
uint32_t s_hud_cand[4];   /* the scan's 183x52 entries */
int s_hud_ncand;
/* Entry `e` as one of kHudPics (its index, -1 not), with its picture's guest address. */
int hud_identify(uint32_t e, uint32_t* ea_out, int* loc_out)
{
    if (!readable(e, 32)) return -1;
    const uint8_t* t = vm_base + e;
    if (t[6] != 0xA8 || be16(t + 0x1A) != kHudPicH) return -1;
    const int w = be16(t + 0x18), pitch = be16(t + 0x1E);
    if ((w != 52 || pitch != 208) && (w != 183 || pitch != 736)) return -1;
    for (int loc : { 1, 0 }) {   /* RSX local memory, else main memory */
        const uint32_t ea = cellGcmResolveLocated(loc, be32(t));
        if (!ea || !readable(ea, (uint32_t)pitch * 13u)) continue;
        const uint32_t h = hud_fnv(vm_base + ea, (size_t)pitch * 13u);
        for (int i = 0; i < (int)(sizeof kHudPics / sizeof *kHudPics); i++)
            if (kHudPics[i].fnv == h && kHudPics[i].w == w) { *ea_out = ea; *loc_out = loc; return i; }
    }
    return -1;
}
/* The pictures listed with a 183x52 entry the scan found, while they show the game's art. */
void hud_find(void)
{
    for (int c = 0; c < s_hud_ncand && !s_hud_n; c++) {
        int n = 0;
        for (int k = -8; k <= 8 && n < 8; k++) {
            const uint32_t e = s_hud_cand[c] + 32u * (uint32_t)k;
            uint32_t ea = 0; int loc = 0;
            const int pic = hud_identify(e, &ea, &loc);
            if (pic < 0) continue;
            s_hud_slot[n] = { e, ea, loc, pic };
            for (int j = 0; j < kHudPics[pic].nparts; j++) {
                DesktopGlyph& g = s_hud_glyph[n][j];
                const HudPart& pt = kHudPics[pic].part[j];
                g = {};
                g.rec = e; g.page = ea; g.pitch = (uint32_t)be16(vm_base + e + 0x1E);
                g.x = pt.x; g.y = 0; g.w = pt.w; g.h = kHudPicH;
                g.bx = g.x / 4; g.by = 0; g.cols = (g.x + g.w + 3) / 4 - g.bx; g.rows = (kHudPicH + 3) / 4;
                desktop_blocks(g, g.original, false);
            }
            fprintf(stderr, "[prompts] HUD picture \"%s\" at %08X (table entry %08X)%c", kHudPics[pic].name, ea, e, 10);
            n++;
        }
        s_hud_n = n;
    }
}
/* Each tick, as desktop_prompts does for the glyphs: drawn as the pad's pictures in mode 2, the
 * game's own otherwise; a picture whose memory holds neither any more is dropped (found again by
 * a later scan, from the game's art). */
void hud_pictures(int mode, int family)
{
    const bool draw = mode == 2;
    if (!s_hud_n) { if (draw) hud_find(); if (!s_hud_n) return; }
    for (int i = 0; i < s_hud_n; i++) {
        HudSlot& sl = s_hud_slot[i];
        const int np = kHudPics[sl.pic].nparts;
        const uint32_t bytes_all = (uint32_t)be16(vm_base + sl.entry + 0x1E) * 13u;
        if (!readable(sl.entry, 32) || vm_base[sl.entry + 6] != 0xA8 || be16(vm_base + sl.entry + 0x18) != kHudPics[sl.pic].w ||
            cellGcmResolveLocated(sl.loc, be32(vm_base + sl.entry)) != sl.ea || !readable(sl.ea, bytes_all)) {
            fprintf(stderr, "[prompts] HUD picture \"%s\" at %08X: gone (memory reused), dropped%c", kHudPics[sl.pic].name, sl.ea, 10);
            s_hud_n = 0; return;   /* all found again together */
        }
        for (int j = 0; j < np; j++) {
            DesktopGlyph& g = s_hud_glyph[i][j];
            char want[8] = ""; PromptStyle wst = kKeyStyle;
            const bool d = draw && controller_label(kHudPics[sl.pic].part[j].key, family, want, &wst);
            uint8_t present[8192]; desktop_blocks(g, present, false);
            const size_t bytes = (size_t)g.cols * g.rows * 16;
            const bool showing_keys = g.label[0] && !memcmp(present, g.keys, bytes), showing_orig = !memcmp(present, g.original, bytes);
            if (!showing_keys && !showing_orig) {
                fprintf(stderr, "[prompts] HUD picture \"%s\" at %08X: changed, dropped%c", kHudPics[sl.pic].name, sl.ea, 10);
                s_hud_n = 0; return;
            }
            if (d && (strcmp(g.label, want) || memcmp(g.style, wst.ink, 3) || g.style[3] != wst.round)) {
                desktop_make(g, want, wst);   /* from the game's art (g.original) */
                desktop_blocks(g, g.keys, true);
                char lt[16]; fprintf(stderr, "[prompts] HUD picture \"%s\" part %d: %s%c", kHudPics[sl.pic].name, j, label_text(want, lt), 10);
                continue;
            }
            if (d ? showing_orig : showing_keys) desktop_blocks(g, d ? g.keys : g.original, true);
        }
    }
}

bool prompt_check(void)
{
    static int c = -1;
    if (c < 0) { const char* e = getenv("RACACIT_PROMPT_CHECK"); c = e && *e == '1'; }
    return c != 0;
}

/* ---- The menus' key pictures, img://key_* (2026-12-08) ----
 * What the legends' "|img src='img://key_circle' {n}|" shows (the game's token table: BACK ->
 * key_circle, ENTER -> key_x, ...): uncompressed A8R8G8B8 entries of two texture packs that hold the
 * same art (3d85e1c8e5ec64cb in game, c54d015ce012f80f with the front end's, both global_cached.psarc):
 * the four face buttons and both sticks 64x64 swizzled (format 0x85, 7 levels), SELECT, START, the
 * shoulders, L3 / R3 and the d-pad linear (0xA5, one level). Each is told apart by an FNV-1a hash of
 * its level 0 as the game loaded it, found next to a 54x32 0xA5 entry the scan saw (the shoulders),
 * drawn as the pad's picture of the same button (controller_label, as the glyphs; pictures only:
 * a label without one leaves the game's), every level, and put back for a PlayStation pad. */
struct KeyPicId { uint32_t fnv; unsigned key; const char* name; };
const KeyPicId kKeyPics[] = {
    { 0x9496038Fu, 0, "key_circle" }, { 0x7249B82Cu, 1, "key_square" }, { 0x52C6AB2Cu, 2, "key_x" },
    { 0xB00941BFu, 3, "key_triangle" }, { 0x188BA9D3u, 4, "key_select" }, { 0xCC554D28u, 5, "key_start" },
    { 0x4401F5E1u, 6, "key_l1" }, { 0xC4AD0C0Eu, 7, "key_l2" }, { 0x89A4D7F1u, 8, "key_l3" },
    { 0xE02E6CCAu, 9, "key_lstick" }, { 0x2553132Fu, 10, "key_r1" }, { 0x8A41FED0u, 11, "key_r2" },
    { 0xC55FD1D7u, 12, "key_r3" }, { 0xF8F2130Bu, 13, "key_rstick" }, { 0xF39277D4u, 14, "key_up" },
    { 0x8D6D0CB4u, 15, "key_down" }, { 0xC0053AE9u, 16, "key_left" }, { 0x443B7ED1u, 17, "key_right" },
    { 0x18B4CE48u, 19, "key_dpad" },
};
struct KeyPic {
    uint32_t entry, ea; int loc, id, w, h, pitch, levels; bool swz;
    uint32_t bytes;            /* every level */
    uint8_t* orig; uint8_t* mine;
    char label[8];             /* what mine shows ("" none made) */
};
KeyPic s_keypic[48];
int s_nkeypic;
uint32_t s_key_cand[8];   /* the scan's 54x32 0xA5 entries */
int s_nkey_cand;
uint32_t morton2(int x, int y)
{
    uint32_t r = 0;
    for (int i = 0; i < 8; i++) r |= (uint32_t)((x >> i) & 1) << (2 * i) | (uint32_t)((y >> i) & 1) << (2 * i + 1);
    return r;
}
/* RGBA `w` x `h` (and its smaller levels, box-filtered) into picture `k`'s layout in `out`. */
void keypic_encode(const KeyPic& k, const uint8_t* rgba, uint8_t* out)
{
    static uint8_t lv[2][128 * 128 * 4];
    int w = k.w, h = k.h; uint32_t o = 0;
    memcpy(lv[0], rgba, (size_t)w * h * 4);
    for (int L = 0; L < k.levels; L++) {
        const uint8_t* src = lv[L & 1];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const uint8_t* q = src + ((size_t)y * w + x) * 4;
                uint8_t* d = out + o + (k.swz ? morton2(x, y) * 4u : (uint32_t)y * (uint32_t)k.pitch + 4u * (uint32_t)x);
                d[0] = q[3]; d[1] = q[0]; d[2] = q[1]; d[3] = q[2];   /* A8R8G8B8, big-endian */
            }
        o += k.swz ? (uint32_t)(w * h * 4) : (uint32_t)(k.pitch * h);
        if (L + 1 == k.levels) break;
        const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        uint8_t* dst = lv[(L + 1) & 1];
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                float acc[4] = {}, a = 0;
                for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {
                    const uint8_t* q = src + ((size_t)std::min(h - 1, 2 * y + dy) * w + std::min(w - 1, 2 * x + dx)) * 4;
                    for (int c = 0; c < 3; c++) acc[c] += q[c] * (q[3] / 255.f);
                    a += q[3] / 255.f;
                }
                uint8_t* d = dst + ((size_t)y * nw + x) * 4;
                for (int c = 0; c < 3; c++) d[c] = a > 0 ? (uint8_t)std::min(255.f, acc[c] / a + 0.5f) : 0;
                d[3] = (uint8_t)std::min(255.f, a / 4.f * 255.f + 0.5f);
            }
        w = nw; h = nh;
    }
}
/* Entry `e` as one of kKeyPics, while it holds the game's art. */
bool keypic_identify(uint32_t e, KeyPic* k)
{
    if (!readable(e, 32)) return false;
    const uint8_t* t = vm_base + e;
    const int fmt = t[6], w = be16(t + 0x18), h = be16(t + 0x1A), pitch = be16(t + 0x1E), levels = t[5] ? t[5] : 1;
    const bool swz = fmt == 0x85;
    if ((fmt != 0x85 && fmt != 0xA5) || w < 8 || h < 8 || w > 128 || h > 128 || levels > 8) return false;
    if (swz && (w != h || (w & (w - 1)))) return false;
    if (!swz && pitch != w * 4) return false;
    const uint32_t lvl0 = swz ? (uint32_t)(w * h * 4) : (uint32_t)(pitch * h);
    for (int loc : { 1, 0 }) {
        const uint32_t ea = cellGcmResolveLocated(loc, be32(t));
        if (!ea || !readable(ea, lvl0)) continue;
        const uint32_t hv = hud_fnv(vm_base + ea, lvl0);
        for (int i = 0; i < (int)(sizeof kKeyPics / sizeof *kKeyPics); i++) {
            if (kKeyPics[i].fnv != hv) continue;
            uint32_t bytes = 0;
            for (int L = 0, lw = w, lh = h; L < levels; L++, lw = std::max(1, lw / 2), lh = std::max(1, lh / 2))
                bytes += swz ? (uint32_t)(lw * lh * 4) : (uint32_t)(pitch * lh);
            if (!readable(ea, bytes)) return false;
            *k = {}; k->entry = e; k->ea = ea; k->loc = loc; k->id = i; k->w = w; k->h = h; k->pitch = pitch;
            k->levels = swz ? levels : 1; k->swz = swz;
            k->bytes = swz ? bytes : lvl0;
            return true;
        }
    }
    return false;
}
void keypic_drop(void)
{
    for (int i = 0; i < s_nkeypic; i++) { free(s_keypic[i].orig); free(s_keypic[i].mine); }
    s_nkeypic = 0;
}
void keypic_find(void)
{
    for (int c = 0; c < s_nkey_cand; c++)
        for (int d = -40; d <= 40 && s_nkeypic < 48; d++) {
            const uint32_t e = s_key_cand[c] + 32u * (uint32_t)d;
            bool dup = false;
            for (int i = 0; i < s_nkeypic; i++) dup |= s_keypic[i].entry == e;
            KeyPic k;
            if (dup || !keypic_identify(e, &k)) continue;
            k.orig = (uint8_t*)malloc(k.bytes); k.mine = (uint8_t*)malloc(k.bytes);
            if (!k.orig || !k.mine) { free(k.orig); free(k.mine); return; }
            memcpy(k.orig, vm_base + k.ea, k.bytes);
            s_keypic[s_nkeypic++] = k;
            fprintf(stderr, "[prompts] menu picture %s at %08X (%dx%d %s, table entry %08X)%c", kKeyPics[k.id].name, k.ea, k.w, k.h,
                    k.swz ? "swizzled" : "linear", e, 10);
        }
}
void key_pictures(int mode, int family)
{
    const bool draw = mode == 2;
    if (!s_nkeypic) { if (draw) keypic_find(); if (!s_nkeypic) return; }
    for (int i = 0; i < s_nkeypic; i++) {
        KeyPic& k = s_keypic[i];
        const uint8_t* t = vm_base + k.entry;
        if (!readable(k.entry, 32) || be16(t + 0x18) != k.w || be16(t + 0x1A) != k.h ||
            cellGcmResolveLocated(k.loc, be32(t)) != k.ea || !readable(k.ea, k.bytes)) {
            fprintf(stderr, "[prompts] menu picture %s at %08X: gone (memory reused), all dropped%c", kKeyPics[k.id].name, k.ea, 10);
            keypic_drop(); return;   /* found again together, from the game's art */
        }
        uint8_t* tex = vm_base + k.ea;
        const bool showing_mine = k.label[0] && !memcmp(tex, k.mine, k.bytes), showing_orig = !memcmp(tex, k.orig, k.bytes);
        if (!showing_mine && !showing_orig) {
            fprintf(stderr, "[prompts] menu picture %s at %08X: changed, all dropped%c", kKeyPics[k.id].name, k.ea, 10);
            keypic_drop(); return;
        }
        char want[8] = ""; PromptStyle st = kKeyStyle;
        const bool d = draw && controller_label(kKeyPics[k.id].key, family, want, &st) && label_icon(want) >= 0;
        if (d && strcmp(k.label, want)) {
            static uint8_t rgba[128 * 128 * 4];
            icon_rgba(label_icon(want), k.w, k.h, rgba);
            keypic_encode(k, rgba, k.mine);
            snprintf(k.label, sizeof k.label, "%s", want);
            memcpy(tex, k.mine, k.bytes);
            char lt[16]; fprintf(stderr, "[prompts] menu picture %s: %s%c", kKeyPics[k.id].name, label_text(want, lt), 10);
            continue;
        }
        if (d ? showing_orig : showing_mine) memcpy(tex, d ? k.mine : k.orig, k.bytes);
    }
}

#if defined(__aarch64__)
#include "prompt_prefilter.h"   /* scan_nothing_here: four 16-byte steps at once */
#endif
/* Every committed page of guest memory, 16-byte steps (one VirtualQuery per
 * region: RACiT v75 froze up to 9 s on per-address queries). */
void scan(void)
{
    const unsigned long long t0 = GetTickCount64();
    int n = s_nfont;   /* keep the fonts already followed (their state is known) */
    uint32_t cand[4]; int ncand = 0;
    uint32_t kcand[8]; int nkey = 0;
    for (uint32_t a = 0x10000u; a < 0x40000000u; ) {
#if defined(__linux__)
        uint32_t end = a;
        while (end < 0x40000000u && page_ok(end >> 16)) end += 0x10000u;
        if (end == a) { a += 0x10000u; continue; }
#else
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(vm_base + a, &mbi, sizeof mbi)) break;
        uint32_t end = (uint32_t)((uint8_t*)mbi.BaseAddress + mbi.RegionSize - vm_base);
        if (end > 0x40000000u || end <= a) end = 0x40000000u;
        if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && end - a >= 96)
#endif
            for (uint32_t p = (a + 15u) & ~15u; p + 96 <= end; p += 16) {
#if defined(__aarch64__)
                /* 2026-12-28: the search is every 5 s for the whole session, and byte by byte it took ~660 ms of a
                 * small core on the Thor (~13 % of it): 64 bytes that hold none of the first bytes looked for go by at once. */
                if (!(p & 63u)) { while (p + 64u + 96u <= end && scan_nothing_here(vm_base + p)) p += 64u; }
#endif
                const uint8_t* q = vm_base + p;
                if (q[6] == 0xA8 && q[0x18] == 0 && q[0x19] == 183 && q[0x1A] == 0 && q[0x1B] == 52 && q[0x1E] == 0x02 && q[0x1F] == 0xE0 &&
                    ncand < 4) cand[ncand++] = p;   /* the HUD pack's "R2 + square" entry (hud_find) */
                if (q[6] == 0xA5 && q[0x18] == 0 && q[0x19] == 54 && q[0x1A] == 0 && q[0x1B] == 32 && q[0x1E] == 0 && q[0x1F] == 216 &&
                    nkey < 8) kcand[nkey++] = p;   /* a menu key pack's shoulder picture (keypic_find) */
                if (q[0] != 0xE0 || q[1] != 0x07 || q[16] != 0xE0 || q[17] != 0x08) continue;
                int dup = 0;
                for (int i = 0; i < n; i++) dup |= s_font[i] == p;
                Layout L;
                if (!dup && n < 16 && font_layout_new(p, &L)) {
                    s_font[n] = p; s_lay[n] = L; n++;
                    fprintf(stderr, "[prompts] button glyphs at %08X (L1 %ux%u)%c", p, L.w, L.h, 10);
                } else if (!dup && prompt_check()) {
                    /* RACACIT_PROMPT_CHECK=1: an E007/E008 pair not taken, once per address. */
                    static uint32_t told[64]; static unsigned ntold; bool seen = false;
                    for (unsigned i = 0; i < ntold; i++) seen |= told[i] == p;
                    if (!seen && ntold < 64) {
                        told[ntold++] = p;
                        fprintf(stderr, "[prompt-check] E007/E008 at %08X not taken: %04X %04X %04X %04X, sizes %ux%u %ux%u %ux%u %ux%u%c", p,
                                be16(q), be16(q + 16), be16(q + 64), be16(q + 80), q[10], q[11], q[26], q[27], q[74], q[75], q[90], q[91], 10);
                    }
                }
            }
        a = end;
    }
    if (n != s_nfont) fprintf(stderr, "[prompts] button glyphs found in %d font(s) (scan %llu ms)%c", n, GetTickCount64() - t0, 10);
    s_nfont = n;
    memcpy(s_hud_cand, cand, sizeof cand); s_hud_ncand = ncand;   /* read on this thread only */
    memcpy(s_key_cand, kcand, sizeof kcand); s_nkey_cand = nkey;
}

#if defined(__ANDROID__)
}  // namespace
extern "C" void racacit_background_thread(const char* name);   /* android_host.inc: the small cores, low priority */
namespace {
#endif
DWORD WINAPI prompts_thread(LPVOID)
{
#if defined(__ANDROID__)
    racacit_background_thread("button prompts");
#endif
    /* The fonts are global (loaded at boot, kept): a few scans while the game
     * starts, never during play. The layout is followed every 50 ms. */
    /* Every 5 s for the whole session (a scan is ~16 ms on this thread): fonts
     * a screen loads later (vendor, upgrades) are found too. */
    unsigned t = 0, last_layout = ~0u, ms = 0;
    for (;; Sleep(50), ms += 50) {
        if (ms >= 1000) { ms = 0; t++; if (t % 5 == 0) scan(); }
        static int force = -2;
        if (force == -2) { const char* e = getenv("RACACIT_PROMPT_LAYOUT"); force = e && *e ? atoi(e) : -1; }
        /* An Xbox-style or Switch pad: the glyphs drawn as its own pictures (mode 2), the
         * records left as the PS3 has them (the pictures name what presses each button,
         * Fire on R2 included). A PlayStation pad: the game's pictures, swapped below. */
        const int family = g_racacit_pad_family == 1 || g_racacit_pad_family == 2 ? g_racacit_pad_family : 0;
        s_prompt_mode = family ? 2 : 0; s_prompt_family = family;
        const bool drawn = s_prompt_mode != 0;
        const int layout = drawn ? 0 : force >= 0 ? force : g_racacit_pad_layout;
        /* R1 <-> R2 with the layout swapped (R2 fires); L1 <-> L2 only while
         * the quick select ring is open, where L2 / R2 page (cellPad.c). */
        const int want_r = layout != 0, want_l = layout != 0 && g_racacit_ctx_quickselect;
        if (!drawn && desktop_count) desktop_prompts(0);   /* the game's pictures back (nothing to do if none was drawn) */
        for (int i = 0; i < s_nfont; i++) {
            const int st = font_state(i);
            if (!st) { --s_nfont; s_font[i] = s_font[s_nfont]; s_lay[i] = s_lay[s_nfont]; i--; continue; }   /* memory reused */
            const int has_l = (st - 1) & 1, has_r = ((st - 1) >> 1) & 1;
            if (has_l != want_l) swap_records(s_font[i], s_font[i] + 16);        /* L1 <-> L2 */
            if (has_r != want_r) swap_records(s_font[i] + 64, s_font[i] + 80);   /* R1 <-> R2 */
        }
        if (drawn) desktop_prompts(s_prompt_mode, family);
        hud_pictures(s_prompt_mode, family);   /* the in-world prompts */
        if ((ms / 50) % 5 == 0) key_pictures(s_prompt_mode, family);   /* the menus' legends, every 250 ms */
        if (s_nfont && (unsigned)layout != last_layout) {
            fprintf(stderr, "[prompts] controller layout %d: shoulder buttons in the text %s%c", layout,
                    want_r ? "R1<->R2 (L1<->L2 while quick select is open)" : "as the PS3 layout", 10);
            last_layout = (unsigned)layout;
        }
    }
    return 0;
}

}  // namespace

extern "C" void racacit_prompts_start(void)
{
    const char* e = getenv("RACACIT_PROMPT_SWAP");
    if (e && *e == '0') return;
    CreateThread(NULL, 0, prompts_thread, NULL, 0, NULL);
}
