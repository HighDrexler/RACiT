/*
 * Button prompts in the glyphs of the pad the player holds (Xbox, PS4, PS5,
 * Switch, keyboard), in place of the DualShock 3's.
 *
 * The game's text draws a button as a private-use character U+E001..U+E012
 * (circle, square, cross, triangle, SELECT, START, L1, L2, L3, L stick, R1, R2,
 * R3, R stick, D-pad down/up/right/left), taken from one 256x256 DXT5 atlas with
 * a mip chain: /built/fonts/rcf_scea/font.tp, record 3. The
 * glyphs' rectangles come from font.dat in texels, so a larger atlas drawn at
 * the same rectangles is only sharper.
 *
 * The renderer asks the port about every texture it uploads
 * (rsx_draw_engine_set_texture_standin). For that atlas -- recognised by the
 * FNV-1a 64 of its first mip's bytes -- the answer is another atlas
 * (src/res/prompts/<set>.png, 1024x1024, drawn by tools/prompt_atlas.py, built
 * in as gen/prompts_data.h) averaged down to 1x/2x/4x the game's size
 * according to RSX_SCALE, as one uncompressed level (the game's mips are
 * dropped: at one level a 4x atlas shown smaller than its size aliases a
 * little, hence the scale step).
 *
 *   TOD_PROMPTS = auto (default: player 1's pad; the keyboard's keys when no
 *                 pad is plugged in or the keyboard was touched last)
 *               | ps3 (the game's own art) | ps4 | ps5 | xbox | switch | keyboard
 *   TOD_PROMPTS_CYCLE=<seconds>  step through every set, to look at them
 *
 * RACiT 12/11: the HUD's own button sprites too (hud.tp records 98 = L1 and
 * 187 = R1, 48x44; 103..106 = circle/cross/square/triangle, 64x64), each
 * recognised by its own hash and drawn from the same set's atlas cell (see
 * kHud below). Not done: the pad pictures (hud.tp records 99..102 and 175, a
 * DualShock 3 for the motion minigames).
 */
#include <algorithm>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>
#include <zlib.h>
#include "rsx_draw_engine.h"
#include "cellPad.h"
#include "prompts_data.h"   /* gen/: kPromptPng_<set>, from src/res/prompts */
#include "win32_compat.h"
#include "input/key_bindings.h"

namespace {

/* font.tp record 3: 256x256 CELL_GCM_TEXTURE_COMPRESSED_DXT45 (0x88), mip chain. */
const uint32_t kAtlasW = 256, kAtlasH = 256, kMip0Bytes = 256 * 256;   /* DXT5: 1 byte a texel */
/* FNV-1a 64 of the first mip's 65536 bytes, taken from the disc's
 * /built/fonts/rcf_scea/font.tp (global_cached.psarc entry 1132) at 0x6D680
 * (0x80 + font.tph record 3's offset 448000). Its SHA-1 was
 * 2f1bacd682cbdf5bef46525281372af8c91b5d6d. */
const uint64_t kAtlasHash = 0xCAE974B95105F38Full;
const uint32_t kMasterScale = 4;   /* the PNGs: 1024x1024 */

enum Set { kOriginal, kPs4, kPs5, kXbox, kSwitch, kKeyboard, kSets };
const struct {
    const char* value;   /* TOD_PROMPTS */
    const char* name;
    const unsigned char* png;
    size_t png_bytes;
} kSet[kSets] = {
    { "ps3", "PlayStation 3", nullptr, 0 },
    { "ps4", "PlayStation 4", kPromptPng_ps4, sizeof kPromptPng_ps4 },
    { "ps5", "PlayStation 5", kPromptPng_ps5, sizeof kPromptPng_ps5 },
    { "xbox", "Xbox", kPromptPng_xbox, sizeof kPromptPng_xbox },
    { "switch", "Nintendo Switch", kPromptPng_switch, sizeof kPromptPng_switch },
    { "keyboard", "keyboard", kPromptPng_keyboard, sizeof kPromptPng_keyboard },
};

std::atomic<int> s_set{ kOriginal };
std::atomic<int> s_scale{ 1 };   /* 1, 2 or 4 times the game's atlas */
std::mutex s_mu;                 /* the pixels below */
std::vector<uint8_t> s_master[kSets];
bool s_bad[kSets];
std::vector<uint8_t> s_texels[kSets][3];   /* guest A8R8G8B8 at 1x, 2x, 4x: made once, never moved */

uint64_t fnv1a64(const uint8_t* p, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* ---- issue #21: the keyboard set shows the keys as bound (KEY_* in tod.ini / the F1 page), not only the defaults ----
 * The keyboard PNG (tools/prompt_atlas.py) has the default keys printed on its key caps. Here, for every button bound to another
 * key, the cap's face is painted again in its own colour and the key's name written on it (Segoe UI Bold, shrunk to fit), with the
 * geometry prompt_atlas.py uses (keycap(): rim, face inset e = min(2.6, w/6), text centre raised e/2). Applied to a copy of the
 * master; the atlas is rebuilt when a binding changes (poll_once). TOD_PROMPTS_KEYS=0 keeps the printed defaults. */
struct Cap { int action; uint32_t cp; float x0, y0, x1, y1, size; };
const float kFaceRgb[3] = { 70, 73, 80 };

void cap_rect(uint32_t cp, int kind, float* x0, float* y0, float* x1, float* y1, float* size)
{
    static const struct { uint32_t cp; float x, y, w, h; } R[] = {
        { 0xE001, 116, 91, 52, 52 }, { 0xE002, 172, 91, 52, 52 }, { 0xE003, 4, 147, 52, 52 }, { 0xE004, 60, 147, 52, 52 },
        { 0xE005, 4, 39, 52, 39 }, { 0xE006, 60, 39, 52, 39 }, { 0xE007, 4, 4, 52, 31 }, { 0xE008, 60, 4, 52, 31 },
        { 0xE00B, 116, 4, 52, 31 }, { 0xE00C, 172, 4, 52, 31 } };
    for (const auto& r : R) {
        if (r.cp != cp) continue;
        if (kind == 0) { *x0 = r.x + 2.5f; *y0 = r.y + 2.5f; *x1 = r.x + r.w - 2.5f; *y1 = r.y + r.h - 2.5f; *size = 24; }   /* face */
        else if (kind == 1) { *x0 = r.x + 2 + 8; *y0 = r.y + 2; *x1 = r.x + r.w - 2 - 8; *y1 = r.y + r.h - 2; *size = 17; }  /* L/R */
        else { const float cy = r.y + r.h / 2; *x0 = r.x + 2; *y0 = cy - 12.5f; *x1 = r.x + r.w - 2; *y1 = cy + 12.5f; *size = 15; }
        return;
    }
}

std::string cap_label(int vk)
{
    std::string n = kb::key_name(vk);
    if (n == "MouseLeft") return "LMB";
    if (n == "MouseRight") return "RMB";
    if (n == "MouseMiddle") return "MMB";
    if (n == "Mouse4") return "M4";
    if (n == "Mouse5") return "M5";
    if (n == "Backspace") return "Bksp";
    if (n == "PageUp") return "PgUp";
    if (n == "PageDown") return "PgDn";
    if (n == "CapsLock") return "Caps";
    if (n == "LShift" || n == "RShift") return "Shift";
    if (n == "LCtrl" || n == "RCtrl") return "Ctrl";
    if (n == "LAlt" || n == "RAlt") return "Alt";
    return n;
}

/* Text coverage (0..255) of `label` in Segoe UI Bold at `px` pixels, its ink box cropped; w/h out. */
std::vector<uint8_t> text_cov(const std::string& label, int px, int* w, int* h)
{
    const int W = 1024, H = 256;
    std::vector<uint8_t> cov;
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    *w = *h = 0;
    if (dc && bm && bits && f) {
        HGDIOBJ ob = SelectObject(dc, bm), of = SelectObject(dc, f);
        memset(bits, 0, (size_t)W * H * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        std::wstring ws(label.begin(), label.end());
        TextOutW(dc, 16, 16, ws.c_str(), (int)ws.size());
        GdiFlush();
        const uint8_t* b = (const uint8_t*)bits;
        int lx = W, ly = H, hx = -1, hy = -1;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                if (b[((size_t)y * W + x) * 4 + 1]) { if (x < lx) lx = x; if (x > hx) hx = x; if (y < ly) ly = y; if (y > hy) hy = y; }
        if (hx >= lx) {
            *w = hx - lx + 1; *h = hy - ly + 1;
            cov.resize((size_t)*w * *h);
            for (int y = 0; y < *h; y++)
                for (int x = 0; x < *w; x++) cov[(size_t)y * *w + x] = b[((size_t)(ly + y) * W + lx + x) * 4 + 1];
        }
        SelectObject(dc, of); SelectObject(dc, ob);
    }
    if (f) DeleteObject(f);
    if (bm) DeleteObject(bm);
    if (dc) DeleteDC(dc);
    return cov;
}

/* Paints a key cap's face again and writes `label` on it, on the RGBA master (kMasterScale x the atlas). */
void relabel_cap(std::vector<uint8_t>& m, float x0, float y0, float x1, float y1, float size, const std::string& label)
{
    const float Z = (float)kMasterScale, wd = x1 - x0, e = wd / 6 < 2.6f ? wd / 6 : 2.6f, rad = (wd / 6 < 3 ? wd / 6 : 3) * Z;
    const float fx0 = (x0 + e) * Z, fy0 = (y0 + e * 0.8f) * Z, fx1 = (x1 - e) * Z, fy1 = (y1 - e * 1.6f) * Z;
    const uint32_t mw = kAtlasW * kMasterScale;
    for (int y = (int)fy0; y < (int)fy1; y++)
        for (int x = (int)fx0; x < (int)fx1; x++) {
            /* inside the rounded rectangle, with a one-pixel soft edge */
            const float cx = x + 0.5f < fx0 + rad ? fx0 + rad : (x + 0.5f > fx1 - rad ? fx1 - rad : x + 0.5f);
            const float cy = y + 0.5f < fy0 + rad ? fy0 + rad : (y + 0.5f > fy1 - rad ? fy1 - rad : y + 0.5f);
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy) - rad;
            float a = d <= -1.0f ? 1.0f : (d >= 0.0f ? 0.0f : -d);
            if (a <= 0.0f) continue;
            uint8_t* p = &m[((size_t)y * mw + x) * 4];
            for (int c = 0; c < 3; c++) p[c] = (uint8_t)(p[c] * (1 - a) + kFaceRgb[c] * a + 0.5f);
        }
    const float fit = (wd - 2 * e - 1.5f) * Z, tcx = (x0 + x1) / 2 * Z, tcy = ((y0 + y1) / 2 - e * 0.5f) * Z;
    int px = (int)(size * Z), tw = 0, th = 0;
    std::vector<uint8_t> cov = text_cov(label, px, &tw, &th);
    if (tw > fit && tw > 0) { px = (int)(px * fit / tw); if (px < 16) px = 16; cov = text_cov(label, px, &tw, &th); }
    const int ox = (int)(tcx - tw / 2.0f + 0.5f), oy = (int)(tcy - th / 2.0f + 0.5f);
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++) {
            const int X = ox + x, Y = oy + y;
            if (X < 0 || Y < 0 || X >= (int)mw || Y >= (int)(kAtlasH * kMasterScale)) continue;
            const float a = cov[(size_t)y * tw + x] / 255.0f;
            if (a <= 0) continue;
            uint8_t* p = &m[((size_t)Y * mw + X) * 4];
            for (int c = 0; c < 3; c++) p[c] = (uint8_t)(p[c] * (1 - a) + 255 * a + 0.5f);
        }
}

/* RACiT 12/20: the keys drawn into src/res/prompts/keyboard.png (the layout before 12/20: Z X A S, Q W 1 2, Enter, Tab).
 * The defaults are now A Crack in Time's (key_bindings.cpp), so a cap is redrawn wherever the key shown differs from
 * the picture's, not from the default. */
int baked_vk(int a)
{
    switch (a) {
    case kb::CROSS: return 'Z'; case kb::CIRCLE: return 'X'; case kb::SQUARE: return 'A'; case kb::TRIANGLE: return 'S';
    case kb::L1: return 'Q'; case kb::R1: return 'W'; case kb::L2: return '1'; case kb::R2: return '2';
    case kb::START: return VK_RETURN; case kb::SELECT: return VK_TAB;
    default: return 0;
    }
}
/* The key a prompt names: with the mouse camera on, a mouse button bound to the action wins (R1 = LMB, L1 = RMB, as
 * the player fires and aims with the mouse); else the action's key. */
int shown_vk(int a)
{
    const char* e = getenv("TOD_MOUSE");
    const bool mouse = (e && *e) ? atoi(e) != 0 : kb::kMouseDefaultOn;
    if (mouse) {
        static const int kMvk[3] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON };
        for (int m = kb::M_LEFT; m <= kb::M_MIDDLE; m++) if (kb::mouse_get(m) == a) return kMvk[m];
    }
    return kb::get(a);
}

/* The bindings the keyboard atlas shows ("" = the picture as drawn, or TOD_PROMPTS_KEYS=0). */
std::string keys_signature()
{
    const char* e = getenv("TOD_PROMPTS_KEYS");
    if (e && e[0] == '0') return "";
    std::string sig;
    static const int A[] = { kb::CROSS, kb::CIRCLE, kb::SQUARE, kb::TRIANGLE, kb::L1, kb::R1, kb::L2, kb::R2, kb::START, kb::SELECT };
    for (int a : A) {
        const int vk = shown_vk(a);
        if (vk && vk != baked_vk(a)) { sig += std::to_string(a) + ":" + std::to_string(vk) + ";"; }
    }
    return sig;
}
std::string s_kb_sig;                      /* what s_texels[kKeyboard] was made with; under s_mu */

/* RACiT: the prompts follow the shoulder swaps, as in A Crack in Time's DualSense Plus ("Fire on R2 with prompts to
 * match"). Bit 0: the game's R1 is on the right trigger -- a DualSense with the DualSense Plus mod and TOD_DS_FIRE_R2
 * on, or TOD_PAD_SWAP_R1R2=1 (any pad); bit 1: TOD_PAD_SWAP_L1L2=1. The R1 / R2 (L1 / L2) cells of the atlas trade
 * places, so the game's "R1" shows the trigger. The keyboard set is not swapped (its keys are bound per button), nor the
 * PS3 set (the game's own atlas). */
int s_swap;                                /* what every s_texels was made with; under s_mu */
int swap_state()
{
    const char* r = getenv("TOD_PAD_SWAP_R1R2");
    const char* l = getenv("TOD_PAD_SWAP_L1L2");
    const char* f = getenv("TOD_DS_FIRE_R2");
    const bool ds_r2 = cellPad_host_ds_present(0) && !(f && f[0] == '0');
    return ((r && r[0] == '1') || ds_r2 ? 1 : 0) | (l && l[0] == '1' ? 2 : 0);
}
void swap_cells(std::vector<uint8_t>& m, int sw)
{
    static const struct { uint32_t ax, bx, y, w, h; } P[2] = { { 116, 172, 4, 52, 31 }, { 4, 60, 4, 52, 31 } };   /* cap_rect */
    const uint32_t Z = kMasterScale, mw = kAtlasW * kMasterScale;
    for (int k = 0; k < 2; k++) {
        if (!(sw & (1 << k))) continue;
        for (uint32_t y = P[k].y * Z; y < (P[k].y + P[k].h) * Z; y++)
            std::swap_ranges(m.begin() + ((size_t)y * mw + P[k].ax * Z) * 4, m.begin() + ((size_t)y * mw + (P[k].ax + P[k].w) * Z) * 4,
                             m.begin() + ((size_t)y * mw + P[k].bx * Z) * 4);
    }
}
std::vector<std::vector<uint8_t>> s_retired;   /* atlases replaced after a rebinding: kept (the renderer may still read one) */

void apply_keys(std::vector<uint8_t>& m, const std::string& sig)
{
    static const struct { int action; uint32_t cp; int kind; } C[] = {
        { kb::CIRCLE, 0xE001, 0 }, { kb::SQUARE, 0xE002, 0 }, { kb::CROSS, 0xE003, 0 }, { kb::TRIANGLE, 0xE004, 0 },
        { kb::L1, 0xE007, 1 }, { kb::L2, 0xE008, 1 }, { kb::R1, 0xE00B, 1 }, { kb::R2, 0xE00C, 1 },
        { kb::START, 0xE006, 2 }, { kb::SELECT, 0xE005, 2 } };
    if (sig.empty()) return;
    for (const auto& c : C) {
        const int vk = shown_vk(c.action);
        if (!vk || vk == baked_vk(c.action)) continue;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0, size = 0;
        cap_rect(c.cp, c.kind, &x0, &y0, &x1, &y1, &size);
        relabel_cap(m, x0, y0, x1, y1, size, cap_label(vk));
    }
    fprintf(stderr, "[prompts] keyboard prompts follow the bindings (%s)\n", sig.c_str());
}

/* An 8-bit RGBA, non-interlaced PNG (what tools/prompt_atlas.py writes). */
bool png_rgba(const uint8_t* p, size_t n, std::vector<uint8_t>& out, uint32_t& w, uint32_t& h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    if (n < 8 || memcmp(p, sig, 8)) return false;
    std::vector<uint8_t> idat;
    w = h = 0;
    for (size_t o = 8; o + 12 <= n;) {
        const uint32_t len = be32(p + o);
        const uint8_t* type = p + o + 4;
        const uint8_t* data = p + o + 8;
        if (len > n - o - 12) return false;
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(data);
            h = be32(data + 4);
            if (data[8] != 8 || data[9] != 6 || data[12] != 0) return false;   /* depth, colour type, interlace */
        } else if (!memcmp(type, "IDAT", 4)) {
            idat.insert(idat.end(), data, data + len);
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        o += 12 + (size_t)len;
    }
    if (!w || !h || w > 4096 || h > 4096) return false;
    const size_t stride = (size_t)w * 4;
    std::vector<uint8_t> raw((stride + 1) * h);
    uLongf got = (uLongf)raw.size();
    if (uncompress(raw.data(), &got, idat.data(), (uLong)idat.size()) != Z_OK || got != raw.size()) return false;
    out.assign(stride * h, 0);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* src = raw.data() + (stride + 1) * y;
        uint8_t* row = out.data() + stride * y;
        const uint8_t* up = y ? row - stride : nullptr;
        const int filter = *src++;
        for (size_t x = 0; x < stride; x++) {
            const int a = x >= 4 ? row[x - 4] : 0, b = up ? up[x] : 0, c = (up && x >= 4) ? up[x - 4] : 0;
            int pred = 0;
            switch (filter) {
            case 1: pred = a; break;
            case 2: pred = b; break;
            case 3: pred = (a + b) / 2; break;
            case 4: {
                const int q = a + b - c, pa = abs(q - a), pb = abs(q - b), pc = abs(q - c);
                pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                break;
            }
            default: break;
            }
            row[x] = (uint8_t)(src[x] + pred);
        }
    }
    return true;
}

/* The set's atlas at 1, 2 or 4 times the game's, as guest A8R8G8B8 texels
 * (bytes A,R,G,B in memory order): the master averaged down with its alpha
 * weighted in; a texel with nothing opaque under it keeps the plain average,
 * the edge colour the PNG carries there for bilinear taps. Under s_mu. */
const std::vector<uint8_t>* texels(int set, uint32_t scale)
{
    const int slot = scale >= 4 ? 2 : scale >= 2 ? 1 : 0;
    std::vector<uint8_t>& out = s_texels[set][slot];
    if (!out.empty()) return &out;
    if (s_bad[set]) return nullptr;
    std::vector<uint8_t>& m = s_master[set];
    if (m.empty()) {
        uint32_t w = 0, h = 0;
        if (!kSet[set].png || !png_rgba(kSet[set].png, kSet[set].png_bytes, m, w, h) ||
            w != kAtlasW * kMasterScale || h != kAtlasH * kMasterScale) {
            fprintf(stderr, "[prompts] the %s atlas does not decode\n", kSet[set].name);
            m.clear();
            s_bad[set] = true;
            return nullptr;
        }
    }
    std::vector<uint8_t> km;   /* issue #21: the keyboard master with the rebound keys written on */
    if (set == kKeyboard) { const std::string sig = keys_signature(); if (!sig.empty()) { km = m; apply_keys(km, sig); } s_kb_sig = sig; }
    else if (s_swap) { km = m; swap_cells(km, s_swap); }   /* RACiT: the shoulder swaps */
    const std::vector<uint8_t>& src_m = km.empty() ? m : km;
    const uint32_t f = kMasterScale >> slot;   /* master texels per texel, each way */
    const uint32_t w = kAtlasW * kMasterScale / f, h = kAtlasH * kMasterScale / f, mw = kAtlasW * kMasterScale;
    out.resize((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t sa = 0, pr = 0, pg = 0, pb = 0, r = 0, g = 0, b = 0;
            for (uint32_t j = 0; j < f; j++)
                for (uint32_t i = 0; i < f; i++) {
                    const uint8_t* s = &src_m[((size_t)(y * f + j) * mw + (x * f + i)) * 4];
                    sa += s[3];
                    pr += s[0] * s[3];
                    pg += s[1] * s[3];
                    pb += s[2] * s[3];
                    r += s[0];
                    g += s[1];
                    b += s[2];
                }
            uint8_t* d = &out[((size_t)y * w + x) * 4];
            d[0] = (uint8_t)(sa / (f * f));
            d[1] = (uint8_t)(sa ? pr / sa : r / (f * f));
            d[2] = (uint8_t)(sa ? pg / sa : g / (f * f));
            d[3] = (uint8_t)(sa ? pb / sa : b / (f * f));
        }
    return &out;
}

/* RACiT 12/11: the HUD's own button sprites (/processed/texpacks/hud.tp, global_cached.psarc entries 38/39): the L1 and
 * R1 tabs (records 98 and 187: 48x44, DXT5, one level) and the four round face buttons (103..106: 64x64, DXT5, mips),
 * each recognised by the FNV-1a 64 of its first mip (taken from the disc's hud.tp at 0x80 + the record's offset) and
 * drawn from the same set's atlas cell, fitted into the sprite. The PS4 and PS5 sets keep the game's round buttons (the
 * same four symbols) and redraw a tab only when a shoulder swap puts another button there ("our extended controller
 * support / button prompts in respective areas of the game", owner, 11/12). */
struct HudSprite { uint64_t hash; uint32_t w, h, gx, gy, gw, gh; int face; int swap_bit; const char* what; };
const HudSprite kHud[] = {
    { 0x59BAED1F31EC4637ull, 48, 44,   4,   4, 52, 31, 0, 2, "L1" },         /* record 98,  atlas U+E007 */
    { 0x3804A4D5F4AF795Full, 48, 44, 116,   4, 52, 31, 0, 1, "R1" },         /* record 187, atlas U+E00B */
    { 0x1B78B72429BFE12Cull, 64, 64, 116,  91, 52, 52, 1, 0, "circle" },     /* record 103, atlas U+E001 */
    { 0xA307CACE167BEA0Aull, 64, 64,   4, 147, 52, 52, 1, 0, "cross" },      /* record 104, atlas U+E003 */
    { 0x137760311876CC58ull, 64, 64, 172,  91, 52, 52, 1, 0, "square" },     /* record 105, atlas U+E002 */
    { 0x99EB8AF8FAAD93CEull, 64, 64,  60, 147, 52, 52, 1, 0, "triangle" },   /* record 106, atlas U+E004 */
};
const int kHudN = (int)(sizeof kHud / sizeof kHud[0]);
std::vector<uint8_t> s_hud[kSets][kHudN][3];   /* guest A8R8G8B8 at 1x/2x/4x the sprite; under s_mu, retired, never freed in use */
void retire_hud(int set)
{
    for (int i = 0; i < kHudN; i++)
        for (auto& t : s_hud[set][i]) if (!t.empty()) { s_retired.push_back(std::move(t)); t.clear(); }
}
/* The set's master as its atlas is drawn (the keyboard's rebound keys, the shoulder swaps), into `km` when it differs. */
const std::vector<uint8_t>& master_as_drawn(int set, std::vector<uint8_t>& km)
{
    const std::vector<uint8_t>& m = s_master[set];
    if (set == kKeyboard) { if (!s_kb_sig.empty()) { km = m; apply_keys(km, s_kb_sig); } }
    else if (s_swap) { km = m; swap_cells(km, s_swap); }
    return km.empty() ? m : km;
}
/* One sprite of `set` at `scale`, as guest A8R8G8B8 (A,R,G,B bytes): the atlas cell fitted into the sprite with a 4%
 * margin, each texel an alpha-weighted average of up to 4x4 bilinear taps of the master. Under s_mu. */
const std::vector<uint8_t>* hud_texels(int set, int k, uint32_t scale)
{
    const int slot = scale >= 4 ? 2 : scale >= 2 ? 1 : 0;
    std::vector<uint8_t>& out = s_hud[set][k][slot];
    if (!out.empty()) return &out;
    if (!texels(set, 1)) return nullptr;   /* decodes the master (and keeps s_kb_sig current) */
    std::vector<uint8_t> km;
    const std::vector<uint8_t>& M = master_as_drawn(set, km);
    const HudSprite& S = kHud[k];
    const int mw = (int)(kAtlasW * kMasterScale), Z = (int)kMasterScale;
    const float gx = (float)(S.gx * Z), gy = (float)(S.gy * Z), gw = (float)(S.gw * Z), gh = (float)(S.gh * Z);
    const uint32_t s1 = 1u << slot, tw = S.w * s1, th = S.h * s1;
    const float fit = (std::min)(tw * 0.92f / gw, th * 0.92f / gh);   /* target texels per master texel */
    const float ox = (tw - gw * fit) / 2, oy = (th - gh * fit) / 2;
    const int n = (std::max)(1, (std::min)(4, (int)ceilf(1.0f / fit)));
    auto tap = [&](float u, float v, float* acc) {   /* bilinear, premultiplied, inside the cell only */
        u -= 0.5f; v -= 0.5f;
        const int x0 = (int)floorf(u), y0 = (int)floorf(v);
        const float fx = u - x0, fy = v - y0;
        for (int j = 0; j < 2; j++)
            for (int i = 0; i < 2; i++) {
                const int X = x0 + i, Y = y0 + j;
                const float wgt = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
                if (X < (int)gx || Y < (int)gy || X >= (int)(gx + gw) || Y >= (int)(gy + gh) || wgt <= 0) continue;
                const uint8_t* p = &M[((size_t)Y * mw + X) * 4];
                const float a = p[3] * wgt;
                acc[0] += a; acc[1] += p[0] * a; acc[2] += p[1] * a; acc[3] += p[2] * a;
            }
    };
    out.assign((size_t)tw * th * 4, 0);
    for (uint32_t y = 0; y < th; y++)
        for (uint32_t x = 0; x < tw; x++) {
            float acc[4] = { 0, 0, 0, 0 };
            for (int j = 0; j < n; j++)
                for (int i = 0; i < n; i++)
                    tap(gx + (x + (i + 0.5f) / n - ox) / fit, gy + (y + (j + 0.5f) / n - oy) / fit, acc);
            uint8_t* d = &out[((size_t)y * tw + x) * 4];
            const float a = acc[0] / (n * n);
            d[0] = (uint8_t)(std::min)(255.0f, a + 0.5f);
            if (acc[0] > 0) { d[1] = (uint8_t)(acc[1] / acc[0] + 0.5f); d[2] = (uint8_t)(acc[2] / acc[0] + 0.5f); d[3] = (uint8_t)(acc[3] / acc[0] + 0.5f); }
        }
    static int said[kSets][kHudN];
    if (!said[set][k]++) fprintf(stderr, "[prompts] HUD sprite %s drawn as %s (%ux%u)\n", S.what, kSet[set].name, tw, th);
    return &out;
}
/* RACiT 12/20 (owner: "needs to cover all prompts for buttons in both games"): the HUD's five DualShock 3 pictures -- the
 * four SIXAXIS tilt pictures (hud.tp records 99..102 here, 97..100 in Quest for Booty; 128x128 DXT5 with mips) and the
 * pad silhouette (175 / 172, 64x64) -- drawn again for the PS4, PS5, Xbox and Switch sets by tools/pad_pictures.py
 * (src/res/prompts/pads_<set>.png: four 512x512 cells, then the 256x256 silhouette at x 2048). The PS3 and keyboard
 * sets keep the game's. Both games have the same pictures, byte for byte. */
struct PadPic { uint64_t hash; uint32_t w, h, sx, size; const char* what; };
const PadPic kPadPic[] = {
    { 0x0E8DEBBECC0B2F37ull, 128, 128,    0, 512, "roll forward" },
    { 0x28E925F810E9407Cull, 128, 128,  512, 512, "tilt left" },
    { 0xD680EB63F8FADF8Full, 128, 128, 1024, 512, "tilt right" },
    { 0xECCB0490B79D50E2ull, 128, 128, 1536, 512, "roll back" },
    { 0x50A8AC1CB748ECECull,  64,  64, 2048, 256, "pad" },
};
const int kPadPicN = (int)(sizeof kPadPic / sizeof kPadPic[0]);
std::vector<uint8_t> s_padsheet[kSets];        /* the decoded pads_<set>.png (RGBA); under s_mu */
uint32_t s_padsheet_w[kSets];
bool s_padsheet_bad[kSets];
std::vector<uint8_t> s_padpic[kSets][kPadPicN][3];   /* guest A8R8G8B8 at 1x/2x/4x; under s_mu, never freed */
const unsigned char* pads_png(int set, size_t* n)
{
    switch (set) {
    case kPs4: *n = sizeof kPadsPng_ps4; return kPadsPng_ps4;
    case kPs5: *n = sizeof kPadsPng_ps5; return kPadsPng_ps5;
    case kXbox: *n = sizeof kPadsPng_xbox; return kPadsPng_xbox;
    case kSwitch: *n = sizeof kPadsPng_switch; return kPadsPng_switch;
    default: *n = 0; return nullptr;
    }
}
int pad_standin(int set, uint32_t fmt, uint32_t w, uint32_t h, const uint8_t* bytes, uint32_t span, rsx_texture_standin* out)
{
    if ((fmt & 0x9Fu) != 0x88u || !((w == 128 && h == 128) || (w == 64 && h == 64))) return 0;
    const uint32_t mip0 = w * h;   /* DXT5: a byte a texel */
    if (span < mip0) return 0;
    const uint64_t hsh = fnv1a64(bytes, mip0);
    int k = -1;
    for (int i = 0; i < kPadPicN; i++) if (kPadPic[i].hash == hsh && kPadPic[i].w == w) k = i;
    if (k < 0) return 0;
    size_t pn = 0;
    const unsigned char* png = pads_png(set, &pn);
    if (!png) return 0;   /* the PS3 and keyboard sets: the game's own picture */
    const uint32_t scale = (uint32_t)s_scale.load(std::memory_order_relaxed);
    const int slot = scale >= 4 ? 2 : scale >= 2 ? 1 : 0;
    const uint32_t s1 = 1u << slot;
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_padsheet_bad[set]) return 0;
    if (s_padsheet[set].empty()) {
        uint32_t pw = 0, ph = 0;
        if (!png_rgba(png, pn, s_padsheet[set], pw, ph) || pw < 2304 || ph < 512) {
            s_padsheet_bad[set] = true; s_padsheet[set].clear();
            fprintf(stderr, "[prompts] the %s pad pictures do not decode\n", kSet[set].name);
            return 0;
        }
        s_padsheet_w[set] = pw;
    }
    std::vector<uint8_t>& t = s_padpic[set][k][slot];
    const PadPic& P = kPadPic[k];
    const uint32_t tw = P.w * s1, th = P.h * s1, box = P.size / tw;   /* master texels per target texel (4, 2 or 1) */
    if (t.empty()) {
        const std::vector<uint8_t>& M = s_padsheet[set];
        const uint32_t mw = s_padsheet_w[set];
        t.assign((size_t)tw * th * 4, 0);
        for (uint32_t y = 0; y < th; y++)
            for (uint32_t x = 0; x < tw; x++) {
                float a = 0, r = 0, g = 0, b = 0;
                for (uint32_t j = 0; j < box; j++)
                    for (uint32_t i = 0; i < box; i++) {
                        const uint8_t* q = &M[((size_t)(y * box + j) * mw + P.sx + x * box + i) * 4];
                        a += q[3]; r += q[0] * (float)q[3]; g += q[1] * (float)q[3]; b += q[2] * (float)q[3];
                    }
                uint8_t* d = &t[((size_t)y * tw + x) * 4];
                d[0] = (uint8_t)(a / (box * box) + 0.5f);
                if (a > 0) { d[1] = (uint8_t)(r / a + 0.5f); d[2] = (uint8_t)(g / a + 0.5f); d[3] = (uint8_t)(b / a + 0.5f); }
            }
        fprintf(stderr, "[prompts] HUD picture %s drawn as %s (%ux%u)\n", P.what, kSet[set].name, tw, th);
    }
    out->bytes = t.data();
    out->fmt = 0x85u | 0x20u;   /* CELL_GCM_TEXTURE_A8R8G8B8, linear rows */
    out->w = tw;
    out->h = th;
    out->levels = 1;
    out->pitch = tw * 4;
    return 1;
}

int hud_standin(int set, uint32_t fmt, uint32_t w, uint32_t h, const uint8_t* bytes, uint32_t span, rsx_texture_standin* out)
{
    if ((fmt & 0x9Fu) != 0x88u || !((w == 48 && h == 44) || (w == 64 && h == 64))) return 0;
    const uint32_t mip0 = ((w + 3) / 4) * ((h + 3) / 4) * 16;
    if (span < mip0) return 0;
    const uint64_t hsh = fnv1a64(bytes, mip0);
    int k = -1;
    for (int i = 0; i < kHudN; i++) if (kHud[i].hash == hsh && kHud[i].w == w && kHud[i].h == h) k = i;
    if (k < 0) return 0;
    const uint32_t scale = (uint32_t)s_scale.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(s_mu);
    if ((set == kPs4 || set == kPs5) && (kHud[k].face || !(s_swap & kHud[k].swap_bit))) return 0;   /* the game's own art is right */
    const std::vector<uint8_t>* t = hud_texels(set, k, scale);
    if (!t) return 0;
    out->bytes = t->data();
    out->fmt = 0x85u | 0x20u;   /* CELL_GCM_TEXTURE_A8R8G8B8, linear rows */
    out->w = w * scale;
    out->h = h * scale;
    out->levels = 1;
    out->pitch = out->w * 4;
    return 1;
}

int standin(void*, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels, const uint8_t* bytes, uint32_t span,
            rsx_texture_standin* out)
{
    (void)levels;
    const int set = s_set.load(std::memory_order_relaxed);
    if (set == kOriginal) return 0;
    if (hud_standin(set, fmt, w, h, bytes, span, out)) return 1;
    if (pad_standin(set, fmt, w, h, bytes, span, out)) return 1;
    if (w != kAtlasW || h != kAtlasH || span < kMip0Bytes || (fmt & 0x9Fu) != 0x88u) return 0;
    if (fnv1a64(bytes, kMip0Bytes) != kAtlasHash) return 0;
    const uint32_t scale = (uint32_t)s_scale.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(s_mu);
    const std::vector<uint8_t>* t = texels(set, scale);
    if (!t) return 0;
    out->bytes = t->data();
    out->fmt = 0x85u | 0x20u;   /* CELL_GCM_TEXTURE_A8R8G8B8, linear rows */
    out->w = kAtlasW * scale;
    out->h = kAtlasH * scale;
    out->levels = 1;
    out->pitch = out->w * 4;
    return 1;
}

/* The set TOD_PROMPTS asks for; unset, "auto" or unknown: the one for player 1's pad. */
int wanted_set()
{
    if (const char* e = getenv("TOD_PROMPTS"))
        for (int i = 0; i < kSets; i++)
            if (!strcmp(e, kSet[i].value)) return i;
    switch (cellPad_host_kind(0)) {
    case CELL_PAD_HOST_PS3: return kOriginal;
    case CELL_PAD_HOST_PS4: return kPs4;
    case CELL_PAD_HOST_PS5: return kPs5;
    case CELL_PAD_HOST_SWITCH: return kSwitch;
    case CELL_PAD_HOST_XBOX:
    case CELL_PAD_HOST_OTHER: return kXbox;   /* what a pad of no known family is laid out as */
    default: return kKeyboard;                /* none plugged in, or the keyboard touched last */
    }
}

void poll_once(uint64_t seconds)
{
    int set = wanted_set();
    static int cycle = -1;
    if (cycle < 0) {
        const char* e = getenv("TOD_PROMPTS_CYCLE");
        cycle = e ? atoi(e) : 0;
    }
    if (cycle > 0) set = (int)(seconds / (uint64_t)cycle % kSets);

    /* the atlas is sampled without mip levels: no larger than the picture needs */
    const char* e = getenv("RSX_SCALE");
    const double rs = e ? atof(e) : 1.0;
    const int scale = rs > 2.0 ? 4 : rs > 1.0 ? 2 : 1;

    if (set == kKeyboard) {   /* issue #21: a key rebound in the F1 page shows at once */
        const std::string sig = keys_signature();
        bool changed = false;
        { std::lock_guard<std::mutex> lk(s_mu);
          if (sig != s_kb_sig && !(s_texels[kKeyboard][0].empty() && s_texels[kKeyboard][1].empty() && s_texels[kKeyboard][2].empty())) {
              for (auto& t : s_texels[kKeyboard]) if (!t.empty()) { s_retired.push_back(std::move(t)); t.clear(); }
              retire_hud(kKeyboard);
              s_kb_sig = sig; changed = true; } }
        if (changed && set == s_set.load() && scale == s_scale.load()) { rsx_draw_engine_texture_standins_changed(); return; }
    }
    {   /* RACiT: a shoulder swap turned on or off (the F1 page, a DualSense plugged in) rebuilds every set */
        const int sw = swap_state();
        bool changed = false;
        { std::lock_guard<std::mutex> lk(s_mu);
          if (sw != s_swap) {
              for (int k = 0; k < kSets; k++)
                  if (k != kKeyboard) { for (auto& t : s_texels[k]) if (!t.empty()) { s_retired.push_back(std::move(t)); t.clear(); }
                                        retire_hud(k); }
              s_swap = sw; changed = true; } }
        if (changed) {
            fprintf(stderr, "[prompts] R1/R2 prompts %s, L1/L2 %s\n", sw & 1 ? "swapped" : "as the game", sw & 2 ? "swapped" : "as the game");
            if (set == s_set.load() && scale == s_scale.load()) { rsx_draw_engine_texture_standins_changed(); return; }
        }
    }
    if (set == s_set.load() && scale == s_scale.load()) return;
    const bool said = set != s_set.load();
    s_set.store(set);
    s_scale.store(scale);
    rsx_draw_engine_texture_standins_changed();
    if (said) fprintf(stderr, "[prompts] button prompts: %s\n", kSet[set].name);
}

} // namespace

/* 10/11 (#25 point 2, the overlay's pause hints): one glyph of the set on screen (circle U+E001, cross U+E003), as RGBA
 * at 4x the game's atlas (208x208), with the keyboard's rebound keys written on. The PS3 set (the game's own art, no PNG
 * here) gives the PS4 glyphs. Returns a signature that changes with the set or the key bindings (0 = none). */
extern "C" int tod_prompts_glyph(uint32_t cp, uint8_t* rgba, int cap, int* w, int* h)
{
    static const struct { uint32_t cp; int x, y, w, h; } G[] = { { 0xE001, 116, 91, 52, 52 }, { 0xE003, 4, 147, 52, 52 } };
    int k = -1;
    for (int i = 0; i < 2; i++) if (G[i].cp == cp) k = i;
    if (k < 0) return 0;
    int set = s_set.load();
    if (set == kOriginal) set = kPs4;
    const int gw = G[k].w * (int)kMasterScale, gh = G[k].h * (int)kMasterScale;
    if (cap < gw * gh * 4) return 0;
    std::lock_guard<std::mutex> lk(s_mu);
    const std::vector<uint8_t>* t = texels(set, 4);
    if (!t) return 0;
    const int aw = (int)(kAtlasW * kMasterScale);
    for (int y = 0; y < gh; y++)
        for (int x = 0; x < gw; x++) {
            const uint8_t* s = &(*t)[((size_t)(G[k].y * (int)kMasterScale + y) * aw + G[k].x * (int)kMasterScale + x) * 4];   /* A R G B */
            uint8_t* d = rgba + ((size_t)y * gw + x) * 4;
            d[0] = s[1]; d[1] = s[2]; d[2] = s[3]; d[3] = s[0];
        }
    *w = gw; *h = gh;
    uint32_t hsh = 2166136261u;
    for (char c : s_kb_sig) hsh = (hsh ^ (uint8_t)c) * 16777619u;
    return (int)((hsh & 0xFFFFF) * 8 + set + 1);
}

/* Called once from main(), after tod_input_init(). */
extern "C" void tod_prompts_init(void)
{
    rsx_draw_engine_set_texture_standin(standin, nullptr);
    poll_once(0);
    std::thread([] {
        for (uint64_t s = 0;; s++) {
            for (int i = 0; i < 4; i++) {   /* four looks a second at the pad kind */
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                poll_once(s);
            }
        }
    }).detach();
}
