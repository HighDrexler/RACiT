/* RACiT launcher art for Tools of Destruction: the game's title logo, made on the player's own PC.
 *
 * The disc has no logo picture (ICON0 is a photo, PIC0/PIC2 are blank); the logo is only in the boot movie
 * l00_s00_logo_fmv.bik (255 frames, 8.5 s). While that movie plays, the presented frame is read back every
 * ~150 ms (rsx_d3d12_set_frame_grab) and the logo is cut out of its starfield (tod_logo_cut.h), cropped and written once to <tod>\assets\logo_game.png, which the
 * launcher draws in its game bar and header (launcher store.h logo_art). Nothing of the game ships with RACiT.
 *
 * Where: RACACIT_SETTINGS_FILE (or TOD_INI) = <tod>\data\tod.ini -> <tod>\assets\logo_game.png; TOD_LOGO_OUT=<file>
 * overrides; TOD_LOGO=0 turns it off. TOD_LOGO_DUMP=<dir> also writes every sampled frame (diagnosis).
 *
 * When: the logo movie is one of the publisher logos that -no_legal skips, and tod.ini starts the game with
 * -no_legal. So while there is no logo_game.png yet (the first start, or after the launcher deleted it for another
 * disc), tod_logo_argv() takes -no_legal out of PS3_ARGV for that start: the logos play once, the logo is cut out,
 * and every later start skips them again.
 * Android (RACiT Android ToD 0.3.35+): the same, with the Vulkan present's frame grab (src/acitr rsx_vulkan_backend.c
 * rsx_vulkan_set_frame_grab); the file goes to <files>/tod/assets/logo_game.png (tod.ini is <files>/tod/data/tod.ini,
 * the game's working folder), where the Android launcher (TodStore.logo) picks it up.
 * The picture carries a mark (tod_logo_cut.h): a file without it, from an older version, is replaced on the next start.
 * Log prefix [logo]. This file and tod_logo_cut.h are the same in rac-tod and rac-tod-android. */
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX   /* std::min / std::max in tod_logo_cut.h */
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#endif
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include "rsx_d3d12_engine.h"
#define TOD_SET_FRAME_GRAB rsx_d3d12_set_frame_grab
#define TOD_SEP "\\"
#else
extern "C" void rsx_vulkan_set_frame_grab(int (*want)(void), void (*got)(const unsigned char*, int, int, int));
#define TOD_SET_FRAME_GRAB rsx_vulkan_set_frame_grab
#define TOD_SEP "/"
#endif
#include "tod_logo_cut.h"
#include "ps3recomp/libs/codec/stb_image_write.h"   /* compiled in libs/codec/cellPngEnc.c */

extern "C" int (*g_ps3_gamedata_refresh)(void);   /* cellGame.c: 1 = report the game data as new on this start */
extern "C" int fmv_logo_ms(void);   /* sys_fs.c: ms since the logo movie opened, -1 when it is not open */

namespace {

std::string s_out;                    /* where the logo goes; empty = off */
std::atomic<int> s_state{0};          /* 0 = waiting for the movie, 1 = sampling, 2 = done */
std::atomic<int> s_ready{0};          /* the finished logo has stood still for a few samples (tod_logo_holds_skip) */
ULONGLONG s_next;                     /* next sample tick */
tod_logo_cut::Cutter s_cut;           /* the samples (render thread; the writer's thread once s_state is 2) */
int s_nsamp;
const char* s_dump;

#ifndef _WIN32
FILE* wopen(const std::string& p) { return fopen(p.c_str(), "wb"); }
bool wexists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }
FILE* ropen(const std::string& p) { return fopen(p.c_str(), "rb"); }
void remove_file(const std::string& p) { unlink(p.c_str()); }
void wmkdir(const std::string& p) { mkdir(p.c_str(), 0755); }
bool wrename(const std::string& a, const std::string& b) { return rename(a.c_str(), b.c_str()) == 0; }
#else
FILE* wopen(const std::string& p)
{
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) > 0) return _wfopen(w, L"wb");
    return fopen(p.c_str(), "wb");
}
FILE* ropen(const std::string& p)
{
    wchar_t w[1024];
    return MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) > 0 ? _wfopen(w, L"rb") : NULL;
}
void remove_file(const std::string& p)
{
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) > 0) DeleteFileW(w);
}
void wmkdir(const std::string& p)
{
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) > 0) CreateDirectoryW(w, NULL);
}
bool wrename(const std::string& a, const std::string& b)
{
    wchar_t wt[1024], wo[1024];
    MultiByteToWideChar(CP_UTF8, 0, a.c_str(), -1, wt, 1024); MultiByteToWideChar(CP_UTF8, 0, b.c_str(), -1, wo, 1024);
    return MoveFileExW(wt, wo, MOVEFILE_REPLACE_EXISTING) != 0;
}
#endif
void png_out(void* ctx, void* data, int size) { fwrite(data, 1, (size_t)size, (FILE*)ctx); }
bool write_png(const std::string& p, int w, int h, int comp, const unsigned char* px)
{
    FILE* f = wopen(p);
    if (!f) return false;
    bool ok = stbi_write_png_to_func(png_out, f, w, h, comp, px, w * comp) != 0;
    return fclose(f) == 0 && ok;
}

/* A logo this version cut (its mark, tod_logo_cut.h). Any other file there -- the dark frames of 11/12, the cuts with
 * letters missing up to 2026-12-30 -- stays until the new one replaces it; the launchers do not draw it. */
bool current_logo(const std::string& p)
{
    FILE* f = ropen(p);
    if (!f) return false;
    unsigned char h[64] = {0};
    const size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    return tod_logo_cut::png_marked(h, n);
}

void png_mem(void* ctx, void* data, int size) { auto* b = (tod_logo_cut::Bytes*)ctx; b->insert(b->end(), (unsigned char*)data, (unsigned char*)data + size); }

/* No good cut this time: counted beside the picture (logo_tries.txt), so a disc whose movie never gives one does not
 * play the publisher logos on every start (tod_logo_argv stops asking after kTries). */
const int kTries = 3;
std::string tries_path(const std::string& out) { const size_t c = out.find_last_of("/\\"); return (c == std::string::npos ? std::string() : out.substr(0, c + 1)) + "logo_tries.txt"; }
int read_tries(const std::string& out)
{
    FILE* f = ropen(tries_path(out)); int t = 0;
    if (f) { if (fscanf(f, "%d", &t) != 1 || t < 0) t = 0; fclose(f); }
    return t;
}

void finish()
{
    int cw = 0, ch = 0; std::string why;
    const tod_logo_cut::Bytes o = s_cut.cut(&cw, &ch, &why);
    if (o.empty()) {
        const int t = read_tries(s_out) + 1;
        FILE* f = wopen(tries_path(s_out)); if (f) { fprintf(f, "%d\n", t); fclose(f); }
        fprintf(stderr, "[logo] no logo saved (try %d of %d, %d samples): %s\n", t, kTries, s_nsamp, why.c_str());
        return;
    }
    tod_logo_cut::Bytes png;
    if (!stbi_write_png_to_func(png_mem, &png, cw, ch, 4, o.data(), cw * 4) || png.empty()) { fprintf(stderr, "[logo] the PNG could not be made\n"); return; }
    tod_logo_cut::png_mark(png);
    const std::string tmp = s_out + ".tmp";
    FILE* f = wopen(tmp); const bool ok = f && fwrite(png.data(), 1, png.size(), f) == png.size();
    if ((f && fclose(f) != 0) || !ok) { fprintf(stderr, "[logo] cannot write %s\n", tmp.c_str()); return; }
    if (!wrename(tmp, s_out)) { fprintf(stderr, "[logo] cannot rename to %s\n", s_out.c_str()); return; }
    remove_file(tries_path(s_out));
    fprintf(stderr, "[logo] saved %s (%dx%d, from a %dx%d frame, %d samples; %s)\n", s_out.c_str(), cw, ch, s_cut.w, s_cut.h, s_nsamp, why.c_str());
}

int want()
{
    const int st = s_state.load(std::memory_order_relaxed);
    if (st == 2) return 0;
    const int ms = fmv_logo_ms();
    if (ms < 0) {
        if (st == 1) {   /* the movie has ended (or was skipped): write the best frame, off the render thread */
            s_state.store(2);
            std::thread([] { finish(); s_cut.clear(); }).detach();
        }
        return 0;
    }
    if (st == 0) { s_state.store(1); s_next = 0; }
    const ULONGLONG now = GetTickCount64();
    if (ms < 400 || now < s_next) return 0;
    s_next = now + 150;
    return 1;
}

void got(const unsigned char* px, int w, int h, int stride)
{
    s_nsamp++;
    if (s_dump) {
        char fn[600]; snprintf(fn, sizeof fn, "%s/logo_%03d_t%d.png", s_dump, s_nsamp, fmv_logo_ms());
        std::vector<unsigned char> rgb((size_t)w * h * 3);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) memcpy(&rgb[((size_t)y * w + x) * 3], px + (size_t)y * stride + x * 4, 3);
        write_png(fn, w, h, 3, rgb.data());
    }
    s_cut.add(px, w, h, stride);
    /* the flash, a second and a half for the subtitle to come in, then four samples without a change */
    static int flash_ms = -1; const int ms = fmv_logo_ms();
    if (s_cut.flash == (int)s_cut.s.size() - 1) flash_ms = ms;
    if (flash_ms >= 0 && ms - flash_ms > 1500 && s_cut.still_run >= 4) s_ready.store(1, std::memory_order_relaxed);
}

}  // namespace

/* RACiT 12/20 (owner: "the launcher still does not show the ToD logo"): the logo was only cut when the movie played
 * through. A player who presses START at the publisher logos skipped it before the title showed ("[logo] no frame with
 * the logo found (3 sampled)"), and as no logo was saved the logos played again on the next start, to be skipped again:
 * no launcher logo, ever. So on the start that cuts the logo, a skip asked for during the logo movie waits
 * (host_input.cpp fmv_skip_poll) until the finished logo has stood still for four samples (got() above, about 6.5 s
 * into the movie) or the movie has run kHoldMaxMs; then it skips. Every later start skips the logos as before. */
extern "C" int tod_logo_holds_skip(void)
{
    const int kHoldMaxMs = 9000;
    if (s_out.empty() || s_state.load(std::memory_order_relaxed) == 2) return 0;
    const int ms = fmv_logo_ms();
    if (ms < 0 || ms > kHoldMaxMs) return 0;
    return !s_ready.load(std::memory_order_relaxed);
}

/* Where the logo goes ("" = off, or not started by the launcher: nowhere to put it). */
static std::string logo_path(bool make_dir)
{
    const char* off = getenv("TOD_LOGO");
    if (off && off[0] == '0') return {};
    const char* o = getenv("TOD_LOGO_OUT");
    if (o && *o) return o;
    const char* s = getenv("RACACIT_SETTINGS_FILE");
    if (!s || !*s) s = getenv("TOD_INI");
    if (!s || !*s) return {};
    std::string p = s;
#ifndef _WIN32
    if (p.find('/') == std::string::npos) {   /* Android: TOD_INI=tod.ini, the working folder is <files>/tod/data */
        char cwd[1024];
        if (!getcwd(cwd, sizeof cwd)) return {};
        p = std::string(cwd) + "/" + p;
    }
#endif
    size_t cut = p.find_last_of("/\\");
    if (cut == std::string::npos) return {};
    p.resize(cut);                                          /* <tod>\data */
    cut = p.find_last_of("/\\");
    if (cut == std::string::npos) return {};
    p.resize(cut);                                          /* <tod> */
    if (make_dir) wmkdir(p + TOD_SEP "assets");
    return p + TOD_SEP "assets" TOD_SEP "logo_game.png";
}

/* Before the game is loaded (main.cpp, right after tod.ini): no logo yet -> no -no_legal this start. */
/* RACiT 12/12 (issue #210, "black screen after compiling shaders"): the publisher logos play only when both boot movies are
 * on disk. A dump without them (the player's log: l00_s00_inso_fmv.bik and l00_s00_logo_fmv.bik "No such file") left the
 * game on a black screen with -no_legal off -- and on EVERY start, since the logo was never made. PS3_NO_FMV=1 (movies answer
 * "not found") is the same case. Disc layout (<root>\PS3_GAME\USRDIR) and flattened (<root>\USRDIR) both count. */
#ifndef _WIN32
static bool boot_movies_present(void)
{
    const char* r = getenv("PS3_VFS_ROOT");
    if (!r || !*r) return false;
    static const char* const kDirs[] = { "/PS3_GAME/USRDIR", "/USRDIR" };
    static const char* const kMovies[] = { "/built/movies/l00_s00_inso_fmv/l00_s00_inso_fmv.bik",
                                           "/built/movies/l00_s00_logo_fmv/l00_s00_logo_fmv.bik" };
    for (const char* d : kDirs) {
        bool all = true;
        for (const char* m : kMovies) if (!wexists(std::string(r) + d + m)) { all = false; break; }
        if (all) return true;
    }
    return false;
}
#else
static bool boot_movies_present(void)
{
    const wchar_t* r = _wgetenv(L"PS3_VFS_ROOT");
    if (!r || !*r) return false;
    static const wchar_t* const kDirs[] = { L"\\PS3_GAME\\USRDIR", L"\\USRDIR" };
    static const wchar_t* const kMovies[] = { L"\\built\\movies\\l00_s00_inso_fmv\\l00_s00_inso_fmv.bik",
                                              L"\\built\\movies\\l00_s00_logo_fmv\\l00_s00_logo_fmv.bik" };
    for (const wchar_t* d : kDirs) {
        bool all = true;
        for (const wchar_t* m : kMovies) {
            const std::wstring f = std::wstring(r) + d + m;
            if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) { all = false; break; }
        }
        if (all) return true;
    }
    return false;
}
#endif

/* The game data and the legal screen. While the publisher logos play, the game compares every file it installed
 * (dev_hdd0/game/<id>) with the size the disc lists for it. Our mods folder serves a global_cached.psarc of another size, so
 * from the second start on that never fits, and the legal screen ends in "Game data has become corrupted. Please quit the
 * game and delete the game data." -- for good (seen 2026-12-21 on Windows and 2026-12-30 on the Thor). Starts with -no_legal
 * never show that screen. So whenever it shows, the data is reported as new: the game installs it again (~434 MB, a few
 * seconds), the same way as on a first start. */
static int legal_screen_shows(void)
{
    const char* a = getenv("PS3_ARGV");
    return !a || !strstr(a, "-no_legal");
}

/* Room for that install on the drive of the game's folder; without it the legal screen ends in "not enough space". */
static bool room_for_install(const std::string& out)
{
    const size_t c = out.find_last_of("/\\");
    const std::string dir = c == std::string::npos ? std::string(".") : out.substr(0, c);
    const uint64_t need = 1024ull << 20;
#ifdef _WIN32
    wchar_t w[1024]; ULARGE_INTEGER avail;
    if (MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, w, 1024) <= 0 || !GetDiskFreeSpaceExW(w, &avail, NULL, NULL)) return true;
    return avail.QuadPart >= need;
#else
    struct statvfs v;
    if (statvfs(dir.c_str(), &v) != 0) return true;
    return (uint64_t)v.f_bavail * (uint64_t)(v.f_frsize ? v.f_frsize : v.f_bsize) >= need;
#endif
}

extern "C" void tod_logo_argv(void)
{
    g_ps3_gamedata_refresh = legal_screen_shows;
    const std::string out = logo_path(false);
    if (out.empty() || current_logo(out)) return;
    if (read_tries(out) >= kTries) { fprintf(stderr, "[logo] no good logo in %d starts: not tried again (assets/logo_tries.txt); the launcher shows the title text\n", kTries); return; }
    const char* a = getenv("PS3_ARGV");
    if (!a || !strstr(a, "-no_legal")) return;
    { const char* nf = getenv("PS3_NO_FMV");
      if (nf && *nf && *nf != '0') { fprintf(stderr, "[logo] PS3_NO_FMV set: publisher logos stay off (no launcher logo this start)\n"); return; } }
    if (!boot_movies_present()) {
        fprintf(stderr, "[logo] boot movies not found under PS3_VFS_ROOT: publisher logos stay off (no launcher logo; the launcher shows the title text)\n");
        return;
    }
    if (!room_for_install(out)) {
        fprintf(stderr, "[logo] less than 1 GB free on the drive: publisher logos stay off (no launcher logo this start)\n");
        return;
    }
    std::string in = a, kept;
    size_t pos = 0;
    while (pos <= in.size()) {
        size_t c = in.find(';', pos);
        if (c == std::string::npos) c = in.size();
        const std::string t = in.substr(pos, c - pos);
        if (!t.empty() && t != "-no_legal") kept += (kept.empty() ? "" : ";") + t;
        pos = c + 1;
    }
#ifdef _WIN32
    _putenv_s("PS3_ARGV", kept.c_str());   /* "" removes it */
#else
    if (kept.empty()) unsetenv("PS3_ARGV"); else setenv("PS3_ARGV", kept.c_str(), 1);
#endif
    fprintf(stderr, "[logo] no launcher logo yet: the publisher logos play this once (-no_legal off, PS3_ARGV=%s)\n", kept.c_str());
}

extern "C" void tod_logo_install(void)
{
    s_out = logo_path(true);
    if (s_out.empty()) return;
    s_dump = getenv("TOD_LOGO_DUMP");
    if (s_dump && !*s_dump) s_dump = NULL;
    if (current_logo(s_out) && !s_dump) return;   /* made on an earlier start */
    TOD_SET_FRAME_GRAB(want, got);
    fprintf(stderr, "[logo] will cut the title logo out of the boot movie -> %s\n", s_out.c_str());
}
