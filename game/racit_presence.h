/*
 * RACiT Discord Rich Presence core (Windows). The same file in all four games:
 *   rac-acit/game, rac-nexus/game, rac-tod/src/discord, rac-qfb/src/discord
 * Change one, copy it to the others. Each game only supplies its level table and a
 * function that says what is happening now (presence::Status).
 *
 * What a profile shows:
 *   Ratchet & Clank Future: Tools of Destruction      the game (activity "name")
 *   Metropolis, Kerwan                                the place
 *   Playing as Ratchet                                what is going on
 *   [picture of the place] [badge]  time played
 *
 * How it talks to Discord: the local named pipe of the Discord app
 * (\\.\pipe\discord-ipc-0..9): a handshake, then SET_ACTIVITY. No SDK; nothing leaves this
 * PC except through the Discord app. All on one low-priority thread that touches no game,
 * render or audio lock; every pipe operation has a timeout. No Discord: it looks again
 * every 10 s without a word in the log.
 *
 * Two things are read back from Discord's reply, so a profile is never blank or misnamed:
 *  - the name: a Discord app that ignores or refuses the activity's own name shows the
 *    application's ("RACiT"), so the game's short title goes in front of the place.
 *  - the picture: a key that is not uploaded to the application comes back without a
 *    picture; the next one is used (the place's -> its alternative -> the game's -> "logo").
 * Pictures: https://discord.com/developers/applications -> RACiT -> Rich Presence -> Art
 * Assets; the file name is the key.
 *
 * Environment, for developers: RACIT_DISCORD_LOG=1 prints what is sent and answered,
 * RACIT_DISCORD_PIPE=<prefix> another pipe (a mock server, tools/discord_mock_test.cpp).
 *
 *   Copyright (c) 2026 HighDrexler
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a copy
 *   of this software and associated documentation files (the "Software"), to deal
 *   in the Software without restriction, including without limitation the rights
 *   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 *   copies of the Software, and to permit persons to whom the Software is
 *   furnished to do so, subject to the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included in all
 *   copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 *   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 *   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 *   SOFTWARE.
 */
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <set>
#include <string>

namespace presence {

/* All pointers: strings that live as long as the program (tables, literals); null = none. */
struct Status {
    const char* place = nullptr;       /* "Metropolis, Kerwan" */
    const char* doing = nullptr;       /* "Playing as Ratchet" */
    const char* image = nullptr;       /* picture key; null = the game's own */
    const char* image_alt = nullptr;   /* used when `image` is not uploaded */
    const char* badge = nullptr;       /* small round picture */
    const char* badge_text = nullptr;
};

struct Config {
    const char* app_id;                /* digits; "", "0" or anything else = off */
    const char* title;                 /* full name of the game */
    const char* short_title;           /* in front of the place when Discord does not take `title` */
    const char* caption;               /* text over the picture; null = the place */
    const char* logo;                  /* picture of the game: menus, and when a place has none */
    const char* button_label;          /* null = no button; at most 32 characters */
    const char* button_url;
    bool (*enabled)();                 /* the player's switch, asked every second */
    Status (*status)();                /* what is going on now; must not block */
};

inline bool same(const char* a, const char* b) { return a == b || (a && b && !strcmp(a, b)); }
inline bool same(const Status& a, const Status& b)
{
    return same(a.place, b.place) && same(a.doing, b.doing) && same(a.image, b.image) &&
           same(a.image_alt, b.image_alt) && same(a.badge, b.badge) && same(a.badge_text, b.badge_text);
}

}  // namespace presence

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace presence {
namespace detail {

#ifndef RACIT_DISCORD_TEST             /* the mock test shortens the timings */
constexpr DWORD     kIoTimeoutMs = 1500;    /* one pipe read / write */
constexpr ULONGLONG kRetryMs     = 10000;   /* no Discord: look again */
constexpr ULONGLONG kMinUpdateMs = 5000;    /* Discord takes 5 updates in 20 s */
constexpr DWORD     kLoopMs      = 1000;
#else
constexpr DWORD     kIoTimeoutMs = 700;
constexpr ULONGLONG kRetryMs     = 1500;
constexpr ULONGLONG kMinUpdateMs = 1500;
constexpr DWORD     kLoopMs      = 200;
#endif

inline Config g_cfg;
inline std::string g_app_id, g_pipe_prefix = "\\\\.\\pipe\\discord-ipc-";
inline HANDLE g_pipe = INVALID_HANDLE_VALUE;
inline HANDLE g_ev = nullptr;
inline bool g_verbose = false;
inline unsigned g_nonce = 0;
inline bool g_name_ok = true;               /* Discord shows our `name` */
inline bool g_name_refused = false;         /* it answered an error to it: leave it out */
inline std::set<std::string> g_missing;     /* picture keys the application does not have */
inline std::string g_sent_image;            /* the key in the last update */

inline void json_str(std::string& out, const char* s)
{
    out += '"';
    for (; *s; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
        else if (c >= 0x20) out += (char)c;
    }
    out += '"';
}

/* Wait for an overlapped operation on g_pipe; false on a timeout or failure. */
inline bool io_wait(OVERLAPPED& o, BOOL started, DWORD want)
{
    DWORD n = 0;
    if (!started) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(g_ev, kIoTimeoutMs) != WAIT_OBJECT_0) {
            CancelIoEx(g_pipe, &o);
            GetOverlappedResult(g_pipe, &o, &n, TRUE);   /* the cancel completes at once */
            return false;
        }
    }
    return GetOverlappedResult(g_pipe, &o, &n, FALSE) && n == want;
}

inline bool write_all(const void* data, DWORD len)
{
    OVERLAPPED o = {}; o.hEvent = g_ev; ResetEvent(g_ev);
    return io_wait(o, WriteFile(g_pipe, data, len, nullptr, &o), len);
}

inline bool read_all(void* data, DWORD len)
{
    OVERLAPPED o = {}; o.hEvent = g_ev; ResetEvent(g_ev);
    return io_wait(o, ReadFile(g_pipe, data, len, nullptr, &o), len);
}

inline bool write_frame(uint32_t op, const std::string& json)
{
    if (g_verbose && op == 1) fprintf(stderr, "[discord] send: %s\n", json.c_str());
    const uint32_t hdr[2] = { op, (uint32_t)json.size() };   /* little-endian: opcode, length */
    std::string f((const char*)hdr, 8);
    f += json;
    return write_all(f.data(), (DWORD)f.size());
}

inline bool read_frame(uint32_t& op, std::string& body)
{
    uint32_t hdr[2];
    if (!read_all(hdr, 8) || hdr[1] > (1u << 20)) return false;
    op = hdr[0];
    body.assign(hdr[1], '\0');
    return !hdr[1] || read_all(&body[0], hdr[1]);
}

inline void disconnect()
{
    if (g_pipe != INVALID_HANDLE_VALUE) CloseHandle(g_pipe);
    g_pipe = INVALID_HANDLE_VALUE;
}

/* The answer to our last update. true: it should be sent again, differently. */
inline bool learn(const std::string& r)
{
    if (r.find("\"nonce\":\"" + std::to_string(g_nonce) + "\"") == std::string::npos) return false;
    if (r.find("\"evt\":\"ERROR\"") != std::string::npos) {
        static int told;
        if (told++ < 3) fprintf(stderr, "[discord] refused: %.500s\n", r.c_str());
        if (g_name_refused) return false;            /* not the name's fault: no endless resending */
        g_name_refused = true; g_name_ok = false;
        return true;
    }
    bool again = false;
    std::string name = "\"name\":";
    const bool has_name = r.find(name) != std::string::npos;
    json_str(name, g_cfg.title);
    if (g_name_ok && has_name && r.find(name) == std::string::npos) { g_name_ok = false; again = true; }
    /* The reply repeats the picture's caption but has no large_image: the key is unknown there. */
    if (!g_sent_image.empty() && r.find("\"large_text\":") != std::string::npos &&
        r.find("\"large_image\":") == std::string::npos && g_missing.insert(g_sent_image).second) {
        fprintf(stderr, "[discord] the application has no picture \"%s\"\n", g_sent_image.c_str());
        again = true;
    }
    return again;
}

/* Read what Discord sent. false: the pipe is gone. */
inline bool service(bool* again)
{
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) return false;
        if (avail < 8) return true;
        uint32_t op = 0; std::string body;
        if (!read_frame(op, body) || op == 2) return false;      /* 2 = CLOSE */
        if (g_verbose) fprintf(stderr, "[discord] got %u: %.1500s\n", op, body.c_str());
        if (op == 3 && !write_frame(4, body)) return false;      /* PING -> PONG */
        if (op == 1 && learn(body)) *again = true;
    }
}

inline bool connect()
{
    for (int i = 0; i < 10; i++) {
        g_pipe = CreateFileA((g_pipe_prefix + std::to_string(i)).c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                             nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (g_pipe == INVALID_HANDLE_VALUE) continue;
        std::string hello = "{\"v\":1,\"client_id\":";
        json_str(hello, g_app_id.c_str());
        hello += '}';
        uint32_t op = 0; std::string reply;
        if (write_frame(0, hello) && read_frame(op, reply)) {
            if (op == 1 && reply.find("\"READY\"") != std::string::npos) return true;
            static int told;
            if (!told++) fprintf(stderr, "[discord] the Discord app refused the connection: %.200s\n", reply.c_str());
        }
        disconnect();
    }
    return false;
}

inline std::string command()
{
    return "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"" + std::to_string(++g_nonce) +
           "\",\"args\":{\"pid\":" + std::to_string(GetCurrentProcessId());
}

inline bool clear_activity() { return write_frame(1, command() + "}}"); }

inline const char* pick_image(const Status& s)
{
    for (const char* k : { s.image, s.image_alt, g_cfg.logo, "logo" })
        if (k && !g_missing.count(k)) return k;
    return nullptr;
}

inline bool send(const Status& s, long long start)
{
    std::string j = command() + ",\"activity\":{\"type\":0";
    if (!g_name_refused) { j += ",\"name\":"; json_str(j, g_cfg.title); }
    std::string details = s.place ? s.place : "";
    if (!g_name_ok) details = details.empty() ? g_cfg.short_title : std::string(g_cfg.short_title) + ": " + details;
    if (!details.empty()) { j += ",\"details\":"; json_str(j, details.c_str()); }
    if (s.doing) { j += ",\"state\":"; json_str(j, s.doing); }
    j += ",\"timestamps\":{\"start\":" + std::to_string(start) + "}";
    const char* img = pick_image(s);
    g_sent_image = img ? img : "";
    if (img) {
        j += ",\"assets\":{\"large_image\":"; json_str(j, img);
        j += ",\"large_text\":"; json_str(j, g_cfg.caption ? g_cfg.caption : s.place ? s.place : g_cfg.title);
        if (s.badge) {
            j += ",\"small_image\":"; json_str(j, s.badge);
            if (s.badge_text) { j += ",\"small_text\":"; json_str(j, s.badge_text); }
        }
        j += '}';
    }
    if (g_cfg.button_label && g_cfg.button_url) {
        j += ",\"buttons\":[{\"label\":"; json_str(j, g_cfg.button_label);
        j += ",\"url\":"; json_str(j, g_cfg.button_url);
        j += "}]";
    }
    return write_frame(1, j + "}}}");
}

/* When this program started, so the time played counts from launch. */
inline long long process_start()
{
    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        const ULONGLONG t = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;   /* 100 ns since 1601 */
        if (t > 116444736000000000ull) return (long long)((t - 116444736000000000ull) / 10000000ull);
    }
    return (long long)time(nullptr);
}

inline DWORD WINAPI thread(LPVOID)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const long long start = process_start();
    ULONGLONG next_try = 0, last_sent = 0;
    Status shown, cand;
    bool have_shown = false, again = false, told_on = false;
    for (;;) {
        Sleep(kLoopMs);
        const ULONGLONG now = GetTickCount64();
        /* A change counts once it was seen twice in a row (levels load in steps). */
        const Status s = g_cfg.status();
        const bool steady = same(s, cand);
        cand = s;

        if (g_cfg.enabled && !g_cfg.enabled()) {
            if (g_pipe != INVALID_HANDLE_VALUE) {
                clear_activity();
                bool x; service(&x);
                disconnect();
                fprintf(stderr, "[discord] status off (Settings)\n");
            }
            next_try = 0;                                /* back on: connect at once */
            continue;
        }
        if (g_pipe == INVALID_HANDLE_VALUE) {
            if (now < next_try) continue;
            next_try = now + kRetryMs;
            if (!connect()) continue;
            if (!told_on) fprintf(stderr, "[discord] connected\n");
            told_on = true;
            have_shown = again = false; last_sent = 0;
            g_missing.clear();                           /* pictures may have been added since */
        }
        if (!service(&again)) { disconnect(); next_try = now + kRetryMs; continue; }
        if (!again) {
            if (!steady || (have_shown && same(s, shown))) continue;
            if (last_sent && now - last_sent < kMinUpdateMs) continue;
        }
        again = false;
        if (!send(s, start)) { disconnect(); next_try = now + kRetryMs; continue; }
        shown = s; have_shown = true; last_sent = now;
    }
}

}  // namespace detail

inline void start(const Config& c)
{
    using namespace detail;
    g_cfg = c;
    g_app_id = c.app_id ? c.app_id : "";
    if (g_app_id.empty() || g_app_id == "0" || g_app_id.find_first_not_of("0123456789") != std::string::npos) return;
    const char* v = getenv("RACIT_DISCORD_LOG");
    g_verbose = v && *v && *v != '0';
    const char* p = getenv("RACIT_DISCORD_PIPE");
    if (p && *p) g_pipe_prefix = p;
    g_ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!g_ev) return;
    if (HANDLE t = CreateThread(nullptr, 0, thread, nullptr, 0, nullptr)) CloseHandle(t);
}

}  // namespace presence

#else

namespace presence { inline void start(const Config&) {} }

#endif
