/*
 * qfb_dualsense.cpp -- Quest for Booty: DualSense adaptive triggers that follow the weapon in Ratchet's hands
 * (QfB's copy of the Tools of Destruction port's tod_dualsense.cpp, with QfB's game state).
 *
 * The trigger effect blocks (feedback 0x21, weapon 0x25, vibration 0x26, off 0x05), their meaning and the
 * way a weapon trigger is built from them are ported from RACiT (A Crack in Time port), MIT licence:
 *
 *   Copyright (c) 2026 HighDrexler
 *   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
 *   associated documentation files (the "Software"), to deal in the Software without restriction, including
 *   without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 *   copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the
 *   following conditions: The above copyright notice and this permission notice shall be included in all
 *   copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY
 *   KIND (full text: THIRD_PARTY_NOTICES.md).
 *
 * Game state (Quest for Booty EU 1.01 BCES00301; all plain guest memory reads, no guest call, so any thread may poll):
 *   player 0's object: the game's get-player func_00138090(0) -> func_001374F0(record) done by hand: record =
 *     [0x8419E4] + 8 (TOC 0x8400E8 + 0x18FC; ToD func_001E1FA8, records 0x50 bytes, ToD 0x58), handle slot
 *     s32 [record + 0x4C] (-1 none), handle = (u64 [record + slot*8 + 0x20] & u64 [[0x8419B8]]) >> u64 [[0x8419BC]],
 *     entity = [[0x8419C0]] + (handle & 0xFFFF) * 0x180 (valid if u32 [entity + 0x64] == handle), object = [entity+0x40].
 *   equipped weapon: hero_get_equipped (Lua native 0x1EC4B0) -> func_001C5490 -> func_0034F728(object + 0x1E80):
 *     weapon handle u32 [object + 0x1E80 + 0xBC] in the entity table [0x85051C] (TOC 0x84DA0C + 0x2B10), the weapon
 *     object [entity + 0x40], its WPN_* id u32 [[weapon object + 0x30]] (ToD: object + 0x1E00).
 *   ammo: hero_get_ammo -> func_001B5768: float [[object + 0x1AC4] + id * 20 + 8] (ToD: player data at + 0x1A68).
 *   pause: the game clock G = [0x84B330] (QfB func_00231590 = ToD func_002FFF10 reads its frame count at +0xD0), mode
 *     word u32 [G] (ToD 0x10731D00: 0 play, 2 pause menu or quick select).
 *   cutscene: the cinematic manager T = [0x83AD84] (TOC 0x8400E8 - 0x5364; QfB func_000656C0 = ToD func_0007B430),
 *     state s32 [T + 0x58]: an in-engine cinematic runs while it is neither 0 nor 4 (ToD's is-playing func_0007B368).
 * QFB_DS_WATCH=1 logs those words as they change (to check them in a run).
 *
 * RACiT: everything DualSense here is the DualSense Plus mod's (RACACIT_DUALSENSE_PLUS=1). The Settings menu's DualSense
 * rows set the TOD_DS_* keys below (src/ui/qfb_ui.cpp): TOD_DS_TRIGGERS, TOD_DS_TRIGGER_STRENGTH, TOD_DS_FIRE_R2,
 * TOD_XB_TRIGGERS (Xbox impulse triggers), TOD_DS_LOG=1 (evaluate and log with no DualSense, for test runs).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "ppu_recomp.h"
#include "qfb_release.h"   /* this release's addresses */

extern "C" {
int  cellPad_host_ds_present(uint32_t port);                                 /* ps3recomp libs/input/cellPad.c */
void cellPad_host_ds_triggers(uint32_t port, const uint8_t* r2, const uint8_t* l2);
void cellPad_host_ds_fire_on_r2(int on);
void cellPad_host_ds_r2_threshold(int raw255);
int  cellPad_host_trig_rumble_present(uint32_t port);                        /* 1.01: Xbox impulse triggers */
void cellPad_host_trig_rumble(uint32_t port, uint16_t left, uint16_t right, uint32_t ms);
int  cellPad_host_ds_plus(void);                                             /* RACiT: the DualSense Plus mod is on */
int  cellPad_host_kind(uint32_t port);
void cellPad_host_ds_haptics_poll(void);                                     /* ps3recomp libs/input/ds_haptics.c */
void cellPad_host_ds_haptic_shot(float amp, unsigned ms);
void cellPad_host_ds_haptic_kick(float amp, unsigned ms, float f0, float f1, float crack);   /* RACiT 12/11 */
}

namespace {

bool gp(uint32_t a) { return a >= 0x10000 && a < 0xF0000000u; }
float rf(uint32_t a) { uint32_t u = vm_read32(a); float f; memcpy(&f, &u, 4); return f; }

/* ---- the effect blocks (RACiT, MIT): 11 bytes, mode byte first ------------------------------------------ */

void fx_off(uint8_t* d) { memset(d, 0, 11); d[0] = 0x05; }

/* Resistance from `position` (0-9) on, strength 1-8, even all the way. */
void fx_feedback(uint8_t* d, int position, int strength)
{
    memset(d, 0, 11);
    if (strength < 1) { d[0] = 0x05; return; }
    const unsigned force = (unsigned)(strength - 1) & 7u;
    unsigned active = 0;
    unsigned long long zones = 0;
    for (int i = position; i < 10; i++) { zones |= (unsigned long long)force << (3 * i); active |= 1u << i; }
    d[0] = 0x21;
    d[1] = (uint8_t)(active & 0xFF); d[2] = (uint8_t)(active >> 8);
    d[3] = (uint8_t)zones; d[4] = (uint8_t)(zones >> 8); d[5] = (uint8_t)(zones >> 16); d[6] = (uint8_t)(zones >> 24);
}

/* A weapon trigger: resistance from zone `start` that gives way (the click) at zone `end` (2-8). */
void fx_weapon(uint8_t* d, int start, int end, int strength)
{
    memset(d, 0, 11);
    const unsigned zones = (1u << start) | (1u << end);
    d[0] = 0x25; d[1] = (uint8_t)(zones & 0xFF); d[2] = (uint8_t)(zones >> 8); d[3] = (uint8_t)(strength < 1 ? 0 : strength - 1);
}

/* Vibration from `position` (0-9) on: amplitude 1-8, frequency in Hz. */
void fx_vibration(uint8_t* d, int position, int amplitude, int frequency)
{
    memset(d, 0, 11);
    if (amplitude < 1 || frequency < 1) { d[0] = 0x05; return; }
    unsigned active = 0;
    unsigned long long zones = 0;
    for (int i = position; i < 10; i++) { zones |= (unsigned long long)((amplitude - 1) & 7) << (3 * i); active |= 1u << i; }
    d[0] = 0x26;
    d[1] = (uint8_t)(active & 0xFF); d[2] = (uint8_t)(active >> 8);
    d[3] = (uint8_t)zones; d[4] = (uint8_t)(zones >> 8); d[5] = (uint8_t)(zones >> 16); d[6] = (uint8_t)(zones >> 24);
    d[9] = (uint8_t)frequency;
}

/* ---- the profiles and the per-weapon table ---------------------------------------------------------------- */

enum Kind { K_NONE, K_WEAPON, K_FEEDBACK, K_VIBRATION };
struct Profile {
    const char* name;
    Kind kind;
    int a, b, c;        /* weapon: start, end, strength; feedback: position, strength, -; vibration: position, amplitude, Hz */
    int kick_amp, kick_hz, kick_ms;   /* a pulse inside the trigger at every shot (ammo going down); amp 0 = none */
    /* RACiT 12/11: the shot on the haptic actuators: a thump falling from hf0 to hf1 Hz, a crack (noise) 0..100 at its
     * start, amplitude hamp % (for kick_amp 0: the tap per shot of an automatic weapon), length kick_ms + 40 (taps: 45). */
    int hf0, hf1, crack, hamp;
};
enum Prof { P_NONE, P_CLICK, P_HEAVY, P_AUTO, P_BEAM, P_HOLD, P_THROW, P_DEPLOY, P_RAPID, P_N };
const Profile kProf[P_N] = {
    /* RACiT 12/11 ("the adaptive triggers feeling more impactful", owner): click and deploy as firm as A Crack in Time's
     * pistols (strength 6 -> 7, kick 7 -> 8 and longer), auto buzzes harder (amplitude 4 -> 6), beam firmer (5 -> 6). */
    { "none",   K_NONE,      0, 0, 0,   0,  0,   0,    0,  0,  0,   0 },   /* trigger free: wrench, gadgets, menus, cutscenes */
    { "click",  K_WEAPON,    4, 6, 7,   8, 32,  75,  160, 55, 70, 100 },   /* single shot: resistance, then a crisp click at mid-travel */
    { "heavy",  K_WEAPON,    2, 7, 8,   8, 18, 160,  110, 28, 55, 100 },   /* launchers, shotguns: long hard pull that snaps late, a deep thump */
    { "auto",   K_VIBRATION, 2, 6, 32,  0,  0,   0,  170, 80, 45,  55 },   /* automatic fire: the trigger buzzes while it is held */
    { "beam",   K_FEEDBACK,  2, 6, 0,   0,  0,   0,  120, 70, 20,  40 },   /* flame, lasers: firm even resistance all the way */
    { "hold",   K_FEEDBACK,  3, 5, 0,   7, 40, 110,  140, 40, 60, 100 },   /* hold to aim / charge, release to fire */
    { "throw",  K_WEAPON,    4, 6, 7,   8, 24, 110,  100, 35, 30,  90 },   /* grenades, mines: a wall at mid-travel */
    { "deploy", K_WEAPON,    3, 5, 7,   7, 30,  80,  130, 50, 35,  85 },   /* summons and gadgets that are placed: a short click */
    { "rapid",  K_VIBRATION, 1, 7, 20,  0,  0,   0,  110, 40, 60,  75 },   /* heavy and automatic (the RYNO): a deep, strong buzz from the first touch */
};

/* Weapon id (Lua WPN_*, Quest for Booty's enum order: the EBOOT's WPN_ name list, WPN_INVALID = -1) -> profile. */
const int kWeaponCount = 15;
const struct { const char* name; uint8_t prof; } kWeapon[kWeaponCount] = {
    /*  0 */ { "WRENCH", P_NONE },          { "ALPHA_NOVA", P_HEAVY },    { "COMBUSTER", P_CLICK },     { "GRENADE", P_THROW },
    /*  4 */ { "RAVAGER", P_HEAVY },        { "TORNADO", P_HEAVY },       { "PREDATOR", P_HOLD },       { "FLAMETHROWER", P_BEAM },
    /*  8 */ { "ROCKET_LAUNCHER", P_HEAVY },{ "ROBO_HIVE", P_DEPLOY },    { "GROOVITRON", P_DEPLOY },   { "SWINGSHOT", P_NONE },
    /* 12 */ { "GELANATOR", P_BEAM },       { "PIRATEGUISE", P_NONE },    { "DECRYPTOR", P_NONE },
};

/* ---- the game state ---------------------------------------------------------------------------------------- */

const uint32_t kPlayerRecs = QFB_PLAYER_RECS_SLOT;   /* -> the player records (TOC 0x8400E8 + 0x18FC) */
const uint32_t kHandleMask = QFB_HANDLE_MASK_SLOT;   /* -> u64 handle mask */
const uint32_t kHandleShift = QFB_HANDLE_SHIFT_SLOT;  /* -> u64 handle shift */
const uint32_t kEntTab = QFB_ENT_TAB_SLOT;       /* -> the entity table of the player record's handle */
const uint32_t kWeapEntTab = QFB_WEAP_ENT_TAB_SLOT;   /* -> the entity table of the weapon handle (TOC 0x84DA0C + 0x2B10) */
const uint32_t kClock = QFB_CLOCK_SLOT;        /* -> the game clock G; u32 [G] = the mode word */
const uint32_t kCine = QFB_CINE_T_SLOT;         /* -> the cinematic manager T; s32 [T + 0x58] = its state */

/* The game's handle -> object: entity table T = {base, .., count at +0x10}, entities 0x180 bytes, handle at +0x64,
 * object at +0x40 (QfB func_00548A50 / func_0034F690). */
uint32_t ent_object(uint32_t T, uint32_t h)
{
    if (!h || !gp(T)) return 0;
    const uint32_t slot = h & 0xFFFFu;
    if (vm_read32(T + 0x10) < slot) return 0;
    const uint32_t base = vm_read32(T);
    if (!gp(base)) return 0;
    const uint32_t ent = base + slot * 0x180u;
    if (vm_read32(ent + 0x64) != h) return 0;
    const uint32_t obj = vm_read32(ent + 0x40);
    return gp(obj) ? obj : 0;
}

}  // namespace

/* Player 0's entity handle, 0 without one (menus, loading). */
static uint32_t player_handle(void)
{
    const uint32_t recs = vm_read32(kPlayerRecs);
    if (!gp(recs)) return 0;
    const uint32_t rec = recs + 8;
    const int32_t idx = (int32_t)vm_read32(rec + 0x4C);
    if (idx < 0 || idx > 16) return 0;
    const uint32_t mp = vm_read32(kHandleMask), sp = vm_read32(kHandleShift);
    if (!gp(mp) || !gp(sp)) return 0;
    const uint64_t w = vm_read64(rec + 0x20 + (uint32_t)idx * 8);
    const uint64_t sh = vm_read64(sp) & 127;
    return (uint32_t)(sh >= 64 ? 0 : (w & vm_read64(mp)) >> sh);
}

/* Player 0's object, 0 without one (menus, loading). */
extern "C" uint32_t qfb_player_object(void)
{
    return ent_object(vm_read32(kEntTab), player_handle());
}

/* Player 0's entity (0x180 bytes: the object at +0x40, the handle at +0x64, the hidden bit +0x68 bit 0) and its
 * handle; 0 without one. qfb_photo_cam.cpp hides Ratchet with it. */
extern "C" uint32_t qfb_player_entity(uint32_t* handle)
{
    const uint32_t h = player_handle(), T = vm_read32(kEntTab);
    if (handle) *handle = h;
    if (!h || !gp(T) || !ent_object(T, h)) return 0;
    return vm_read32(T) + (h & 0xFFFFu) * 0x180u;
}

/* The equipped weapon's WPN_* id, -1 none. */
extern "C" int qfb_player_weapon(uint32_t obj)
{
    if (!obj) return -1;
    const uint32_t wobj = ent_object(vm_read32(kWeapEntTab), vm_read32(obj + 0x1E80 + 0xBC));
    if (!wobj) return -1;
    const uint32_t p = vm_read32(wobj + 0x30);
    return gp(p) ? (int)vm_read32(p) : -1;
}

/* 1 while the pause menu / quick select (mode word) or an in-engine cinematic runs; what into *why. */
extern "C" int qfb_game_paused(const char** why)
{
    const uint32_t G = vm_read32(kClock);
    if (gp(G) && vm_read32(G)) { if (why) *why = "pause / quick select"; return 1; }
    const uint32_t T = vm_read32(kCine);
    if (gp(T)) { const int32_t st = (int32_t)vm_read32(T + 0x58); if (st != 0 && st != 4) { if (why) *why = "cutscene"; return 1; } }
    return 0;
}

namespace {

struct State {
    bool play;          /* gameplay: a hero, no pause, quick select or cutscene */
    const char* why;    /* when not */
    int weapon;         /* equipped WPN_* id, -1 unknown */
    float ammo;         /* of that weapon, <0 unknown */
    int fired;          /* a weapon whose ammo went down since the last poll: a shot of that weapon, -1 none */
    float fired_from, fired_to;
};

State read_state()
{
    State s{ false, "no hero", -1, -1.f, -1, 0.f, 0.f };
    const uint32_t obj = qfb_player_object();
    if (!obj) return s;
    if (qfb_game_paused(&s.why)) return s;
    const uint32_t inv = vm_read32(obj + 0x1AC4);        /* the player's data: per weapon 20 bytes, ammo at +8 */
    s.play = true; s.why = "";
    const int cur = qfb_player_weapon(obj);
    if (gp(inv)) {
        /* Every weapon's ammo: the one that goes down is a shot (the trigger kicks). */
        static float ammo[kWeaponCount]; static bool ammo_init = false;
        int down = 0;
        for (int i = 0; i < kWeaponCount; i++) {
            const float a = rf(inv + (uint32_t)i * 20 + 8);
            /* 2026-12-21: against the ammo at the last shot, not at the last poll: beams and rapid fire use it up in
             * steps under 0.4 per poll and never counted (no speaker sound, no kick). */
            if (!ammo_init || a > ammo[i]) ammo[i] = a;
            else if (a < ammo[i] - 0.4f) { if (ammo[i] > 0.f) { down++; s.fired = i; s.fired_from = ammo[i]; s.fired_to = a; } ammo[i] = a; }
            if (i == cur) s.ammo = a;
        }
        if (down > 2) s.fired = -1;                       /* a reload of the save / a refill: not a shot */
        ammo_init = true;
    }
    s.weapon = cur >= 0 && cur < kWeaponCount ? cur : -1;
    return s;
}

int env_int(const char* k, int def)
{
    const char* e = getenv(k);
    return e && *e ? atoi(e) : def;
}

int scaled(int v, int pct) { const int r = (v * pct + 50) / 100; return r < 1 ? 1 : r; }

/* The block of a profile at the given strength (percent). */
void build(const Profile& p, int pct, uint8_t* d)
{
    switch (p.kind) {
    case K_WEAPON:    fx_weapon(d, p.a, p.b, scaled(p.c, pct)); break;
    case K_FEEDBACK:  fx_feedback(d, p.a, scaled(p.b, pct)); break;
    case K_VIBRATION: fx_vibration(d, p.a, scaled(p.b, pct), p.c); break;
    default:          fx_off(d); break;
    }
}

/* Where a pull counts as the button (0-255): at the click of a weapon effect, at the start of the others. */
int fire_threshold(const Profile& p)
{
    switch (p.kind) {
    case K_WEAPON:    return p.b * 255 / 10 - 10;
    case K_FEEDBACK:
    case K_VIBRATION: return p.a * 255 / 10 - 6;
    default:          return 3000 * 255 / 32767;   /* the pad layer's default */
    }
}

}  // namespace

/* QFB_DS_WATCH=1 (diagnostic): log the state words this file reads, at each change. */
static void watch(ULONGLONG now)
{
    static ULONGLONG t0 = now;
    static uint32_t l_obj = 1, l_mode = 1, l_cst = 1, l_c74 = 1, l_inv = 1; static int l_w = -2;
    const uint32_t obj = qfb_player_object();
    const uint32_t G = vm_read32(kClock), T = vm_read32(kCine);
    const uint32_t mode = gp(G) ? vm_read32(G) : 0xDEAD, cst = gp(T) ? vm_read32(T + 0x58) : 0xDEAD, c74 = gp(T) ? vm_read32(T + 0x74) : 0xDEAD;
    const uint32_t inv = obj ? vm_read32(obj + 0x1AC4) : 0;
    const int w = qfb_player_weapon(obj);
    if (obj != l_obj || mode != l_mode || cst != l_cst || c74 != l_c74 || inv != l_inv || w != l_w) {
        fprintf(stderr, "[dswatch] %6llu ms obj %08X data %08X weapon %d | mode [G=%08X] %u | cine [T=%08X]+58 %d +74 %u\n",
                now - t0, obj, inv, w, G, mode, T, (int)cst, c74);
        l_obj = obj; l_mode = mode; l_cst = cst; l_c74 = c74; l_inv = inv; l_w = w;
    }
    static float ammo[kWeaponCount];
    if (gp(inv)) for (int i = 0; i < kWeaponCount; i++) {
        const float a = rf(inv + (uint32_t)i * 20 + 8);
        if (a != ammo[i]) { fprintf(stderr, "[dswatch] %6llu ms ammo %d %s: %.1f -> %.1f (equipped %d)\n", now - t0, i, kWeapon[i].name, ammo[i], a, w); ammo[i] = a; }
    }
}

/* Called on every pad poll of the game's main thread (host_input.cpp), also while the F1 page is open. */
extern "C" void tod_ds_sound_shot(int weapon);   /* src/stubs/ds_sound.cpp */
extern "C" void tod_ds_sound_poll(void);
extern "C" volatile int g_ds_sound_weapon;       /* ds_sound.cpp: the weapon in hand, -1 none */
extern "C" void tod_ds_poll(int ui_open)
{
    static ULONGLONG next = 0, cfg_next = 0;
    const ULONGLONG now = GetTickCount64();
    { static int w = -1; if (w < 0) w = getenv("QFB_DS_WATCH") != nullptr; if (w) watch(now); }
    if (now < next) return;
    next = now + 8;
    cellPad_host_ds_haptics_poll();
    { static int said = 0;   /* RACiT: say once whether a DualSense gets the DualSense Plus extras */
      if (!said && cellPad_host_kind(0) == 4 /* CELL_PAD_HOST_PS5 (cellPad.h) */) {
          said = 1;
          fprintf(stderr, cellPad_host_ds_plus() ? "[ds] DualSense Plus on: triggers, fire on R2, light bar, motion, haptics\n"
                                                 : "[ds] DualSense Plus off: the DualSense plays as a plain pad (RACiT launcher: Settings > Controller)\n");
      } }

    static bool trig_on = true, fire_r2 = true, force_log = false, xb_on = true;
    static int pct = 100;
    if (now >= cfg_next) {   /* the F1 page changes these live */
        cfg_next = now + 250;
        trig_on = env_int("TOD_DS_TRIGGERS", 1) != 0;
        fire_r2 = env_int("TOD_DS_FIRE_R2", 1) != 0;
        pct = env_int("TOD_DS_TRIGGER_STRENGTH", 100);
        pct = pct < 10 ? 10 : pct > 100 ? 100 : pct;
        force_log = env_int("TOD_DS_LOG", 0) != 0;
        xb_on = env_int("TOD_XB_TRIGGERS", 1) != 0;
        cellPad_host_ds_fire_on_r2(fire_r2);
    }
    static bool was_present = false;
    const bool present = cellPad_host_ds_present(0) != 0;
    if (present != was_present) {
        was_present = present;
        fprintf(stderr, "[ds] DualSense %s on port 0 (triggers %s, fire on %s, strength %d%%)\n", present ? "connected" : "gone",
                trig_on ? "on" : "off", fire_r2 ? "R2" : "R1", pct);
    }
    static bool xb_was = false;
    const bool xb = xb_on && !present && cellPad_host_trig_rumble_present(0) != 0;   /* a DualSense keeps its own effects */
    if (xb != xb_was) {
        xb_was = xb;
        fprintf(stderr, "[ds] trigger motors (Xbox impulse triggers) %s on port 0\n", xb ? "found" : "gone");
    }
    if (!present && !xb && !force_log) return;   /* no DualSense, no trigger motors: nothing to do, nothing to read */

    /* What the trigger should do now. */
    State st = read_state();
    int prof = P_NONE;
    const char* why = st.why;
    if (!trig_on) { why = "triggers off"; st.play = false; }
    else if (ui_open) { why = "settings page"; st.play = false; }
    if (st.play) {
        prof = st.weapon >= 0 && st.weapon < kWeaponCount ? kWeapon[st.weapon].prof : P_NONE;   /* -1: no weapon in hand (Clank, vehicles) */
        if (st.weapon < 0) why = "no weapon";
        if (prof != P_NONE && st.ammo >= 0.f && st.ammo < 0.5f) { prof = P_NONE; why = "out of ammo"; }
    }

    /* Log: one line per change of (weapon, profile), and (RACiT 12/11) of the reason there is none: the owner's log
     * stayed on "no hero" with nothing to tell why the triggers never came on. */
    static int l_weapon = -2, l_prof = -2; static const char* l_why = nullptr; static int why_lines = 0;
    const int key_w = st.play ? st.weapon : -1;
    const bool why_changed = !st.play && why != l_why && why_lines < 60;
    if (key_w != l_weapon || prof != l_prof || why_changed) {
        l_weapon = key_w; l_prof = prof; l_why = st.play ? nullptr : why;
        if (!st.play) why_lines++;
        if (st.play)
            fprintf(stderr, "[ds] weapon %d %s -> trigger %s (ammo %.0f)\n", st.weapon,
                    st.weapon >= 0 && st.weapon < kWeaponCount ? kWeapon[st.weapon].name : "?", kProf[prof].name, st.ammo);
        else
            fprintf(stderr, "[ds] weapon none (%s) -> trigger none\n", why ? why : "?");
        if (prof == P_NONE && st.play) fprintf(stderr, "[ds]   (%s)\n", why && *why ? why : "free trigger");
    }

    /* RACiT 12/11: the DualSense speaker learns each weapon's shot sound from its shots (src/stubs/ds_sound.cpp) */
    if (st.play && st.fired >= 0 && st.fired == st.weapon) tod_ds_sound_shot(st.weapon);
    g_ds_sound_weapon = st.play ? st.weapon : -1;
    tod_ds_sound_poll();

    /* A shot: the ammo of the weapon went down. A pulse inside the trigger, then back to the resting effect. */
    static ULONGLONG kick_until = 0; static int kick_prof = 0;
    if (st.play && prof != P_NONE && st.fired == st.weapon && kProf[prof].kick_amp > 0) {
        kick_until = now + (ULONGLONG)kProf[prof].kick_ms; kick_prof = prof;
        if (xb) {   /* 1.01: the same kick on Xbox trigger motors (kick_amp is 0..8 on the DualSense scale) */
            const uint16_t r = (uint16_t)(kProf[prof].kick_amp * 8191 * pct / 100);
            cellPad_host_trig_rumble(0, 0, r, (uint32_t)kProf[prof].kick_ms);
        }
        static int nk; if (nk++ < 20) fprintf(stderr, "[ds] shot (ammo %.0f -> %.0f): kick %s\n", st.fired_from, st.fired_to, kProf[prof].name);
        if (present) { const Profile& k = kProf[prof];
                       cellPad_host_ds_haptic_kick(k.hamp / 100.0f * pct / 100.0f, (unsigned)k.kick_ms + 40, (float)k.hf0, (float)k.hf1, k.crack / 100.0f); }
    }
    if (present && st.play && prof != P_NONE && st.fired == st.weapon && kProf[prof].kick_amp == 0) {   /* the automatic weapons: a tap per shot */
        const Profile& k = kProf[prof];
        cellPad_host_ds_haptic_kick(k.hamp / 100.0f * pct / 100.0f, 50, (float)k.hf0, (float)k.hf1, k.crack / 100.0f);
    }
    if (xb && st.play && prof != P_NONE && st.fired == st.weapon && kProf[prof].kick_amp == 0) {
        /* the automatic weapons (a DualSense buzz while held, no kick): a short light tap per shot */
        cellPad_host_trig_rumble(0, 0, (uint16_t)(4 * 8191 * pct / 100), 45);
    }

    uint8_t blk[11];
    const bool have = prof != P_NONE;
    if (now < kick_until && have) {
        const Profile& k = kProf[kick_prof];
        fx_vibration(blk, 2, scaled(k.kick_amp, pct), k.kick_hz);
    } else if (have) build(kProf[prof], pct, blk);
    static uint8_t last[11]; static bool last_have = false; static int last_thr = -1;
    if (have != last_have || (have && memcmp(blk, last, 11))) {
        last_have = have; memcpy(last, blk, 11);
        if (force_log && getenv("TOD_DS_LOG")[0] == '2' && have) {
            char hex[40]; for (int i = 0; i < 11; i++) snprintf(hex + i * 3, 4, "%02X ", blk[i]);
            fprintf(stderr, "[ds]   R2 block %s\n", hex);
        }
        cellPad_host_ds_triggers(0, have ? blk : nullptr, nullptr);
    }
    const int thr = have ? fire_threshold(kProf[prof]) : fire_threshold(kProf[P_NONE]);
    if (thr != last_thr) { last_thr = thr; cellPad_host_ds_r2_threshold(thr); }
}
