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
 *   - the camera: A Crack in Time turns its camera through the mouse path (touch_controls_look, in mouse counts); ToD
 *     has no mouse camera on Android, so the swipe's speed becomes a right-stick deflection here. A swipe of
 *     TOD_TOUCH_CAM_FULL counts a second (default 1050, about a sixth of the screen height in 0.1 s at the default
 *     camera speed) is a full deflection; the stick eases back to the centre within ~50 ms of the finger stopping.
 *     The launcher's Touch camera speed (RACACIT_TOUCH_CAM_SENS) scales the counts before this.
 *   - the middle button of the top row (A Crack in Time's settings menu) pushes F1 as there; ToD on Android has no
 *     F1 page, so it does nothing (its settings are the launcher's).
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include <SDL2/SDL.h>
#include <atomic>

extern "C" {
int  acitr_touch_controls_active(void);
int  acitr_touch_controls_poll(float aspect, uint16_t* buttons, uint8_t* lx, uint8_t* ly, uint8_t* rx, uint8_t* ry);
int  acitr_touch_controls_look(int* dx, int* dy);
void acitr_touch_controls_set_gamepad(int connected);
void acitr_touch_controls_set_mode(int mode);
}

static double tt_now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint8_t tt_stick(float v)
{
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    const int b = (int)lroundf(128.0f + v * 127.0f);
    return (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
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
    static float s_full = -1.0f;
    static double s_last;
    static float s_vx, s_vy;   /* camera swipe speed, counts a second, smoothed */
    static int s_mode = -1;    /* 0 off, 1 by what was used last, 2 always */
    static int s_shown = -1;   /* mode 1: shown now */
    if (s_mode < 0) {
        const char* e = getenv("TOD_TOUCH_CAM_FULL");
        s_full = (e && *e) ? (float)atof(e) : 1050.0f;
        if (!(s_full >= 100.0f)) s_full = 1050.0f;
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
    if (!acitr_touch_controls_active()) { s_vx = s_vy = 0.0f; s_last = 0.0; return 0; }
    *buttons |= b;
    if (tlx != 128 || tly != 128) { *lx = tlx; *ly = tly; }

    int dx = 0, dy = 0;
    acitr_touch_controls_look(&dx, &dy);
    const double now = tt_now_s();
    double dt = s_last > 0.0 ? now - s_last : 0.0;
    s_last = now;
    if (dt > 0.1) dt = 0.1;
    if (dt > 0.0) {
        /* Each sweep's speed, eased with a ~25 ms time constant: one sweep with no motion halves nothing at once,
         * a stopped finger lets the stick settle in ~50 ms. */
        const float k = (float)(1.0 - exp(-dt / 0.025));
        s_vx += ((float)(dx / dt) - s_vx) * k;
        s_vy += ((float)(dy / dt) - s_vy) * k;
    }
    if (fabsf(s_vx) < 20.0f) s_vx = 0.0f;
    if (fabsf(s_vy) < 20.0f) s_vy = 0.0f;
    const int moving = s_vx != 0.0f || s_vy != 0.0f;
    if (moving) { *rx = tt_stick(s_vx / s_full); *ry = tt_stick(s_vy / s_full); }
    return down || moving;
}
