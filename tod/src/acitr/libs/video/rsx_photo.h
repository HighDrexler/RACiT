/*
 * ps3recomp - photo mode (RaCACiT)
 *
 * The launcher's "Photo mode" mod (RACACIT_PHOTO_MODE=1) gives the game a
 * photo mode like the ones in Rift Apart and Spider-Man: the world stops, a
 * free camera flies around the scene, and a panel of tabs sets the shot --
 * lens, colour grading and filters, depth effects, frames, a stamp -- before
 * the picture is saved as a PNG without the panel.
 *
 * Opened with F2, from the Settings menu's first row, or with Select + R3 on a
 * controller; only while the title says play is going on (no loads, menus or
 * movies).
 *
 * Split in three:
 *   - this module (platform-neutral C + SDL2): the state, the input while it
 *     is open (the game then sees an idle pad, as with the Settings menu), the
 *     free camera's flight, the panel as overlay quads and the PNG writer;
 *   - the title (game/photo_mode.cpp): it stops and restarts the game's clock,
 *     hides Ratchet, and moves the game's camera to the free camera's through
 *     rsx_photo_view / rsx_photo_fov from a hook in its camera code;
 *   - the Vulkan backend: the photo pass (grading, filters, blur, frame bars)
 *     and the capture of the composed frame (rsx_vulkan_backend.c).
 *
 * Threads: rsx_photo_event on the window's event thread; rsx_photo_build and
 * rsx_photo_pass on the render worker; rsx_photo_view, rsx_photo_fov and
 * rsx_photo_title_* on the game thread. Shared state is behind one lock.
 */
#ifndef PS3RECOMP_RSX_PHOTO_H
#define PS3RECOMP_RSX_PHOTO_H

#include <stdint.h>
#include "rsx_host_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* RACACIT_PHOTO_MODE=1 (read once). */
int rsx_photo_enabled(void);

/* Photo mode is open (any thread). */
int rsx_photo_active(void);

/* ---- The title (game thread) ---------------------------------------------- */

/* Each frame: whether photo mode may open now (play is going on), and why not
 * when it may not ("Loading", "In a movie" ...). Photo mode closes by itself
 * when it stops being allowed. */
void rsx_photo_title_allow(int allowed, const char* why_not);

/* What the game can do in the Scene tab (title, once or each frame): rows it
 * cannot carry out are not shown. */
#define RSX_PHOTO_CAP_TIME 1u   /* freeze / slow the world (rsx_photo_scene.time_mode) */
#define RSX_PHOTO_CAP_HERO 2u   /* hide the player (rsx_photo_scene.hide_hero)        */
void rsx_photo_title_caps(unsigned caps);

/* What the scene should be like this frame; the title applies it. */
typedef struct rsx_photo_scene {
    int active;        /* photo mode is open                                   */
    int time_mode;     /* 0 frozen, 1 slow motion (a quarter), 2 running        */
    int hide_hero;     /* 1: the player character is hidden                    */
    int hide_hud;      /* 1: the game's HUD is hidden                           */
} rsx_photo_scene;
void rsx_photo_title_scene(rsx_photo_scene* out);

/* The game's camera for this frame: unit rows right, up and forward (world
 * space, Y up, right = up x forward) and its position. While photo mode is
 * open they are replaced by the free camera's and 1 is returned; the first
 * call after opening takes the game's camera as the starting point. */
int rsx_photo_view(float right[3], float up[3], float fwd[3], float pos[3]);
/* The field of view (degrees, as the title's camera states it): replaced
 * while open (returns 1). */
int rsx_photo_fov(float* fov);

/* ---- Window side ------------------------------------------------------------ */

/* One SDL event (event thread). Returns 1 when photo mode took it. */
union SDL_Event;
int rsx_photo_event(const union SDL_Event* e);

/* Open or close (event thread; `src` is logged). */
void rsx_photo_open(int open, const char* src);

/* Select + R3 on a controller (cellPad.c, guest threads): opens it at the next
 * event pump. */
void rsx_photo_request_open(void);

/* Select + R3 was pressed and photo mode opens at the next pump: the pad
 * already reads idle for the game (rsx_host_ui_capturing). */
int rsx_photo_open_pending(void);

/* Run once per event pump (event thread): a pending open, hold-to-repeat on
 * the panel, the test hook's held keys, closing when play stops. */
void rsx_photo_pump(void);

/* Anything to draw: open, or a notice ("Photo saved ...") still up. */
int rsx_photo_visible(void);

/* The overlay's scale from window points to pixels (the mouse). */
void rsx_photo_set_hit_scale(float sx, float sy);

/* Where the game's picture sits in the window (x, y, w, h) and the crop
 * rsx_photo_pass chose inside it: the panel and the frame's decorations are
 * placed from them. */
void rsx_photo_set_view(const int view[4], const int crop[4]);

/* The overlay while open: the panel (unless hidden), grid, toast and flash,
 * and the frame's decorations (border, stamp). `for_capture`: only what the
 * photo itself holds. Same contract as rsx_host_ui_build. */
int rsx_photo_build(const rsx_ui_font* f, float atlas_w, float atlas_h, int sw, int sh,
                    rsx_ui_vtx* out, int cap, int for_capture);

/* The photo pass's parameters (render worker): 24 floats for the shader's
 * push constants (see k_photo_ps in rsx_vulkan_backend.c), and the crop: the
 * part of a gw x gh picture the frame keeps (x, y, w, h, relative to the
 * picture). Returns 0 when photo mode is closed. */
int rsx_photo_pass(float par[24], int gw, int gh, int crop[4]);

/* A photo was asked for (render worker): 1 once per request. */
int rsx_photo_take_request(void);

/* The captured frame (render worker): RGBA8 rows of `stride` bytes; the crop
 * (x, y, w, h) is saved as a PNG on a thread of its own. */
void rsx_photo_save(const unsigned char* rgba, int w, int h, int stride, const int crop[4]);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_RSX_PHOTO_H */
