/* What the companion screen shows of the running game, copied once every few frames on the main game thread
 * (nexus_state.cpp). Read it from any thread with nexus_state_get(). */
#ifndef NEXUS_STATE_H
#define NEXUS_STATE_H
#include <stdint.h>

enum { NEXUS_WHEEL_SLOTS = 24, NEXUS_WEAPONS = 16 };

struct nexus_state {
    uint64_t at_us;                    /* when it was read (ps3_qpc_us); 0 = never */
    int level;                         /* discord_rpc.cpp's table: 2 the first level .. 8 the Netherverse; 1 menu, 0 none */
    int mode;                          /* the game's own state machine: 2 play, 6 pause and menus, 14 movie; -1 unknown */
    int hero_ok;                       /* the player was found: hero[] is his */
    int ratchet;                       /* ... and he is Ratchet, not Clank */
    int locked;                        /* ... and a scene holds the controls */
    uint32_t hero[5];                  /* float bits: x, y (up), z, then the world matrix row 0's x and z */
    int weapon;                        /* the weapon in his hand, -1 unknown */
    int slots[NEXUS_WHEEL_SLOTS];      /* the weapons he owns, in the game's order; -1 empty */
};

#ifdef __cplusplus
extern "C" {
#endif
void nexus_state_get(struct nexus_state* out);
int  nexus_state_equip(int weapon);    /* 1: taken, done within a second on the game's thread or dropped */
int  nexus_state_movie(void);          /* a full-screen movie is running now (any thread) */
void nexus_frame_end(void);            /* stubs.cpp nexus_varstep: every frame's end, main thread, before the game's limiter */
void nexus_state_sample(void);         /* frame_pace.cpp calls it there */
#ifdef __cplusplus
}
#endif
#endif
