/*
 * Quest for Booty: one START press skips the in-engine cutscene that is playing (RACiT, as in A Crack in Time and
 * Tools of Destruction). The ToD port's skip (src/input/tod_cheat.cpp tod_cine_skip_poll) with QfB's addresses
 * (src/qfb_release.h QFB_CINE_*):
 *   T = [QFB_CINE_T_SLOT]: the cinematic state, T+QFB_CINE_FLAG_OFF (0x78; ToD 0x74) = 1 while a cutscene plays;
 *   P = [QFB_CINE_P_SLOT]: the cinematic player, scene time at P+0x10/+0x14/+0x18 (seconds), its animation at
 *       [P+0x30] with the frame count at +0xC (30 a second).
 * The skip moves the player's clock to the last frame, and the game ends the scene its own way. A press from before
 * the scene does not count. TOD_CINE_SKIP=0 turns it off (QFB_CINE_SKIP=0 too). QfB itself lets START end at least
 * some scenes (the prologue's comic intro, run cine1); this covers the ones it does not. Movies (Bink: the tutorial clips and
 * mission briefings) are skipped by host_input.cpp's fmv_skip_poll, one START press.
 *
 * QFB_CINE_WATCH=1 logs the state twice a second while a scene plays ([cine-watch]), to check the layout.
 * Called by host_input.cpp on every pad poll (the guest's pad thread, inside cellPadGetData); with PAD_NO_HOST from
 * the no-host tick with start_down = 0 (TOD_CINE_SKIP_AT=<s>: a hands-off press once the scene time passes s).
 * Returns 1 while a skip is being applied: START is then kept from the game.
 */
#include "ppu_recomp.h"
#include "qfb_release.h"

#include <chrono>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

inline bool gp(uint32_t a) { return a >= 0x00010000u && a < 0x40000000u && (a & 3) == 0; }
inline float rf(uint32_t a) { uint32_t u = vm_read32(a); float f; memcpy(&f, &u, 4); return f; }
inline void wf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); vm_write32(a, u); }

int env_on(const char* a, const char* b, int def)
{
    const char* e = getenv(a);
    if (!(e && *e) && b) e = getenv(b);
    if (!(e && *e)) return def;
    return *e != '0';
}

void watch(uint32_t T, uint32_t P)
{
    static int on = -1;
    if (on < 0) on = env_on("QFB_CINE_WATCH", nullptr, 0);
    if (!on) return;
    static long long next; static int lines; static uint32_t last_flag = 0xFFFFFFFFu; static float last_time;
    const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const uint32_t flag = gp(T) ? vm_read32(T + QFB_CINE_FLAG_OFF) : 0xFFFFFFFFu;
    const float time = gp(P) ? rf(P + 0x10) : -1.f;
    /* while a scene plays (the flag, or the player's clock moving), and at every change of the flag */
    if ((flag == last_flag && flag != 1 && time == last_time) || now < next || lines >= 400) return;
    next = now + 500; lines++; last_flag = flag; last_time = time;
    const uint32_t d = gp(P) ? vm_read32(P + 0x30) : 0;
    fprintf(stderr, "[cine-watch] T=%08X flag=%u P=%08X time %.3f %.3f %.3f anim=%08X frames=%d | T+0x60:",
            T, flag, P, gp(P) ? rf(P + 0x10) : -1.f, gp(P) ? rf(P + 0x14) : -1.f, gp(P) ? rf(P + 0x18) : -1.f,
            d, gp(d) ? (int)vm_read32(d + 0xC) : -1);
    if (gp(T)) for (uint32_t k = 0x60; k < 0x90; k += 4) fprintf(stderr, " %08X", vm_read32(T + k));
    fprintf(stderr, "\n");
}

}  // namespace

extern "C" int tod_cine_skip_poll(int start_down)
{
    static int off = -1;
    if (off < 0) off = !env_on("QFB_CINE_SKIP", "TOD_CINE_SKIP", 1);
    const uint32_t T = vm_read32(QFB_CINE_T_SLOT), P = vm_read32(QFB_CINE_P_SLOT);
    watch(T, P);
    if (off) return 0;
    static int armed = 0, push = 0;
    const bool playing = gp(T) && vm_read32(T + QFB_CINE_FLAG_OFF) == 1;
    if (!playing) {
        if (push) fprintf(stderr, "[cine-skip] scene ended\n");
        armed = 0; push = 0; return 0;
    }
    static float test_at = -2.0f;
    if (test_at < -1.0f) { const char* e = getenv("TOD_CINE_SKIP_AT"); test_at = e ? (float)atof(e) : -1.0f; }
    if (test_at >= 0.0f && !push) { armed = 1; start_down = gp(P) && rf(P + 0x10) > test_at; }
    if (!start_down) { armed = 1; if (!push) return 0; }
    else if (armed && !push) {
        push = 1;
        const uint32_t d = gp(P) ? vm_read32(P + 0x30) : 0;
        fprintf(stderr, "[cine-skip] START pressed: time %.3f of %d frames -> last frame\n",
                gp(P) ? rf(P + 0x10) : -1.0f, gp(d) ? (int)vm_read32(d + 0xC) : -1);
    }
    if (!push) return 0;
    if (push++ < 90) {   /* a few frames in a row: the game thread adds its step to the time between our writes */
        const uint32_t d = gp(P) ? vm_read32(P + 0x30) : 0;
        const int frames = gp(d) ? (int)vm_read32(d + 0xC) : 0;
        if (frames > 1 && frames < 200000) {
            const float e = (float)(frames - 1) / 30.0f;
            if (rf(P + 0x10) < e && rf(P + 0x10) > 0.0f) { wf(P + 0x10, e); wf(P + 0x14, e); wf(P + 0x18, e); }
        }
    }
    return 1;
}
