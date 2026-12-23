/*
 * Android only: what ToD's host code takes from <windows.h>, force-included into every port source (CMakeLists.txt)
 * and reached through src/android/winshim/windows.h. The runtime's compat layer (ps3recomp/runtime/platform:
 * threads, events, timers, QueryPerformanceCounter, interlocked ops, MSVC spellings) does most of it; this adds
 * the few calls the port uses beyond it:
 *   - the keyboard and mouse buttons (GetAsyncKeyState), read from SDL: a Bluetooth or USB keyboard works with
 *     the port's KEY_* bindings as on Windows
 *   - window geometry (HWND, POINT, RECT): there is no desktop, the calls report failure and their callers skip
 *   - GetProcessTimes, CreateWaitableTimerExW
 * No ImGui, no GDI, no DirectX: those files are left out of the Android build or guarded where they are used.
 */
#ifndef TOD_WIN_EXTRA_H
#define TOD_WIN_EXTRA_H
#ifdef __ANDROID__

#include "win32_compat.h"    /* ps3recomp/runtime/platform */
#include "msvc_compat.h"
#include "host_intrin.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void* HWND;
typedef void* HDC;
typedef struct { LONG x, y; } POINT;
typedef struct { LONG left, top, right, bottom; } RECT;
static inline HWND GetForegroundWindow(void)                 { return (HWND)0; }
static inline BOOL GetClientRect(HWND w, RECT* r)            { (void)w; if (r) memset(r, 0, sizeof *r); return FALSE; }
static inline BOOL GetCursorPos(POINT* p)                     { if (p) p->x = p->y = 0; return FALSE; }
static inline BOOL ScreenToClient(HWND w, POINT* p)           { (void)w; (void)p; return FALSE; }
static inline BOOL ClientToScreen(HWND w, POINT* p)           { (void)w; (void)p; return FALSE; }

/* The keyboard's and the mouse buttons' state now: 0x8000 while down (SDL's keyboard state). */
SHORT tod_android_key_state(int vk);   /* tod_win_extra.cpp */
#define GetAsyncKeyState(vk) tod_android_key_state(vk)

/* The process's creation time is not kept: callers fall back (TOD_MOUSE_FAKE's clock starts at 0). */
static inline BOOL GetProcessTimes(HANDLE p, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u)
{ (void)p; (void)c; (void)e; (void)k; (void)u; return FALSE; }

#ifndef TIMER_ALL_ACCESS
#define TIMER_ALL_ACCESS 0x1F0003
#endif
static inline HANDLE CreateWaitableTimerExW(void* sa, LPCWSTR name, DWORD flags, DWORD access)
{ (void)name; (void)flags; (void)access; return CreateWaitableTimerA(sa, FALSE, NULL); }

/* Windows virtual-key codes (WinUser.h), the port's key bindings' names for keys. */
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_CANCEL 0x03
#define VK_MBUTTON 0x04
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_CLEAR 0x0C
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_PAUSE 0x13
#define VK_CAPITAL 0x14
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_SNAPSHOT 0x2C
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_LWIN 0x5B
#define VK_RWIN 0x5C
#define VK_APPS 0x5D
#define VK_NUMPAD0 0x60
#define VK_NUMPAD1 0x61
#define VK_NUMPAD2 0x62
#define VK_NUMPAD3 0x63
#define VK_NUMPAD4 0x64
#define VK_NUMPAD5 0x65
#define VK_NUMPAD6 0x66
#define VK_NUMPAD7 0x67
#define VK_NUMPAD8 0x68
#define VK_NUMPAD9 0x69
#define VK_MULTIPLY 0x6A
#define VK_ADD 0x6B
#define VK_SEPARATOR 0x6C
#define VK_SUBTRACT 0x6D
#define VK_DECIMAL 0x6E
#define VK_DIVIDE 0x6F
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72
#define VK_F4 0x73
#define VK_F5 0x74
#define VK_F6 0x75
#define VK_F7 0x76
#define VK_F8 0x77
#define VK_F9 0x78
#define VK_F10 0x79
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_F13 0x7C
#define VK_F14 0x7D
#define VK_F15 0x7E
#define VK_F16 0x7F
#define VK_F17 0x80
#define VK_F18 0x81
#define VK_F19 0x82
#define VK_F20 0x83
#define VK_F21 0x84
#define VK_F22 0x85
#define VK_F23 0x86
#define VK_F24 0x87
#define VK_NUMLOCK 0x90
#define VK_SCROLL 0x91
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#define VK_OEM_1 0xBA
#define VK_OEM_PLUS 0xBB
#define VK_OEM_COMMA 0xBC
#define VK_OEM_MINUS 0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2 0xBF
#define VK_OEM_3 0xC0
#define VK_OEM_4 0xDB
#define VK_OEM_5 0xDC
#define VK_OEM_6 0xDD
#define VK_OEM_7 0xDE
#define VK_OEM_102 0xE2

#ifdef __cplusplus
}
#endif
#endif /* __ANDROID__ */
#endif /* TOD_WIN_EXTRA_H */
