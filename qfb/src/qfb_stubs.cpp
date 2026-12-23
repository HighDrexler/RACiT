/*
 * Quest for Booty: no-op stand-ins for the Tools of Destruction features that src/input/host_input.cpp
 * (shared with the ToD port) calls. Each of those features reads or writes ToD guest addresses (the hero,
 * Lua natives, weapon tables, the render camera), so none of them is built into qfb.exe until its QfB
 * counterpart is found. Every function here does nothing and reports "off".
 */
#include <stdint.h>

struct CellPadHostInput;

extern "C" {
void tod_bot_init(void) {}
int  tod_bot_apply(CellPadHostInput*) { return 0; }
void tod_autopilot_init(void) {}
int  tod_autopilot_apply(CellPadHostInput*) { return 0; }
void tod_cheat_init(void) {}
void tod_cheat_poll(int) {}
/* tod_cine_skip_poll: src/stubs/qfb_cine_skip.cpp (START skips an in-engine cutscene) */
/* tod_overlay_pad_feed / tod_overlay_open: src/ui/qfb_ui.cpp (RACiT's Settings menu) */
/* tod_ds_poll: src/input/qfb_dualsense.cpp (DualSense Plus) */
void tod_combat_poll(void) {}
/* tod_photo_enabled / _active / _pad / _tick: src/stubs/qfb_photo_cam.cpp; tod_photo_looking: src/ui/qfb_ui.cpp
 * (RACiT photo mode, ACiT's rsx_photo.c) */
}
