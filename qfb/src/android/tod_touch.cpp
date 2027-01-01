/*
 * Tools of Destruction on Android: the on-screen touch controls into port 0 (2026-12-19).
 *
 * The controls themselves are A Crack in Time's (src/acitr/libs/input/touch_controls.c, same file): the layout,
 * the fingers kept from SDL's touch events by the renderer's event pump, the overlay the renderer draws. This file is
 * the pad side, called from host_input (src/input/host_input.cpp) at each pad sweep:
 *
 *   - shown or hidden by what was used last (RACACIT_TOUCH=1, the default): a real controller's button, stick or
 *     trigger hides them, a finger on the game's screen brings them back (that touch may already press what it
 *     lands on). They start hidden when a controller is connected: on the Thor, whose built-in controller is always
 *     connected, they show after the first touch. 2 = always shown, 0 = off. TOD_TOUCH (tod.ini) overrides
 *     RACACIT_TOUCH, which the launcher writes into launch.env for both games;
 *   - buttons and the left stick as A Crack in Time's cellPad merges them;
 *   - the camera: A Crack in Time turns its camera with mouse counts; this game has no mouse camera on Android, so
 *     touch_controls.c makes swipes a right-stick deflection (touch_controls_set_look_stick). The camera begins to turn
 *     at 0.35 of the stick and is at full speed from 0.70 on (docs/CAMERA.md 2.3), so the swipe is mapped onto that
 *     part: until 2026-12-30 it was not, and a swipe under half a screen height a second did nothing. A swipe of
 *     TOD_TOUCH_CAM_FULL counts a second (default 800; 700 = one screen height) is the camera's full speed.
 *     The launcher's Touch camera speed (RACACIT_TOUCH_CAM_SENS) scales the counts before this;
 *   - the fire button: held it fires, pushed it is the right stick (touch_controls.c).
 *   - the middle button of the top row (A Crack in Time's settings menu) pushes F1 as there; ToD on Android has no
 *     F1 page, so it does nothing (its settings are the launcher's).
 */
#include <stdint.h>
#include <stdlib.h>

#include <SDL2/SDL.h>
#include <atomic>

extern "C" {
int  acitr_touch_controls_active(void);
int  acitr_touch_controls_poll(float aspect, uint16_t* buttons, uint8_t* lx, uint8_t* ly, uint8_t* rx, uint8_t* ry);
void acitr_touch_controls_set_look_stick(float lo, float hi, float full);
void acitr_touch_controls_set_gamepad(int connected);
void acitr_touch_controls_set_mode(int mode);
}

/* A finger put on the game's window (SDL's event watch runs on the thread that delivers touches, Android's UI
 * thread): the pad thread sees it at its next sweep. The lower screen's companion is its own activity, not SDL. */
static std::atomic<int> s_finger_down{ 0 };
static int SDLCALL tt_watch(void*, SDL_Event* e)
{
    if (e->type == SDL_FINGERDOWN) s_finger_down.store(1, std::memory_order_relaxed);
    return 1;
}

/* A real controller in use: a button, a stick well off its centre or a trigger (as cellPad tells pad from keyboard). */
static int tt_pad_used(unsigned pad_buttons, const uint8_t an[6])
{
    if (pad_buttons) return 1;
    for (int i = 0; i < 4; i++) if (an[i] < 128 - 48 || an[i] > 128 + 48) return 1;
    return an[4] > 48 || an[5] > 48;
}

/* Returns 1 when a finger is on the controls (or the camera is still easing back). Only writes what the touches do:
 * buttons are OR-ed in, a stick is written only while it is moved. */
extern "C" int tod_touch_poll(int pad_connected, unsigned pad_buttons, const uint8_t pad_analog[6],
                              uint16_t* buttons, uint8_t* lx, uint8_t* ly, uint8_t* rx, uint8_t* ry)
{
    static int s_mode = -1;    /* 0 off, 1 by what was used last, 2 always */
    static int s_shown = -1;   /* mode 1: shown now */
    if (s_mode < 0) {
        const char* e = getenv("TOD_TOUCH_CAM_FULL");
        float full = (e && *e) ? (float)atof(e) : 800.0f;
        if (!(full >= 100.0f)) full = 800.0f;
        acitr_touch_controls_set_look_stick(0.35f, 0.70f, full);
        const char* m = getenv("TOD_TOUCH");
        if (!(m && *m >= '0' && *m <= '2')) m = getenv("RACACIT_TOUCH");
        s_mode = (m && *m == '0') ? 0 : (m && *m == '2') ? 2 : 1;
        /* PAD_IGNORE_REAL (scripted runs, the benchmark): no touches, as A Crack in Time's cellPad does. */
        const char* ig = getenv("PAD_IGNORE_REAL");
        if (ig && *ig == '1') s_mode = 0;
        if (s_mode == 1) SDL_AddEventWatch(tt_watch, nullptr);
        acitr_touch_controls_set_gamepad(0);   /* shown or not is decided here, by the mode below */
        acitr_touch_controls_set_mode(s_mode == 2 ? 2 : 0);
    }
    if (s_mode == 1) {
        int shown = s_shown < 0 ? !pad_connected : s_shown;
        const int finger = s_finger_down.exchange(0, std::memory_order_relaxed);
        if (tt_pad_used(pad_buttons, pad_analog)) shown = 0;
        else if (finger) shown = 1;
        if (shown != s_shown) {
            s_shown = shown;
            acitr_touch_controls_set_mode(shown ? 2 : 0);   /* 2: shown with the controller connected too */
        }
    }
    uint16_t b = 0;
    uint8_t tlx = 128, tly = 128, trx = 128, try_ = 128;
    /* aspect 0: the presenter's frame. Hidden, poll lets go of every finger itself (touch_controls_reset). */
    const int down = acitr_touch_controls_poll(0.0f, &b, &tlx, &tly, &trx, &try_);
    if (!acitr_touch_controls_active()) return 0;
    *buttons |= b;
    if (tlx != 128 || tly != 128) { *lx = tlx; *ly = tly; }
    const int moving = trx != 128 || try_ != 128;   /* the camera: swipes and the fire button's stick */
    if (moving) { *rx = trx; *ry = try_; }
    return down || moving;
}
