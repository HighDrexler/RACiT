/*
 * tod_photo.h -- RACiT photo mode in Tools of Destruction (the launcher's Photo mode mod, RACACIT_PHOTO_MODE=1).
 *
 * The same photo mode as in RACiT's A Crack in Time and Into the Nexus (rac-acit tools/ps3recomp/libs/video/rsx_photo.c,
 * game/photo_mode.cpp): the world stops, a free camera flies round the scene, a panel of tabs sets the shot (lens,
 * colour grading and filters, focus blur, frames, a stamp) and the picture is saved as a PNG without the panel.
 * Opened with F2, Select + R3 on a controller, or Photo mode on the F1 page's System tab.
 *
 * Split in three, as there:
 *   - src/ui/tod_photo.cpp: the state, the input while it is open (the game then reads an idle pad, as with the F1
 *     page), the free camera's flight, the panel (Dear ImGui over the present) and the PNG writer;
 *   - src/stubs/photo_cam.cpp: the game -- the render camera hook (func_005996D8), the clock, Ratchet, what allows it;
 *   - the D3D12 engine: the photo pass (ps3recomp/libs/video/rsx_photo_pass.h) and the capture (RsxD3D12Photo), and
 *     the HUD's draws left out (g_rsx_photo_hide_ui, rsx_draw_engine.c).
 * Threads: tod_photo_message on the window thread, tod_photo_pad / tod_photo_tick and the camera hook on the guest
 * thread, the pass callbacks and tod_photo_draw on the thread that encodes the frame, the save on the walker thread.
 */
#ifndef TOD_PHOTO_H
#define TOD_PHOTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int  tod_photo_enabled(void);                 /* RACACIT_PHOTO_MODE=1 (read once) */
int  tod_photo_active(void);                  /* open (any thread) */
void tod_photo_open(int open, const char* src);
void tod_photo_install(void);                 /* the engine's pass callbacks (main.cpp, after the window) */

/* Window thread: one message while it is open (or F2 to open it). 1 = taken. */
int  tod_photo_message(void* hwnd, unsigned msg, uintptr_t wp, intptr_t lp, intptr_t* result);
/* The right mouse button looks: the cursor is held (the game's mouse code leaves it alone meanwhile). */
int  tod_photo_looking(void);

/* Guest thread, once per pad poll (host_input.cpp): the real pad -- CELL_PAD_CTRL_* buttons, sticks and triggers
 * (lx ly rx ry l2 r2, 128 = centre) -- and the test script. Select + R3 opens it. */
void tod_photo_pad(uint32_t buttons, const uint8_t an[6], int connected);

/* Encode thread, inside the overlay's ImGui frame: the panel, grid, frame, toast and flash (w x h window pixels, k = the
 * overlay's scale). Anything to draw: open, or a notice still up. */
int  tod_photo_visible(void);
void tod_photo_draw(float w, float h, float k);

/* ---- the game's side (src/stubs/photo_cam.cpp) ------------------------------------------------------------------- */
/* Each tick: whether it may open now and why not. Photo mode closes by itself when it stops being allowed. */
void tod_photo_title_allow(int allowed, const char* why_not);
/* What the scene should be like: time 0 frozen / 1 slow / 2 running, Ratchet hidden. 0 = closed. */
int  tod_photo_title_scene(int* time_mode, int* hide_hero);
/* The render camera's axes this frame (world, unit, right = hd * (up x forward) with Y up) and its position; replaced by
 * the free camera's while open (1). The first call after opening takes the game's camera as the start. */
int  tod_photo_view(float right[3], float up[3], float fwd[3], float pos[3], float hd);
/* The field of view (degrees, horizontal): replaced while open (1). */
int  tod_photo_fov(float* fov);
/* The camera hook ran for the render camera (its time, for "available"). */
void tod_photo_hooked(void);
/* Guest thread, once per pad poll: allow, clock, Ratchet, HUD (photo_cam.cpp). */
void tod_photo_tick(void);

#ifdef __cplusplus
}
#endif

#endif /* TOD_PHOTO_H */
