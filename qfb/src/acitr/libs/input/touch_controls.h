/*
 * ps3recomp - on-screen touch controls (phones without a gamepad)
 *
 * A fixed DualShock-style layout in normalised screen coordinates (x and y in
 * 0..1 of the presented frame). cellPad merges the touches into port 0; the
 * Vulkan backend draws the same layout over the frame, so what is drawn and
 * what is hit always agree.
 *
 *   left third, lower 2/3  floating left stick (anchors where the thumb lands)
 *   the rest of the right side  camera: a swipe turns it as the mouse does
 *   bottom-right           cross / circle / square / triangle
 *   bottom-left of centre  d-pad
 *   top corners            L1 L2 / R1 R2, L3 / R3 below
 *   top centre             SELECT, the settings menu, START
 *
 * RACACIT_TOUCH_SIZE=<percent> scales the buttons (60-160), and
 * RACACIT_TOUCH_OPACITY=<percent> fades the overlay (15-100).
 *
 * A finger keeps the part it landed on until it lifts, so a stick or camera
 * drag never presses a button it crosses.
 *
 * Enabled by default on Android and iOS, elsewhere with RACACIT_TOUCH=1;
 * RACACIT_TOUCH=0 turns it off. It is also hidden while a real gamepad is
 * connected (a phone controller, or the built-in controls of a handheld).
 */
#ifndef PS3RECOMP_TOUCH_CONTROLS_H
#define PS3RECOMP_TOUCH_CONTROLS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { TC_SHAPE_CROSS, TC_SHAPE_CIRCLE, TC_SHAPE_SQUARE, TC_SHAPE_TRIANGLE,
       TC_SHAPE_UP, TC_SHAPE_DOWN, TC_SHAPE_LEFT, TC_SHAPE_RIGHT,
       TC_SHAPE_PILL, TC_SHAPE_STICK,
       TC_SHAPE_FIRE /* 0.1.0: fire (R1) and, dragged, the camera -- aim while shooting with one thumb */ };

typedef struct {
    float    x, y;      /* centre, normalised (x of width, y of height)  */
    float    r;         /* radius as a fraction of the frame HEIGHT      */
    int      shape;
    uint16_t mask;      /* CELL_PAD_CTRL_* bit (0 for the sticks)        */
} tc_button;

/* The mode, changed at once from the in-game menu: 0 off, 1 auto (hidden while a gamepad is
 * connected), 2 always. Starts from RACACIT_TOUCH. */
void touch_controls_set_mode(int mode);
/* 1 when the overlay should be drawn and polled this frame. */
int  touch_controls_active(void);
/* The layout; returns the count. Same array every call. */
int  touch_controls_layout(const tc_button** out);
/* Read the current touches. Fills buttons (CELL_PAD_CTRL_* mask) and the
 * stick bytes (128 = centre) only for what touches are doing (the right stick:
 * touch_controls_sticks); returns 1 when any finger is down. `aspect` = frame width / height. */
int  touch_controls_poll(float aspect, uint16_t* buttons,
                         uint8_t* lx, uint8_t* ly, uint8_t* rx, uint8_t* ry);
/* One finger on the screen, in frame coordinates (0..1). */
/* landed: x0, y0 hold where it touched down (its part is chosen there);
 * otherwise x, y are used for that too. id is unique for each touch. */
typedef struct { int64_t id; float x, y; float x0, y0; int landed; } tc_touch;
/* The part of touch_controls_poll that is not SDL: the fingers down now, each
 * keeping the part it landed on (a button, the left stick or the camera) until
 * it is no longer in the list. Fills buttons and the left stick as poll does,
 * adds camera drags to what touch_controls_look hands out, and returns the
 * pressed layout indices. Tests call it directly. */
uint32_t touch_controls_apply(const tc_touch* t, int n, float aspect, uint16_t* buttons,
                              uint8_t* lx, uint8_t* ly);
/* Camera motion since the last call, in mouse counts (cellPad feeds it to
 * the mouse camera path, game/desktop_mouse.cpp). Returns 1 while the touch
 * controls are up: touch is then the pointer, as a captured mouse is. */
int  touch_controls_look(int* dx, int* dy);
/* For a game whose cameras only take the right stick: camera swipes become its deflection instead of mouse counts,
 * `full` counts a second (700 = one screen height) for the camera's full speed; 0 = mouse counts, the default.
 * lo, hi: where that game's camera begins to turn and where it reaches full speed (0.35 and 0.70 in A Crack in Time,
 * the default, Tools of Destruction and Quest for Booty). The fire button's stick uses them in every game.
 * From the pad poll thread. */
void touch_controls_set_look_stick(float lo, float hi, float full);
/* The right stick: the fire button's stick and, with `full` set, the swipes. now: seconds. Written only while it is
 * off its centre. touch_controls_poll calls it; tests call it directly after touch_controls_apply. */
void touch_controls_sticks(double now, uint8_t* rx, uint8_t* ry);
/* For the overlay: bitmask of layout indices currently pressed, and the left
 * stick (anchor + thumb, normalised; valid when *active). */
uint32_t touch_controls_pressed(void);
void touch_controls_stick(int* active, float* ax, float* ay, float* tx, float* ty);
/* Both of the above from one update, for the overlay. */
void touch_controls_shown(uint32_t* pressed, int* active, float* ax, float* ay, float* tx, float* ty);
/* The fire button's stick, for the overlay: 1 while it is held, and the thumb's place in it (-1..1). */
int touch_controls_aim(float* dx, float* dy);
/* The presenter: where the frame is on the screen (normalised x0,y0-x1,y1)
 * and its shape there (width / height in pixels). Touches are mapped into it. */
void touch_controls_set_frame(float x0, float y0, float x1, float y1, float aspect);
/* The overlay's opacity, 0.15-1 (RACACIT_TOUCH_OPACITY). */
float touch_controls_opacity(void);
/* Gamepad presence, reported by the pad backend (hides the overlay). */
void touch_controls_set_gamepad(int connected);
/* Forgets every finger and any camera motion not yet taken (the pad poll
 * thread): while the controls are hidden, so a finger held across Settings
 * or a controller connecting starts over instead of jumping. */
void touch_controls_reset(void);
/* SDL touch events from the window thread's event loop (finger down, motion,
 * up); the controls read their fingers from these. Ignores other events. */
union SDL_Event;
void touch_controls_event(const union SDL_Event* e);

#ifdef __cplusplus
}
#endif
#endif
