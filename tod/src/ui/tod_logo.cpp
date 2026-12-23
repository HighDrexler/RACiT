/* RACiT launcher art for Tools of Destruction: the game's title logo, made on the player's own PC.
 *
 * The disc has no logo picture (ICON0 is a photo, PIC0/PIC2 are blank); the logo is only in the boot movie
 * l00_s00_logo_fmv.bik (255 frames, 8.5 s). While that movie plays, the presented frame is read back every
 * ~150 ms (rsx_d3d12_set_frame_grab) and the logo is cut out of its starfield (matte() below), cropped and written once to <tod>\assets\logo_game.png, which the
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
 * Log prefix [logo]. */
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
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
#include "ps3recomp/libs/codec/stb_image_write.h"   /* compiled in libs/codec/cellPngEnc.c */

extern "C" int fmv_logo_ms(void);   /* sys_fs.c: ms since the logo movie opened, -1 when it is not open */

namespace {

std::string s_out;                    /* where the logo goes; empty = off */
std::atomic<int> s_state{0};          /* 0 = waiting for the movie, 1 = sampling, 2 = done */
std::atomic<int> s_have{0};           /* samples with the logo in them so far (tod_logo_holds_skip) */
ULONGLONG s_next;                     /* next sample tick */
std::vector<unsigned char> s_best;    /* the brightest logo frame so far, RGBA */
int s_bw, s_bh, s_nsamp;
const char* s_dump;

#ifndef _WIN32
FILE* wopen(const std::string& p) { return fopen(p.c_str(), "wb"); }
bool wexists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }
bool stale_logo(const std::string& p)
{
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;
    unsigned char h[26] = {0};
    const size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n < 26 || memcmp(h + 12, "IHDR", 4) != 0) { unlink(p.c_str()); return true; }
    const unsigned wd = (unsigned)h[16] << 24 | (unsigned)h[17] << 16 | (unsigned)h[18] << 8 | h[19];
    const unsigned ht = (unsigned)h[20] << 24 | (unsigned)h[21] << 16 | (unsigned)h[22] << 8 | h[23];
    const bool bad = h[25] != 6 || (wd >= 1280 && ht * 16 >= wd * 8);
    if (bad) { unlink(p.c_str()); fprintf(stderr, "[logo] %s is a full-frame grab (%ux%u): deleted, a new one is cut this start\n", p.c_str(), wd, ht); }
    return bad;
}
void wmkdir(const std::string& p) { mkdir(p.c_str(), 0755); }
bool wrename(const std::string& a, const std::string& b) { return rename(a.c_str(), b.c_str()) == 0; }
#else
FILE* wopen(const std::string& p)
{
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) > 0) return _wfopen(w, L"wb");
    return fopen(p.c_str(), "wb");
}
bool wexists(const std::string& p)
{
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) <= 0) return false;
    return GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}
/* 15/12: the first grabber (11/12) keyed the logo out of black; the movie has it on a starfield, so it saved a whole dark
 * frame (1920x1056, no logo). A file that is a full frame or has no alpha is that old result: delete it, cut a new one. */
bool stale_logo(const std::string& p)
{
    wchar_t w[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, p.c_str(), -1, w, 1024) <= 0) return false;
    FILE* f = _wfopen(w, L"rb");
    if (!f) return false;
    unsigned char h[26] = {0};
    const size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n < 26 || memcmp(h + 12, "IHDR", 4) != 0) return true;
    const unsigned wd = (unsigned)h[16] << 24 | (unsigned)h[17] << 16 | (unsigned)h[18] << 8 | h[19];
    const unsigned ht = (unsigned)h[20] << 24 | (unsigned)h[21] << 16 | (unsigned)h[22] << 8 | h[23];
    const bool bad = h[25] != 6 || (wd >= 1280 && ht * 16 >= wd * 8);   /* no alpha, or frame-shaped (a logo is ~2.7:1) */
    if (bad) { DeleteFileW(w); fprintf(stderr, "[logo] %s is the old full-frame grab (%ux%u): deleted, a new one is cut this start\n", p.c_str(), wd, ht); }
    return bad;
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

/* The logo sits on a moving starfield, not on black, so brightness alone cannot key it out. It has a near-black
 * outline all round instead: a flood fill from the frame's edge over everything brighter than that outline (luma >
 * kEdge) is the background, and what it cannot reach is the logo. The subtitle ("TOOLS OF DESTRUCTION") has its own,
 * thinner outline, which the fill can leak through, leaving its letters as separate pieces: pieces from the logo's
 * top edge down to half its height below it are kept too, and the mask then grows kGrow pixels into dark pixels to
 * take the outline back. Done at half the frame's size, on every sample; finish() keeps the pixels most of the
 * full-brightness samples agree on (a leak or a dark patch of the starfield in one frame is outvoted). */
const int kEdge = 4, kGrow = 3, kDark = 40;

inline int luma(const unsigned char* p) { return (p[0] * 54 + p[1] * 183 + p[2] * 19) >> 8; }

struct Sample { std::vector<unsigned char> mask; double mean; };
std::vector<Sample> s_samples;        /* the usable samples' masks (half size) */
int s_mw, s_mh;                       /* mask size */

/* The logo mask of one frame at half size (empty: no logo-shaped region in it); mean = its average luma. */
std::vector<unsigned char> matte(const unsigned char* px, int w, int h, int stride, int mw, int mh, double* mean)
{
    const int n = mw * mh;
    std::vector<unsigned char> l((size_t)n), bg((size_t)n, 0), keep((size_t)n, 0);
    for (int y = 0; y < mh; y++)
        for (int x = 0; x < mw; x++) l[(size_t)y * mw + x] = (unsigned char)luma(px + (size_t)(2 * y) * stride + (size_t)(2 * x) * 4);
    std::vector<int> q; q.reserve(n);
    auto seed = [&](int i) { if (!bg[i] && l[i] > kEdge) { bg[i] = 1; q.push_back(i); } };
    for (int x = 0; x < mw; x++) { seed(x); seed((mh - 1) * mw + x); }
    for (int y = 0; y < mh; y++) { seed(y * mw); seed(y * mw + mw - 1); }
    for (size_t k = 0; k < q.size(); k++) {
        const int i = q[k], x = i % mw;
        if (x > 0) seed(i - 1);
        if (x < mw - 1) seed(i + 1);
        if (i >= mw) seed(i - mw);
        if (i < n - mw) seed(i + mw);
    }
    /* the pieces that are not background */
    struct Piece { int n, x0, y0, x1, y1; };
    std::vector<int> id((size_t)n, 0);
    std::vector<Piece> pc(1);
    for (int s0 = 0; s0 < n; s0++) {
        if (bg[s0] || id[s0]) continue;
        const int c = (int)pc.size();
        Piece p{ 0, mw, mh, -1, -1 };
        q.clear(); q.push_back(s0); id[s0] = c;
        for (size_t k = 0; k < q.size(); k++) {
            const int i = q[k], x = i % mw, y = i / mw;
            p.n++; if (x < p.x0) p.x0 = x; if (x > p.x1) p.x1 = x; if (y < p.y0) p.y0 = y; if (y > p.y1) p.y1 = y;
            const int nb[4] = { x > 0 ? i - 1 : -1, x < mw - 1 ? i + 1 : -1, i >= mw ? i - mw : -1, i < n - mw ? i + mw : -1 };
            for (int j : nb) if (j >= 0 && !bg[j] && !id[j]) { id[j] = c; q.push_back(j); }
        }
        pc.push_back(p);
    }
    int big = 0;
    for (int c = 1; c < (int)pc.size(); c++) if (pc[c].n > pc[big].n) big = c;
    if (!big) return {};
    const Piece& B = pc[big];
    const int bh = B.y1 - B.y0 + 1;
    std::vector<char> on(pc.size(), 0);
    on[big] = 1;
    for (int c = 1; c < (int)pc.size(); c++) {
        const Piece& p = pc[c];
        if (c == big || p.n < B.n / 2000 + 1) continue;
        const int cx = (p.x0 + p.x1) / 2, cy = (p.y0 + p.y1) / 2;
        if (cx >= B.x0 && cx <= B.x1 && cy >= B.y0 && cy <= B.y1 + bh / 2) on[c] = 1;
    }
    for (int i = 0; i < n; i++) keep[i] = id[i] && on[id[i]];
    for (int g = 0; g < kGrow; g++) {
        std::vector<int> add;
        for (int i = 0; i < n; i++) {
            if (keep[i] || l[i] >= kDark) continue;
            const int x = i % mw;
            if ((x > 0 && keep[i - 1]) || (x < mw - 1 && keep[i + 1]) || (i >= mw && keep[i - mw]) || (i < n - mw && keep[i + mw])) add.push_back(i);
        }
        for (int i : add) keep[i] = 1;
    }
    /* a logo: a good part of the frame, but not most of it, wide and around the middle */
    long long cnt = 0, sum = 0; int x0 = mw, x1 = -1;
    for (int i = 0; i < n; i++) if (keep[i]) { cnt++; sum += l[i]; const int x = i % mw; if (x < x0) x0 = x; if (x > x1) x1 = x; }
    if (cnt < n / 33 || cnt > n * 3 / 5 || x1 - x0 < mw / 4 || (x0 + x1) / 2 < mw * 3 / 10 || (x0 + x1) / 2 > mw * 7 / 10) return {};
    *mean = (double)sum / (double)cnt;
    return keep;
}

void finish()
{
    double top = 0;
    for (const Sample& s : s_samples) if (s.mean > top) top = s.mean;
    std::vector<const Sample*> hold;   /* the logo at full brightness (not fading in or out) */
    for (const Sample& s : s_samples) if (s.mean >= top * 0.9) hold.push_back(&s);
    if (hold.empty() || s_best.empty()) { fprintf(stderr, "[logo] no frame with the logo found (%d sampled)\n", s_nsamp); return; }
    const int mw = s_mw, mh = s_mh, w = s_bw, h = s_bh, need = (int)hold.size() / 2 + 1;
    std::vector<unsigned char> vote((size_t)mw * mh, 0);
    int x0 = mw, y0 = mh, x1 = -1, y1 = -1;
    for (int i = 0; i < mw * mh; i++) {
        int c = 0;
        for (const Sample* s : hold) c += s->mask[i];
        if (c >= need) {
            vote[i] = 1;
            const int x = i % mw, y = i / mw;
            if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) { fprintf(stderr, "[logo] the samples did not agree on a logo (%d sampled)\n", s_nsamp); return; }
    /* full size: the box (+2 px), alpha = the mask softened over 3x3 pixels, colour as presented */
    const int fx0 = 2 * x0 > 2 ? 2 * x0 - 2 : 0, fy0 = 2 * y0 > 2 ? 2 * y0 - 2 : 0;
    const int fx1 = 2 * x1 + 3 < w ? 2 * x1 + 3 : w - 1, fy1 = 2 * y1 + 3 < h ? 2 * y1 + 3 : h - 1;
    const int cw = fx1 - fx0 + 1, ch = fy1 - fy0 + 1;
    auto at = [&](int x, int y) -> int {
        const int mx = x / 2, my = y / 2;
        return mx >= 0 && my >= 0 && mx < mw && my < mh ? vote[(size_t)my * mw + mx] : 0;
    };
    std::vector<unsigned char> o((size_t)cw * ch * 4);
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            const int X = fx0 + x, Y = fy0 + y;
            int a = 0;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) a += at(X + dx, Y + dy);
            unsigned char* d = &o[((size_t)y * cw + x) * 4];
            memcpy(d, &s_best[((size_t)Y * w + X) * 4], 3);
            d[3] = (unsigned char)(a * 255 / 9);
        }
    std::string tmp = s_out + ".tmp";
    if (!write_png(tmp, cw, ch, 4, o.data())) { fprintf(stderr, "[logo] cannot write %s\n", tmp.c_str()); return; }
    if (!wrename(tmp, s_out)) { fprintf(stderr, "[logo] cannot rename to %s\n", s_out.c_str()); return; }
    fprintf(stderr, "[logo] saved %s (%dx%d, from a %dx%d frame; %d of %d samples at full brightness, %d with the logo)\n",
            s_out.c_str(), cw, ch, w, h, (int)hold.size(), s_nsamp, (int)s_samples.size());
}

int want()
{
    const int st = s_state.load(std::memory_order_relaxed);
    if (st == 2) return 0;
    const int ms = fmv_logo_ms();
    if (ms < 0) {
        if (st == 1) {   /* the movie has ended (or was skipped): write the best frame, off the render thread */
            s_state.store(2);
            std::thread([] { finish(); std::vector<unsigned char>().swap(s_best); std::vector<Sample>().swap(s_samples); }).detach();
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
    const int mw = w / 2, mh = h / 2;
    double mean = 0;
    std::vector<unsigned char> m = (s_samples.empty() || (mw == s_mw && mh == s_mh)) && s_samples.size() < 64
                                       ? matte(px, w, h, stride, mw, mh, &mean) : std::vector<unsigned char>();
    if (s_dump) {
        char fn[600]; snprintf(fn, sizeof fn, "%s/logo_%03d_m%d.png", s_dump, s_nsamp, (int)mean);
        std::vector<unsigned char> rgb((size_t)w * h * 3);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) memcpy(&rgb[((size_t)y * w + x) * 3], px + (size_t)y * stride + x * 4, 3);
        write_png(fn, w, h, 3, rgb.data());
    }
    if (m.empty()) return;
    double top = 0;
    for (const Sample& s : s_samples) if (s.mean > top) top = s.mean;
    s_mw = mw; s_mh = mh;
    s_samples.push_back({ std::move(m), mean });
    s_have.store((int)s_samples.size(), std::memory_order_relaxed);
    if (mean > top) {   /* the brightest frame gives the colours */
        s_bw = w; s_bh = h;
        s_best.resize((size_t)w * h * 4);
        for (int y = 0; y < h; y++) memcpy(&s_best[(size_t)y * w * 4], px + (size_t)y * stride, (size_t)w * 4);
    }
}

}  // namespace

/* RACiT 12/20 (owner: "the launcher still does not show the ToD logo"): the logo was only cut when the movie played
 * through. A player who presses START at the publisher logos skipped it before the title showed ("[logo] no frame with
 * the logo found (3 sampled)"), and as no logo was saved the logos played again on the next start, to be skipped again:
 * no launcher logo, ever. So on the start that cuts the logo, a skip asked for during the logo movie waits
 * (host_input.cpp fmv_skip_poll) until kHoldSamples samples have the logo -- about 1.5 s of it on screen -- or the
 * movie has run kHoldMaxMs; then it skips. Every later start skips the logos as before (-no_legal). */
extern "C" int tod_logo_holds_skip(void)
{
    const int kHoldSamples = 10, kHoldMaxMs = 9000;
    if (s_out.empty() || s_state.load(std::memory_order_relaxed) == 2) return 0;
    const int ms = fmv_logo_ms();
    if (ms < 0 || ms > kHoldMaxMs) return 0;
    return s_have.load(std::memory_order_relaxed) < kHoldSamples;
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

extern "C" void tod_logo_argv(void)
{
    const std::string out = logo_path(false);
    if (out.empty() || (wexists(out) && !stale_logo(out))) return;
    const char* a = getenv("PS3_ARGV");
    if (!a || !strstr(a, "-no_legal")) return;
    { const char* nf = getenv("PS3_NO_FMV");
      if (nf && *nf && *nf != '0') { fprintf(stderr, "[logo] PS3_NO_FMV set: publisher logos stay off (no launcher logo this start)\n"); return; } }
    if (!boot_movies_present()) {
        fprintf(stderr, "[logo] boot movies not found under PS3_VFS_ROOT: publisher logos stay off (no launcher logo; the launcher shows the title text)\n");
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
    if (wexists(s_out) && !s_dump) return;   /* made on an earlier start */
    TOD_SET_FRAME_GRAB(want, got);
    fprintf(stderr, "[logo] will cut the title logo out of the boot movie -> %s\n", s_out.c_str());
}
