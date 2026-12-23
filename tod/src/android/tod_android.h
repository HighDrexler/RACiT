/* Tools of Destruction on Android: what tod_android.cpp and tod_android_ui.cpp share with main.cpp. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* <files>/tod: the launcher's folder for the game (data/ under it is the working folder). */
const char* tod_android_root(void);
void tod_android_flush_log(void);

/* A start that fails says why: logcat / log.txt and a dialog (blocks until it is closed). */
void tod_android_error(const char* msg);

/* Back to the launcher and end this process (relaunch: the launcher starts the game again once this process is
 * gone -- the "back to the title screen" restart, restart.env read at that start). Does not return. */
void tod_android_leave(int relaunch) __attribute__((noreturn));

/* The frame clock's window pump on Android (main.cpp rsx_backend_pump): the settings rows the game's Options
 * page changed are applied here first (on the walker thread, as on Windows), then SDL's events. */
int tod_android_pump(void);

/* Which core each thread runs on (tod_cpus.cpp). tod_main calls it on the guest's main thread, right after tod.ini is in
 * the environment and before it makes any thread. */
void tod_cpus_start(void);

#ifdef __cplusplus
}
#endif
