/* ps3recomp - on-screen touch controls. See touch_controls.h. */
#include "touch_controls.h"
#include "cellPad.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdatomic.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if !defined(_WIN32) && !defined(TC_NO_SDL)   /* TC_NO_SDL: tests/test_touch_controls.c */
#include <SDL2/SDL.h>
#define TC_HAVE_SDL 1
#endif

/* Layout. Radii are fractions of the frame height; x positions are fractions
 * of the width (so a wide phone spreads the clusters apart, not the buttons). */
static const tc_button k_layout[] = {
    /* face buttons, bottom right */
    { 0.885f, 0.83f, 0.065f, TC_SHAPE_CROSS,    CELL_PAD_CTRL_CROSS },
    { 0.950f, 0.69f, 0.065f, TC_SHAPE_CIRCLE,   CELL_PAD_CTRL_CIRCLE },
    { 0.820f, 0.69f, 0.065f, TC_SHAPE_SQUARE,   CELL_PAD_CTRL_SQUARE },
    { 0.885f, 0.55f, 0.065f, TC_SHAPE_TRIANGLE, CELL_PAD_CTRL_TRIANGLE },
    /* d-pad, right of the left stick zone */
    { 0.330f, 0.73f, 0.050f, TC_SHAPE_UP,       CELL_PAD_CTRL_UP },
    { 0.330f, 0.91f, 0.050f, TC_SHAPE_DOWN,     CELL_PAD_CTRL_DOWN },
    { 0.285f, 0.82f, 0.050f, TC_SHAPE_LEFT,     CELL_PAD_CTRL_LEFT },
    { 0.375f, 0.82f, 0.050f, TC_SHAPE_RIGHT,    CELL_PAD_CTRL_RIGHT },
    /* shoulders */
    { 0.060f, 0.10f, 0.055f, TC_SHAPE_PILL,     CELL_PAD_CTRL_L1 },
    { 0.060f, 0.26f, 0.055f, TC_SHAPE_PILL,     CELL_PAD_CTRL_L2 },
    { 0.940f, 0.10f, 0.055f, TC_SHAPE_PILL,     CELL_PAD_CTRL_R1 },
    { 0.940f, 0.26f, 0.055f, TC_SHAPE_PILL,     CELL_PAD_CTRL_R2 },
    /* select / start, the settings menu between them (mask 0: not a pad button) */
    { 0.400f, 0.06f, 0.035f, TC_SHAPE_PILL,     CELL_PAD_CTRL_SELECT },
    { 0.600f, 0.06f, 0.035f, TC_SHAPE_PILL,     CELL_PAD_CTRL_START },
    { 0.500f, 0.06f, 0.030f, TC_SHAPE_PILL,     0 },
    /* stick clicks, under the triggers */
    { 0.060f, 0.42f, 0.045f, TC_SHAPE_PILL,     CELL_PAD_CTRL_L3 },
    { 0.940f, 0.42f, 0.045f, TC_SHAPE_PILL,     CELL_PAD_CTRL_R3 },
    /* left stick base (drawn; the zone is the whole lower-left) */
    { 0.130f, 0.72f, 0.140f, TC_SHAPE_STICK,    0 },
    /* Fire and aim, by the right thumb -- held, R1 (fire); pushed off where it landed, a right stick: the
     * camera keeps turning that way for as long as the thumb is held there. RACACIT_TOUCH_FIRE=0 hides it. */
    { 0.700f, 0.80f, 0.080f, TC_SHAPE_FIRE,     CELL_PAD_CTRL_R1 },
};
#define TC_FIRE_INDEX 18
#define TC_N ((int)(sizeof k_layout / sizeof k_layout[0]))
#define TC_STICK_RANGE 0.12f       /* thumb travel for full deflection (height units) */
#define TC_AIM_RANGE 0.12f         /* the same for the fire button's stick */
#define TC_AIM_SLOP 0.12f          /* the part of it that does nothing: a tap to fire never turns the camera */

/* The pad poll thread works on its own copies (s_ax, s_ay: the stick anchor)
 * and publishes what the overlay draws as one snapshot under s_lk; the
 * presenter publishes the frame transform the same way. A plain spin lock:
 * each side holds it for a few stores. */
static atomic_flag s_lk = ATOMIC_FLAG_INIT;
static void tc_lock(void)   { while (atomic_flag_test_and_set_explicit(&s_lk, memory_order_acquire)) {} }
static void tc_unlock(void) { atomic_flag_clear_explicit(&s_lk, memory_order_release); }
typedef struct { uint32_t pressed; int stick_on; float ax, ay, tx, ty; int aim_on; float mx, my; } tc_shown;
static tc_shown s_shown;           /* under s_lk */
static float s_ax, s_ay;           /* the pad poll thread only */
static atomic_int s_gamepad;

/* Settings read once, by whichever thread asks first (the pad poll thread or
 * the presenter): s_init goes 0 -> 1 (filling) -> 2 (ready, release), and a
 * thread that loses the race waits for 2 with acquire, so both see the same
 * values. The layout is at the player's size: RACACIT_TOUCH_SIZE, percent of
 * the default (60-160; positions stay, the buttons and their hit areas grow). */
/* Android 0.1.0 customisation (the launcher's Controls page): a group set to 0 is hidden -- radius 0,
 * neither drawn nor hit -- RACACIT_TOUCH_DPAD, _SHOULDERS (L1/L2/R1/R2), _CLICKS (L3/R3), _MENU (Select,
 * Start and the settings button), _FIRE (fire and aim); RACACIT_TOUCH_INSET moves the side clusters
 * toward the middle (percent of the width, 0-15) and RACACIT_TOUCH_RAISE lifts the lower clusters
 * (percent of the height, 0-20). RACACIT_TOUCH_CAM_SENS: how far a camera swipe turns, percent (25-400,
 * default 100; the launcher's Controls > Touch camera speed), and how fast the fire button's stick does. RACACIT_TOUCH=2 (or the menu's mode 2):
 * the controls stay up with a controller connected too. */
static tc_button s_layout[TC_N];
static float s_opacity;
static float s_cam_sens = 1.0f;
static atomic_int s_enabled;       /* 0 off, 1 on without a controller, 2 on with one too */
static atomic_int s_init;
static int tc_env_on(const char* name)
{
    const char* e = getenv(name);
    return !(e && e[0] == '0');
}
static float tc_env_pct(const char* name, float hi)
{
    const char* e = getenv(name);
    float v = (e && *e) ? (float)atof(e) / 100.0f : 0.0f;
    if (!(v >= 0.0f)) v = 0.0f;
    if (v > hi) v = hi;
    return v;
}
static void tc_init(void)
{
    if (atomic_load_explicit(&s_init, memory_order_acquire) == 2) return;
    int expect = 0;
    if (!atomic_compare_exchange_strong_explicit(&s_init, &expect, 1, memory_order_acq_rel, memory_order_acquire)) {
        while (atomic_load_explicit(&s_init, memory_order_acquire) != 2) {}
        return;
    }
    float k = 1.0f;
    const char* e = getenv("RACACIT_TOUCH_SIZE");
    if (e && *e) { k = (float)atof(e) / 100.0f; if (!(k >= 0.6f)) k = 0.6f; if (k > 1.6f) k = 1.6f; }
    const int dpad = tc_env_on("RACACIT_TOUCH_DPAD"), sh = tc_env_on("RACACIT_TOUCH_SHOULDERS");
    const int clicks = tc_env_on("RACACIT_TOUCH_CLICKS"), menu = tc_env_on("RACACIT_TOUCH_MENU");
    const int fire = tc_env_on("RACACIT_TOUCH_FIRE");
    const float inset = tc_env_pct("RACACIT_TOUCH_INSET", 0.15f), raise = tc_env_pct("RACACIT_TOUCH_RAISE", 0.20f);
    for (int i = 0; i < TC_N; i++) {
        tc_button b = k_layout[i];
        b.r *= k;
        const int hide = (i >= 4 && i <= 7 && !dpad) || (i >= 8 && i <= 11 && !sh) ||
                         (i >= 12 && i <= 14 && !menu) || (i >= 15 && i <= 16 && !clicks) ||
                         (i == TC_FIRE_INDEX && !fire);
        if (hide) b.r = 0.0f;
        if (i < 12 || i >= 15) {                      /* the side clusters, not the top-centre menu row */
            if (b.x < 0.5f) b.x += inset; else b.x -= inset;
        }
        if (b.y > 0.5f) b.y -= raise;                 /* face buttons, d-pad, left stick */
        s_layout[i] = b;
    }
    e = getenv("RACACIT_TOUCH_CAM_SENS");
    float cs = (e && *e) ? (float)atof(e) / 100.0f : 1.0f;
    if (!(cs >= 0.25f)) cs = 0.25f;
    if (cs > 4.0f) cs = 4.0f;
    s_cam_sens = cs;
    e = getenv("RACACIT_TOUCH_OPACITY");
    float op = (e && *e) ? (float)atof(e) / 100.0f : 1.0f;
    if (!(op >= 0.15f)) op = 0.15f;
    if (op > 1.0f) op = 1.0f;
    s_opacity = op;
    e = getenv("RACACIT_TOUCH");
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    atomic_store_explicit(&s_enabled, (e && e[0] == '0') ? 0 : (e && e[0] == '2') ? 2 : 1, memory_order_relaxed);
#else
    atomic_store_explicit(&s_enabled, (e && e[0] == '1') ? 1 : (e && e[0] == '2') ? 2 : 0, memory_order_relaxed);
#endif
    atomic_store_explicit(&s_init, 2, memory_order_release);
}
static const tc_button* tc_layout(void) { tc_init(); return s_layout; }
float touch_controls_opacity(void) { tc_init(); return s_opacity; }

/* Where the frame is on the screen (normalised) and its shape there, from the
 * presenter: touches are mapped into it, as the overlay is drawn in it. */
typedef struct { float x0, y0, x1, y1, aspect; } tc_frame;
static tc_frame s_frame = { 0.0f, 0.0f, 1.0f, 1.0f, 0.0f };   /* under s_lk */
void touch_controls_set_frame(float x0, float y0, float x1, float y1, float aspect)
{
    if (!(x1 > x0) || !(y1 > y0) || !(aspect > 0.0f)) return;
    const tc_frame f = { x0, y0, x1, y1, aspect };
    tc_lock(); s_frame = f; tc_unlock();
}

int touch_controls_layout(const tc_button** out) { if (out) *out = tc_layout(); return TC_N; }
uint32_t touch_controls_pressed(void) { tc_lock(); const uint32_t p = s_shown.pressed; tc_unlock(); return p; }
void touch_controls_set_gamepad(int c) { atomic_store_explicit(&s_gamepad, c, memory_order_relaxed); }
void touch_controls_stick(int* a, float* ax, float* ay, float* tx, float* ty)
{
    uint32_t pressed;
    touch_controls_shown(&pressed, a, ax, ay, tx, ty);
}
void touch_controls_shown(uint32_t* pressed, int* a, float* ax, float* ay, float* tx, float* ty)
{
    tc_lock(); const tc_shown s = s_shown; tc_unlock();
    *pressed = s.pressed; *a = s.stick_on; *ax = s.ax; *ay = s.ay; *tx = s.tx; *ty = s.ty;
}

int touch_controls_aim(float* dx, float* dy)
{
    tc_lock(); const tc_shown s = s_shown; tc_unlock();
    *dx = s.mx; *dy = s.my;
    return s.aim_on;
}

/* The settings menu's Touch controls row (rsx_host_ui.c): 0 off, 1 on, 2 on with a controller too. */
void touch_controls_set_mode(int mode)
{
    tc_init();
    atomic_store_explicit(&s_enabled, mode < 0 ? 0 : mode > 2 ? 2 : mode, memory_order_relaxed);
}
int touch_controls_active(void)
{
    tc_init();
    const int en = atomic_load_explicit(&s_enabled, memory_order_relaxed);
    /* The settings menu (rsx_host_ui) takes the touches while it is open. 2 = shown with a controller too. */
    extern int rsx_host_ui_capturing(void);
    return en && (en == 2 || !atomic_load_explicit(&s_gamepad, memory_order_relaxed)) && !rsx_host_ui_capturing();
}

static uint8_t tc_axis(float d)
{
    float v = d / TC_STICK_RANGE;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    int b = (int)lroundf(128.0f + v * 127.0f);
    return (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
}

/* How far a camera swipe turns, in mouse counts per frame height: it goes
 * through the mouse's own path (game/desktop_mouse.cpp, 0.003 rad a count at
 * 100%), so a swipe up the whole screen turns about 120 degrees and Settings >
 * Controls mouse speed and invert apply to it too. */
#define TC_LOOK_COUNTS 700.0f

/* Each finger keeps the part it started on until it lifts. A stick or camera
 * drag that crosses a button never presses it (dragging the camera over
 * triangle opened the quick select ring), and a press that slides off its
 * button never turns into a stick. A button finger can still slide onto the
 * buttons next to it. */
/* TC_ROLE_IDLE: landed where nothing takes it (the stick zone while the
 * stick has a finger): it does nothing until it lifts. */
/* TC_ROLE_FIRE (Android): landed on the fire button; fires (its mask) for as long as it is down,
 * wherever it slides, and is a right stick centred where it landed. */
enum { TC_ROLE_NONE, TC_ROLE_BUTTON, TC_ROLE_LSTICK, TC_ROLE_LOOK, TC_ROLE_IDLE, TC_ROLE_FIRE };
#define TC_FINGERS 10
typedef struct { int64_t id; int role, seen; float lx, ly; } tc_finger;   /* lx, ly: last seen; the fire button's: where it landed */
static tc_finger s_f[TC_FINGERS];
static int s_nf;
/* Camera motion not yet taken, in mouse counts. The pad poll thread only. */
static float s_look_x, s_look_y;

/* The right stick the touches make (touch_controls_set_look_stick, touch_controls_sticks). The pad poll thread only.
 * s_lo, s_hi: the part of the stick the game's camera answers to -- nothing below lo, full speed from hi on. */
static float s_lo = 0.35f, s_hi = 0.70f, s_full;
static float s_aim_x, s_aim_y;     /* the fire button's stick, -1..1 of the camera's speed */
static float s_vx, s_vy;           /* swipe speed, counts a second, smoothed */
static double s_vt;                /* when it was taken; 0 = not yet */
void touch_controls_set_look_stick(float lo, float hi, float full)
{
    s_lo = lo; s_hi = hi; s_full = full > 0.0f ? full : 0.0f;
}

/* The pad byte for a camera speed v (-1..1), past the game's dead zone. */
static uint8_t tc_cam_axis(float v)
{
    const float a = fabsf(v) > 1.0f ? 1.0f : fabsf(v);
    if (a < 0.01f) return 128;
    const float d = 128.0f * (s_lo + (s_hi - s_lo) * a);
    const int b = (int)lroundf(v < 0.0f ? 128.0f - d : 128.0f + d);
    return (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
}

void touch_controls_sticks(double now, uint8_t* rx, uint8_t* ry)
{
    float x = s_aim_x, y = s_aim_y;
    if (s_full > 0.0f) {
        /* Swipes as a stick: the speed since the last poll, eased (~30 ms): the fingers move once a frame, the
         * pad may be read several times in one. A finger that stops lets the camera stop within ~0.1 s. */
        double dt = s_vt > 0.0 ? now - s_vt : 0.0;
        if (dt < 0.0) dt = 0.0;
        if (s_vt <= 0.0 || dt > 0.0) s_vt = now;
        if (dt > 0.1) dt = 0.1;
        if (dt > 0.0) {
            const float k = (float)(1.0 - exp(-dt / 0.030));
            s_vx += ((float)(s_look_x / dt) - s_vx) * k;
            s_vy += ((float)(s_look_y / dt) - s_vy) * k;
            s_look_x = s_look_y = 0.0f;
        }
        x += s_vx / s_full; y += s_vy / s_full;
    }
    const uint8_t bx = tc_cam_axis(x), by = tc_cam_axis(y);
    if (bx != 128 || by != 128) { *rx = bx; *ry = by; }
}

static tc_finger* tc_finger_for(int64_t id)
{
    for (int i = 0; i < s_nf; i++) if (s_f[i].id == id) return &s_f[i];
    if (s_nf == TC_FINGERS) return NULL;
    tc_finger* f = &s_f[s_nf++];
    memset(f, 0, sizeof *f);
    f->id = id;
    return f;
}

static int tc_role_taken(int role)
{
    /* Every finger in the table is still down (lifted ones leave at the start
     * of each apply), so one held from earlier frames counts even when this
     * frame lists it after the new finger. */
    for (int i = 0; i < s_nf; i++) if (s_f[i].role == role) return 1;
    return 0;
}

static void tc_contacts_hold_over(void);
void touch_controls_reset(void)
{
    s_nf = 0; s_look_x = s_look_y = 0.0f;
    s_aim_x = s_aim_y = s_vx = s_vy = 0.0f; s_vt = 0.0;
    tc_contacts_hold_over();
    const tc_shown none = { 0 };
    tc_lock(); s_shown = none; tc_unlock();
}

int touch_controls_look(int* dx, int* dy)
{
    *dx = *dy = 0;
    if (!touch_controls_active()) { s_look_x = s_look_y = 0.0f; return 0; }
    if (s_full > 0.0f) return 1;                  /* swipes are the right stick here (touch_controls_sticks) */
    *dx = (int)s_look_x; *dy = (int)s_look_y;   /* whole counts; the rest waits for the next take */
    s_look_x -= (float)*dx; s_look_y -= (float)*dy;
    return 1;
}

/* Which buttons a point is on (distance in height units, with a generous hit
 * area): adds their masks and indexes, and returns whether it hit any. */
static int tc_hit(const tc_button* lay, float x, float y, float aspect, uint16_t* b, uint32_t* pressed)
{
    int hit = 0;
    for (int i = 0; i < TC_N; i++) {
        const tc_button* k = &lay[i];
        /* The stick and the fire button are zones, not buttons; radius 0 = hidden (Controls page). */
        if (k->shape == TC_SHAPE_STICK || k->shape == TC_SHAPE_FIRE || !(k->r > 0.0f)) continue;
        const float dx = (x - k->x) * aspect, dy = y - k->y, rr = k->r * 1.25f;
        if (dx * dx + dy * dy <= rr * rr) { *b |= k->mask; *pressed |= 1u << i; hit = 1; }
    }
    return hit;
}

uint32_t touch_controls_apply(const tc_touch* t, int n, float aspect, uint16_t* buttons,
                              uint8_t* lx, uint8_t* ly)
{
    uint16_t b = 0; uint32_t pressed = 0;
    int lseen = 0, aim = 0;
    float tx = 0.0f, ty = 0.0f, mx = 0.0f, my = 0.0f;
    s_aim_x = s_aim_y = 0.0f;
    const tc_button* lay = tc_layout();
    /* Lifted fingers let go of their part first, so a finger that lands in
     * the same poll as the stick's finger lifts can take the stick. */
    for (int i = 0; i < s_nf; i++) {
        s_f[i].seen = 0;
        for (int j = 0; j < n; j++) if (t[j].id == s_f[i].id) { s_f[i].seen = 1; break; }
    }
    for (int i = 0; i < s_nf; )
        if (!s_f[i].seen) s_f[i] = s_f[--s_nf]; else i++;
    for (int j = 0; j < n; j++) {
        const float x = t[j].x, y = t[j].y;
        tc_finger* f = tc_finger_for(t[j].id);
        if (!f) continue;
        const int fresh = f->role == TC_ROLE_NONE;
        f->seen = 1;
        if (fresh) {
            /* The part is the one under where the finger landed, even when
             * it has moved since (down and motion in the same poll). */
            const float px = t[j].landed ? t[j].x0 : x, py = t[j].landed ? t[j].y0 : y;
            uint16_t nb = 0; uint32_t np = 0;
            const tc_button* fk = &lay[TC_FIRE_INDEX];
            const float fdx = (px - fk->x) * aspect, fdy = py - fk->y, frr = fk->r * 1.25f;
            if (fk->r > 0.0f && fdx * fdx + fdy * fdy <= frr * frr && !tc_role_taken(TC_ROLE_FIRE)) {
                f->role = TC_ROLE_FIRE;
            } else if (tc_hit(lay, px, py, aspect, &nb, &np)) {
                f->role = TC_ROLE_BUTTON;
            } else if (px < 0.40f && py > 0.33f && !tc_role_taken(TC_ROLE_LSTICK)) {
                f->role = TC_ROLE_LSTICK; s_ax = px; s_ay = py;
            } else if (px >= 0.40f) {
                f->role = TC_ROLE_LOOK;
            } else {
                f->role = TC_ROLE_IDLE;
            }
            f->lx = px; f->ly = py;
        }
        if (f->role == TC_ROLE_BUTTON) tc_hit(lay, x, y, aspect, &b, &pressed);
        if (f->role == TC_ROLE_LSTICK) {
            tx = x; ty = y; lseen = 1;
            *lx = tc_axis((x - s_ax) * aspect);
            *ly = tc_axis(y - s_ay);
        } else if (f->role == TC_ROLE_FIRE) {
            b |= lay[TC_FIRE_INDEX].mask; pressed |= 1u << TC_FIRE_INDEX;
            aim = 1;
            mx = (x - f->lx) * aspect / TC_AIM_RANGE; my = (y - f->ly) / TC_AIM_RANGE;
            float m = sqrtf(mx * mx + my * my);
            if (m > 1.0f) { mx /= m; my /= m; m = 1.0f; }
            if (m > TC_AIM_SLOP) {
                /* Finer near the middle, the camera's full speed at the edge. */
                const float u = (m - TC_AIM_SLOP) / (1.0f - TC_AIM_SLOP), v = u * (0.4f + 0.6f * u) * s_cam_sens;
                s_aim_x = mx / m * v; s_aim_y = my / m * v;
            }
        } else if (f->role == TC_ROLE_LOOK) {
            s_look_x += (x - f->lx) * aspect * TC_LOOK_COUNTS * s_cam_sens;
            s_look_y += (y - f->ly) * TC_LOOK_COUNTS * s_cam_sens;
            f->lx = x; f->ly = y;
        }
    }
    const tc_shown shown = { pressed, lseen, s_ax, s_ay, tx, ty, aim, mx, my };
    tc_lock(); s_shown = shown; tc_unlock();
    *buttons |= b;
    return pressed;
}

#if TC_HAVE_SDL
/* Fingers down, in screen coordinates, kept from SDL's touch events on the
 * window thread (under s_lk); the pad poll thread copies them. Each touch
 * gets its own id (s_serial), so a finger id SDL reuses after a lift starts a
 * new touch, and keeps where it landed. */
/* held_over: down while the controls were hidden (Settings open, a reset);
 * it is left out until it lifts, so it doesn't replay a drag or resume a stick. */
typedef struct { int64_t dev, sdl; int held_over; tc_touch t; } tc_contact;
static tc_contact s_ct[TC_FINGERS];
static int s_nct;
static int64_t s_serial;
void touch_controls_event(const union SDL_Event* e)
{
    if (e->type != SDL_FINGERDOWN && e->type != SDL_FINGERMOTION && e->type != SDL_FINGERUP) return;
    /* A finger id is only unique on its own touch device. */
    const int64_t dev = (int64_t)e->tfinger.touchId, sdl = (int64_t)e->tfinger.fingerId;
    tc_lock();
    int i = 0;
    while (i < s_nct && (s_ct[i].sdl != sdl || s_ct[i].dev != dev)) i++;
    if (e->type == SDL_FINGERUP) {
        if (i < s_nct) s_ct[i] = s_ct[--s_nct];
    } else if (e->type == SDL_FINGERDOWN || i == s_nct) {   /* a new touch (or motion we missed the down of) */
        if (i < s_nct || s_nct < TC_FINGERS) {
            if (i == s_nct) s_nct++;
            tc_contact* c = &s_ct[i];
            c->dev = dev; c->sdl = sdl; c->held_over = 0; c->t.id = ++s_serial; c->t.landed = 1;
            c->t.x = c->t.x0 = e->tfinger.x; c->t.y = c->t.y0 = e->tfinger.y;
        }
    } else {
        s_ct[i].t.x = e->tfinger.x; s_ct[i].t.y = e->tfinger.y;
    }
    tc_unlock();
}
static void tc_contacts_hold_over(void)
{
    tc_lock();
    for (int i = 0; i < s_nct; i++) s_ct[i].held_over = 1;
    tc_unlock();
}
#else
void touch_controls_event(const union SDL_Event* e) { (void)e; }   /* no SDL touch here */
static void tc_contacts_hold_over(void) {}
#endif

int touch_controls_poll(float aspect, uint16_t* buttons,
                        uint8_t* lx, uint8_t* ly, uint8_t* rx, uint8_t* ry)
{
#if TC_HAVE_SDL
    if (!touch_controls_active()) { touch_controls_reset(); return 0; }
    tc_lock(); const tc_frame fr = s_frame; tc_unlock();
    if (fr.aspect > 0.0f) aspect = fr.aspect;
    if (aspect <= 0.0f) aspect = 16.0f / 9.0f;
    const float fx0 = fr.x0, fy0 = fr.y0, fw = fr.x1 - fr.x0, fh = fr.y1 - fr.y0;
    tc_touch t[TC_FINGERS];
    int n = 0;
    {   /* The window thread's copy (touch_controls_event): SDL's own finger
         * records belong to the thread that delivers touches (Android's UI
         * thread), so the pad thread never reads them. */
        tc_lock();
        for (int j = 0; j < s_nct; j++) if (!s_ct[j].held_over) t[n++] = s_ct[j].t;
        tc_unlock();
    }
    for (int j = 0; j < n; j++) {   /* in the frame */
        t[j].x = (t[j].x - fx0) / fw; t[j].y = (t[j].y - fy0) / fh;
        t[j].x0 = (t[j].x0 - fx0) / fw; t[j].y0 = (t[j].y0 - fy0) / fh;
    }
    const uint32_t pressed = touch_controls_apply(t, n, aspect, buttons, lx, ly);
    touch_controls_sticks((double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(), rx, ry);
    /* The menu button: a new press opens the settings menu, as F1 does on a
     * keyboard (pushed as a key event for the window thread to handle). */
    { static uint32_t s_was; const tc_button* lay = tc_layout();
      for (int i = 0; i < TC_N; i++)
          if (lay[i].shape == TC_SHAPE_PILL && !lay[i].mask && (pressed >> i & 1u) && !(s_was >> i & 1u)) {
              SDL_Event ev; memset(&ev, 0, sizeof ev);
              ev.type = SDL_KEYDOWN; ev.key.state = SDL_PRESSED; ev.key.keysym.sym = SDLK_F1; ev.key.keysym.scancode = SDL_SCANCODE_F1;
              SDL_PushEvent(&ev);
              ev.type = SDL_KEYUP; ev.key.state = SDL_RELEASED; SDL_PushEvent(&ev);
          }
      s_was = pressed; }
    return n > 0;
#else
    (void)aspect; (void)buttons; (void)lx; (void)ly; (void)rx; (void)ry;
    return 0;
#endif
}
