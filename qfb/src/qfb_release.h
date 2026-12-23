/*
 * Quest for Booty: everything that differs between the game's releases.
 *
 * A static recompile is tied to one EBOOT, so each release gets its own exe, as RACiT does for
 * its European disc (RaCACiT_BCES00511.exe): the launcher picks the exe for the dump it finds.
 * This header is the one place a release's guest addresses live. QFB_RELEASE picks the set at
 * compile time (CMake -DQFB_RELEASE=<title id>; default the European disc).
 *
 * Adding a release (the US one when it arrives):
 *   1. decrypt its EBOOT, run ppu_loader, then tools/qfb_match.py against BCES00301 for every
 *      address below (the "ToD" notes say which function each one is);
 *   2. add a block here with its title id, the EBOOT size and the check words;
 *   3. lift it with tools/lift_ppu.ps1 (-Elf, -OutDir, -Recomp: its own folders; it splits the TOC-switch
 *      linker stubs out with tools/qfb_split_stubs.py) / tools/lift_spu.ps1, and build with
 *      -DQFB_RELEASE=<title id> into its own build tree (tools/build_qfb.cmd: QFB_BUILD_DIR, QFB_RECOMP_DIR);
 *   4. not here yet (2026-12-14), each with the EU address in its file: the photo camera and Ratchet's hide
 *      (src/stubs/qfb_photo_cam.cpp), the SCREAM sound start (src/stubs/qfb_ds_sound.cpp), the weapon and player
 *      state (src/input/qfb_dualsense.cpp) and the three lifted renames (CMakeLists.txt qfb_lift_renames).
 *
 * qfb_release_check() (qfb_main.cpp) compares the check words against the loaded EBOOT, so an exe
 * started on another release's dump stops with a clear message instead of running wrong code.
 */
#ifndef QFB_RELEASE_H
#define QFB_RELEASE_H

#include <stdint.h>

#define QFB_RELEASE_BCES00301 1      /* European disc, version 01.01 */
#define QFB_RELEASE_NPUA80145 2      /* USA PlayStation Store release, version 01.00: the main build (2026-12-14) */

#ifndef QFB_RELEASE
#define QFB_RELEASE QFB_RELEASE_NPUA80145
#endif

/* Function names from addresses: QFB_FN(005601A8) = func_005601A8, QFB_FN_LIFTED(...) = func_..._lifted. */
#define QFB_CAT3_(a, b, c) a##b##c
#define QFB_FN_(hex) QFB_CAT3_(func_, hex, )
#define QFB_FNL_(hex) QFB_CAT3_(func_, hex, _lifted)

#if QFB_RELEASE == QFB_RELEASE_BCES00301

#define QFB_TITLE_ID        "BCES00301"
#define QFB_RELEASE_NAME    "BCES00301 1.01 (Europe, disc)"

/* Lua 5.1 error handling (src/stubs/lua_eh.cpp; lift hooks in tools/lift_ppu.ps1).
 * luaD_rawrunprotected: frame 0x2C0, lua_longjmp at +0x70, status at +0x294, return address after its bctrl. */
#define QFB_LUA_RAWRUN          0x005601A8u
#define QFB_LUA_RAWRUN_FN       func_005601A8
#define QFB_LUA_RAWRUN_LIFTED   func_005601A8_lifted
#define QFB_LUA_RAWRUN_FRAME    0x2C0u
#define QFB_LUA_RAWRUN_RET      0x00560210u
#define QFB_LUA_LONGJMP         0x006FF864u
#define QFB_LUA_LONGJMP_FN      func_006FF864
#define QFB_LUA_LONGJMP_LIFTED  func_006FF864_lifted

/* Edge zlib (src/kernel/edgezlib_native.cpp): return address of the push call in
 * edgeZlibAddInflateQueueElement (0x6C25A8; the bl at 0x6C2670). */
#define QFB_EDGEZLIB_PUSH_LR    0x006C2674u

/* The game's 100 ms sleep right after sys_raw_spu_create (func_00492A98: syscall 160, then the ms-sleep wrapper
 * func_0048E858(100), which returns here); qfb_main.cpp guest_usleep_hook skips it. */
#define QFB_RAWSPU_SLEEP_LR     0x00492ACCu

/* In-engine cutscene skip (src/stubs/qfb_cine_skip.cpp): the two globals ToD's skip reads (ToD 0x88B0EC / 0x8A6EF8),
 * from the same accessors in QfB: func_00065670 (ToD 0x7B3E0) lwz -0x5364(r2), TOC 0x8400E8; func_003A9870 (ToD
 * 0x4C3428, identical code) lwz 0x3A2C(r2), TOC 0x84DA0C. */
#define QFB_CINE_T_SLOT         0x0083AD84u
#define QFB_CINE_P_SLOT         0x00851438u
/* T+0x78 = 1 while a cutscene plays (ToD: T+0x74). Run cine1 (prologue intro, 3,979 frames): 0 before, 1 while it
 * played, 0 once START ended it (the game skips this one by itself); T+0x74 stayed 0. */
#define QFB_CINE_FLAG_OFF       0x78u

/* Photo mode (src/stubs/qfb_photo_cam.cpp), DualSense Plus (src/input/qfb_dualsense.cpp), DS speaker
 * (src/stubs/qfb_ds_sound.cpp). The hooked functions are renamed in the lift (CMakeLists.txt QFB_LIFT_RENAMES). */
#define QFB_HEX_CAM_A           00481B60          /* camera finisher (ToD func_005996D8) */
#define QFB_HEX_CAM_B           00481C78          /* the same, for func_00423720's camera */
#define QFB_HEX_COMPONENT       0057E6D8          /* an object's component r4 */
#define QFB_HEX_SCREAM_PLAY     005DA3F0          /* SCREAM: play a bank sound by index (ToD func_006EC318) */
/* Android (src/android/tod_cpus.cpp): the job library's wait loop, its tick (ToD func_005AC4F8, the same code but a TOC
 * stub call) and "done yet?" (ToD func_007E5AA8, identical); renamed in the lift on Android only (CMakeLists.txt). */
#define QFB_HEX_JOB_TICK        00493C70
#define QFB_HEX_JOB_DONE        006C40D0
#define QFB_TOC_MAIN            0x0084DA0Cu
#define QFB_CLOCK_SLOT          0x0084B330u       /* -> the game clock G */
#define QFB_PART_TAB_SLOT       0x00854DF8u       /* -> the entity table Ratchet's hide walks */
#define QFB_PLAYER_RECS_SLOT    0x008419E4u
#define QFB_HANDLE_MASK_SLOT    0x008419B8u
#define QFB_HANDLE_SHIFT_SLOT   0x008419BCu
#define QFB_ENT_TAB_SLOT        0x008419C0u
#define QFB_WEAP_ENT_TAB_SLOT   0x0085051Cu

/* Words the EBOOT must hold for this exe to run it: the hooked functions' first instructions. */
#define QFB_CHECK_WORDS { \
    { 0x005601A8u, 0xF821FD41u },   /* luaD_rawrunprotected: stdu r1,-0x2C0(r1) */ \
    { 0x006FF864u, 0x3863000Fu },   /* longjmp: addi r3,r3,15                   */ \
    { 0x006C25A8u, 0xF821FF21u },   /* edgeZlibAddInflateQueueElement: stdu r1,-0xE0(r1) */ \
}

#elif QFB_RELEASE == QFB_RELEASE_NPUA80145

/* USA PlayStation Store release (NPUA80145, PARAM.SFO version 01.00; decrypted EBOOT 10,062,784 bytes, SHA-1
 * 14b847fa...0813851c). The same code as the European 1.01 with small shifts: every address below came from
 * tools/qfb_eu2us.py (code: the aligned function's normalised code 100% equal; data: every reference in the EU
 * code, moved and decoded in the US code, agreed). TOCs: 0x8400F0 / 0x84DA18 / 0x85DA00 (EU 0x8400E8 / 0x84DA0C /
 * 0x85DA08). The SPU programs are byte for byte the European ones (the policy module at 0x7DD700, tools/qfb_spu.py). */
#define QFB_TITLE_ID        "NPUA80145"
#define QFB_RELEASE_NAME    "NPUA80145 1.00 (USA, PlayStation Store)"
/* A store title: no disc_only/ folder; it boots as installed to the hard drive and reads /dev_hdd0/game/NPUA80145/,
 * served from <disc root>/PS3_GAME (qfb_main.cpp sets PS3_DISCGAME_BOOT=0 and PS3_HDD_GAME_FROM_DISC). The dump is the
 * extracted package (PARAM.SFO + USRDIR with the decrypted EBOOT.elf) as <disc root>/PS3_GAME. */
#define QFB_STORE_TITLE     1

#define QFB_LUA_RAWRUN          0x00560090u
#define QFB_LUA_RAWRUN_FN       func_00560090
#define QFB_LUA_RAWRUN_LIFTED   func_00560090_lifted
#define QFB_LUA_RAWRUN_FRAME    0x2C0u
#define QFB_LUA_RAWRUN_RET      0x005600F8u
#define QFB_LUA_LONGJMP         0x006FF744u
#define QFB_LUA_LONGJMP_FN      func_006FF744
#define QFB_LUA_LONGJMP_LIFTED  func_006FF744_lifted

#define QFB_EDGEZLIB_PUSH_LR    0x006C255Cu       /* EU 0x6C2674 (function 0x6C2490, EU 0x6C25A8) */

#define QFB_RAWSPU_SLEEP_LR     0x0049294Cu       /* EU 0x492ACC (func_00492918, sleep func_0048E6D8) */

#define QFB_CINE_T_SLOT         0x0083AD84u       /* same as EU */
#define QFB_CINE_P_SLOT         0x00851430u       /* EU 0x851438 */
#define QFB_CINE_FLAG_OFF       0x78u

#define QFB_HEX_CAM_A           004819E0          /* EU 00481B60 */
#define QFB_HEX_CAM_B           00481AF8          /* EU 00481C78 */
#define QFB_HEX_COMPONENT       0057E5C0          /* EU 0057E6D8 */
#define QFB_HEX_SCREAM_PLAY     005DA2D8          /* EU 005DA3F0 */
#define QFB_HEX_JOB_TICK        00493AF0          /* EU 00493C70 (ToD func_005AC4F8) */
#define QFB_HEX_JOB_DONE        006C3FB8          /* EU 006C40D0 (ToD func_007E5AA8) */
#define QFB_TOC_MAIN            0x0084DA18u
#define QFB_CLOCK_SLOT          0x0084B33Cu       /* EU 0x84B330 */
#define QFB_PART_TAB_SLOT       0x00854DF0u       /* EU 0x854DF8 */
#define QFB_PLAYER_RECS_SLOT    0x008419E4u       /* the four player globals did not move */
#define QFB_HANDLE_MASK_SLOT    0x008419B8u
#define QFB_HANDLE_SHIFT_SLOT   0x008419BCu
#define QFB_ENT_TAB_SLOT        0x008419C0u
#define QFB_WEAP_ENT_TAB_SLOT   0x00850514u       /* EU 0x85051C */

#define QFB_CHECK_WORDS { \
    { 0x00560090u, 0xF821FD41u },   /* luaD_rawrunprotected: stdu r1,-0x2C0(r1) */ \
    { 0x006FF744u, 0x3863000Fu },   /* longjmp: addi r3,r3,15                   */ \
    { 0x006C2490u, 0xF821FF21u },   /* edgeZlibAddInflateQueueElement: stdu r1,-0xE0(r1) */ \
}

#else
#error "QFB_RELEASE: unknown release (see src/qfb_release.h)"
#endif

#define QFB_FN_CAM_A            QFB_FN_(QFB_HEX_CAM_A)
#define QFB_FN_CAM_A_LIFTED     QFB_FNL_(QFB_HEX_CAM_A)
#define QFB_FN_CAM_B            QFB_FN_(QFB_HEX_CAM_B)
#define QFB_FN_CAM_B_LIFTED     QFB_FNL_(QFB_HEX_CAM_B)
#define QFB_FN_COMPONENT        QFB_FN_(QFB_HEX_COMPONENT)
#define QFB_FN_SCREAM_PLAY      QFB_FN_(QFB_HEX_SCREAM_PLAY)
#define QFB_FN_SCREAM_PLAY_LIFTED QFB_FNL_(QFB_HEX_SCREAM_PLAY)
#define QFB_FN_JOB_TICK         QFB_FN_(QFB_HEX_JOB_TICK)
#define QFB_FN_JOB_TICK_LIFTED  QFB_FNL_(QFB_HEX_JOB_TICK)
#define QFB_FN_JOB_DONE         QFB_FN_(QFB_HEX_JOB_DONE)
#define QFB_FN_JOB_DONE_LIFTED  QFB_FNL_(QFB_HEX_JOB_DONE)

#endif /* QFB_RELEASE_H */
