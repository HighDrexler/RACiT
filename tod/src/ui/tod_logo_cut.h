/* RACiT launcher art for Tools of Destruction: the title logo cut out of sampled frames of the boot movie
 * l00_s00_logo_fmv.bik (tod_logo.cpp takes the samples). Plain C++, no game or system calls: the same file in rac-tod
 * and rac-tod-android.
 *
 * 2026-12-30: the cut before this one filled the background
 * from the frame's edge up to the logo's near-black outline. That outline has gaps of a pixel or two, more of them in a
 * 720p frame: the fill ran through them and ate the letters (the Thor: all of them; Windows: the TR of DESTRUCTION).
 * Now the letters are found by what changed: the movie shows its starfield alone, a white flash, then the logo on the
 * same, hardly moving starfield.
 *   1. the flash = the brightest sample; the plain starfield = the median of samples well before it
 *   2. the finished logo = the median of the last still stretch of samples before the fade-out
 *   3. letters = pixels outside the range the starfield has within a few pixels (it drifts a little)
 *   4. the fill from the edge is stopped by letters AND outline, with gaps of up to 4 pixels shut: a gap in the outline
 *      ends at a letter
 *   5. checks: size, place, shape, and how much of the cut is letters. A cut that fails is not saved: the launchers then
 *      show the title as text, which beats a broken logo. */
#pragma once
#include <algorithm>
#include <string>
#include <vector>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace tod_logo_cut {

typedef std::vector<unsigned char> Bytes;

struct Sample { Bytes rgb; double mean; double diff; };   /* reduced frame; average level; average change from the one before */

struct Cutter {
    int w = 0, h = 0, k = 1, mw = 0, mh = 0;      /* frame, reduction, reduced frame */
    std::vector<Sample> s;
    Bytes best; int best_at = -1;                 /* the newest still frame after the flash, full size RGB */
    int flash = -1, still_run = 0;
    mutable Bytes seen;                           /* tests: 0 sky, 80 outline, 160 letters, +60 = in the cut */

    static const int kMax = 72;

    void clear() { std::vector<Sample>().swap(s); Bytes().swap(best); best_at = flash = -1; still_run = 0; w = h = 0; }

    /* one presented frame (RGBA, stride in bytes) */
    void add(const unsigned char* px, int fw, int fh, int stride)
    {
        if (s.size() >= (size_t)kMax || fw < 320 || fh < 180) return;
        if (s.empty()) { w = fw; h = fh; k = std::max(1, (fw + 959) / 960); mw = fw / k; mh = fh / k; }
        else if (fw != w || fh != h) return;      /* the window changed size in the middle: the rest of it only */
        Sample n; n.rgb.resize((size_t)mw * mh * 3);
        long long sum = 0;
        for (int y = 0; y < mh; y++)
            for (int x = 0; x < mw; x++) {
                int c[3] = { 0, 0, 0 };
                for (int j = 0; j < k; j++) {
                    const unsigned char* p = px + (size_t)(y * k + j) * stride + (size_t)(x * k) * 4;
                    for (int i = 0; i < k; i++, p += 4) { c[0] += p[0]; c[1] += p[1]; c[2] += p[2]; }
                }
                unsigned char* d = &n.rgb[((size_t)y * mw + x) * 3];
                for (int q = 0; q < 3; q++) { d[q] = (unsigned char)(c[q] / (k * k)); sum += d[q]; }
            }
        const double cnt = (double)mw * mh * 3;
        n.mean = (double)sum / cnt; n.diff = 0;
        if (!s.empty()) {
            const Bytes& a = s.back().rgb; long long df = 0;
            for (size_t i = 0; i < a.size(); i++) df += abs((int)a[i] - (int)n.rgb[i]);
            n.diff = (double)df / cnt;
        }
        const int i = (int)s.size();
        if (n.mean > 150 && (flash < 0 || n.mean > s[flash].mean)) flash = i;
        const bool still = flash >= 0 && i > flash + 1 && is_still(n, s.back());
        still_run = still ? still_run + 1 : 0;
        if (still) {
            best.resize((size_t)w * h * 3); best_at = i;
            for (int y = 0; y < h; y++) {
                const unsigned char* p = px + (size_t)y * stride; unsigned char* d = &best[(size_t)y * w * 3];
                for (int x = 0; x < w; x++, p += 4, d += 3) { d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; }
            }
        }
        s.push_back(std::move(n));
    }

    static bool is_still(const Sample& n, const Sample& p) { const double dm = n.mean - p.mean; return n.diff < 6 && dm < 1 && dm > -1; }

    /* ---- small image helpers on 0/1 or grey planes of mw x mh ---- */
    int rad(double r) const { return std::max(1, (int)(r * mw / 960.0 + 0.5)); }
    Bytes extreme(const Bytes& a, int r, bool mx) const          /* the largest (smallest) value within r, a square */
    {
        Bytes t(a.size()), o(a.size());
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
            unsigned char v = a[(size_t)y * mw + x];
            for (int i = std::max(0, x - r); i <= std::min(mw - 1, x + r); i++) { const unsigned char q = a[(size_t)y * mw + i]; if (mx ? q > v : q < v) v = q; }
            t[(size_t)y * mw + x] = v;
        }
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
            unsigned char v = t[(size_t)y * mw + x];
            for (int i = std::max(0, y - r); i <= std::min(mh - 1, y + r); i++) { const unsigned char q = t[(size_t)i * mw + x]; if (mx ? q > v : q < v) v = q; }
            o[(size_t)y * mw + x] = v;
        }
        return o;
    }
    Bytes grow(const Bytes& a, int r) const { return extreme(a, r, true); }
    Bytes shrink(const Bytes& a, int r) const { return extreme(a, r, false); }
    /* 1 where a flood fill from the frame's edge over the 0 pixels does not come */
    Bytes unreached(const Bytes& wall) const
    {
        const int n = mw * mh; Bytes in((size_t)n, 1); std::vector<int> q; q.reserve((size_t)n);
        auto go = [&](int i) { if (in[(size_t)i] && !wall[(size_t)i]) { in[(size_t)i] = 0; q.push_back(i); } };
        for (int x = 0; x < mw; x++) { go(x); go((mh - 1) * mw + x); }
        for (int y = 0; y < mh; y++) { go(y * mw); go(y * mw + mw - 1); }
        for (size_t c = 0; c < q.size(); c++) {
            const int i = q[c], x = i % mw;
            if (x > 0) go(i - 1);
            if (x < mw - 1) go(i + 1);
            if (i >= mw) go(i - mw);
            if (i < n - mw) go(i + mw);
        }
        return in;
    }
    struct Piece { int n, x0, y0, x1, y1; long long core, luma; };
    std::vector<Piece> pieces(const Bytes& a, const Bytes& core, const Bytes& luma, std::vector<int>& id) const
    {
        const int n = mw * mh; id.assign((size_t)n, 0); std::vector<Piece> pc(1, Piece{ 0, 0, 0, 0, 0, 0, 0 }); std::vector<int> q;
        for (int s0 = 0; s0 < n; s0++) {
            if (!a[(size_t)s0] || id[(size_t)s0]) continue;
            const int c = (int)pc.size(); Piece p{ 0, mw, mh, -1, -1, 0, 0 };
            q.clear(); q.push_back(s0); id[(size_t)s0] = c;
            for (size_t u = 0; u < q.size(); u++) {
                const int i = q[u], x = i % mw, y = i / mw;
                p.n++; p.x0 = std::min(p.x0, x); p.x1 = std::max(p.x1, x); p.y0 = std::min(p.y0, y); p.y1 = std::max(p.y1, y);
                if (core[(size_t)i]) { p.core++; p.luma += luma[(size_t)i]; }
                const int nb[4] = { x > 0 ? i - 1 : -1, x < mw - 1 ? i + 1 : -1, i >= mw ? i - mw : -1, i < n - mw ? i + mw : -1 };
                for (int j : nb) if (j >= 0 && a[(size_t)j] && !id[(size_t)j]) { id[(size_t)j] = c; q.push_back(j); }
            }
            pc.push_back(p);
        }
        return pc;
    }
    Bytes median(const std::vector<int>& at) const
    {
        const size_t n = (size_t)mw * mh * 3, c = at.size(); Bytes o(n); std::vector<unsigned char> v(c);
        for (size_t i = 0; i < n; i++) {
            for (size_t j = 0; j < c; j++) v[j] = s[(size_t)at[j]].rgb[i];
            std::nth_element(v.begin(), v.begin() + (long)(c / 2), v.end());
            o[i] = v[c / 2];
        }
        return o;
    }

    /* The logo as RGBA (ow x oh); empty = no good cut, why says what was missing. */
    Bytes cut(int* ow, int* oh, std::string* why) const
    {
        char t[200]; const int ns = (int)s.size();
        auto no = [&](const char* m) { *why = m; return Bytes(); };
        if (ns < 12) return no("too few frames");
        if (flash < 0) return no("no white flash in the frames");
        const int far1 = flash - std::max(1, flash / 5), far0 = std::max(0, flash - std::max(3, flash / 2));   /* the wireframe before the flash left out */
        if (flash < 4 || far1 - far0 < 2) return no("no frames of the plain starfield");
        /* the flash fills the movie's picture: what stays dark in it are black bars beside or above it */
        int bx0 = mw, by0 = mh, bx1 = -1, by1 = -1;
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) if (s[(size_t)flash].rgb[((size_t)y * mw + x) * 3] > 90) { bx0 = std::min(bx0, x); bx1 = std::max(bx1, x); by0 = std::min(by0, y); by1 = std::max(by1, y); }
        const int pw = bx1 - bx0 + 1, pht = by1 - by0 + 1;
        if (pw < mw / 3 || pht < mh / 3) return no("no whole picture in the flash");
        const double stretch = ((double)pw / pht) / (16.0 / 9.0);          /* a movie stretched to another shape */
        std::vector<int> pre, hold;
        for (int i = std::max(far0, far1 - 6); i < far1; i++) pre.push_back(i);
        for (int i = ns - 1; i > flash + 1; i--) {
            if (is_still(s[(size_t)i], s[(size_t)i - 1])) { hold.push_back(i); if (hold.size() == 6) break; }
            else if (hold.size() >= 3) break;
            else hold.clear();
        }
        if (hold.size() < 3 || best_at < 0) return no("the finished logo was not on screen long enough");
        const Bytes B = median(pre), A = median(hold);
        const int n = mw * mh, r6 = rad(6);
        Bytes core((size_t)n, 0), up((size_t)n, 0), luma((size_t)n), wall((size_t)n);   /* up: brighter than the sky, so a letter itself and not its outline */
        for (int q = 0; q < 3; q++) {
            /* the sky still brightens until the flash: scaled to what it is at the end, by the frame's border (no logo there) */
            long long sa = 0, sb = 0;
            for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++)
                if (x >= bx0 && x <= bx1 && y >= by0 && y <= by1 && (x - bx0 < pw / 9 || bx1 - x < pw / 9 || y - by0 < pht / 6 || by1 - y < pht / 6)) { const size_t i = ((size_t)y * mw + x) * 3 + q; sa += A[i]; sb += B[i]; }
            const double gain = std::min(2.0, std::max(0.5, (double)sa / (double)std::max(1ll, sb)));
            Bytes b((size_t)n); for (int i = 0; i < n; i++) b[(size_t)i] = (unsigned char)std::min(255.0, B[(size_t)i * 3 + q] * gain);
            const Bytes hi = grow(b, r6), lo = shrink(b, r6);
            for (int i = 0; i < n; i++) { const int a = A[(size_t)i * 3 + q]; if (a - hi[(size_t)i] > 22) up[(size_t)i] = core[(size_t)i] = 1; else if (lo[(size_t)i] - a > 22) core[(size_t)i] = 1; }
        }
        for (int i = 0; i < n; i++) luma[(size_t)i] = (unsigned char)((A[(size_t)i * 3] * 54 + A[(size_t)i * 3 + 1] * 183 + A[(size_t)i * 3 + 2] * 19) >> 8);
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++)       /* bars and the picture's edge: sky */
            if (x <= bx0 || x >= bx1 || y <= by0 || y >= by1) { const size_t i = (size_t)y * mw + x; core[i] = up[i] = 0; luma[i] = 255; }
        int dark = 0; { int hist[256] = { 0 }, c = 0; for (int i = 0; i < n; i++) hist[luma[(size_t)i]]++; while (dark < 60 && (c += hist[dark]) < n / 200) dark++; }
        dark += 12;                                                    /* the outline: as dark as this picture gets, some video levels start at 16 */
        core = grow2(shrink2(core));                                   /* single noisy pixels off */
        for (int i = 0; i < n; i++) wall[(size_t)i] = core[(size_t)i] || luma[(size_t)i] <= dark;
        wall = shrink(grow(wall, rad(2)), rad(2));                     /* gaps of up to 4 pixels shut */
        Bytes keep = unreached(wall);
        keep = grow(shrink(keep, rad(2)), rad(2));                     /* thin tails and stars off */
        up = grow2(shrink2(up)); std::vector<int> id; const std::vector<Piece> pc = pieces(keep, up, luma, id);   /* core, luma: of the letters proper, without their outline */
        int big = 0; for (int c = 1; c < (int)pc.size(); c++) if (pc[(size_t)c].n > pc[(size_t)big].n) big = c;
        if (!big) return no("nothing that looks like a logo");
        const Piece P = pc[(size_t)big]; const int ph = P.y1 - P.y0 + 1;
        std::vector<char> on(pc.size(), 0); on[(size_t)big] = 1;
        for (int c = 1; c < (int)pc.size(); c++) {                     /* the subtitle's letters can stand on their own: white, just under the rest */
            const Piece& p = pc[(size_t)c]; const int cx = (p.x0 + p.x1) / 2, cy = (p.y0 + p.y1) / 2;
            if (p.n > P.n / 300 && cx >= P.x0 && cx <= P.x1 && cy >= P.y0 + ph / 2 && cy <= P.y0 + ph * 27 / 20 && p.core * 100 > (long long)p.n * 35 && p.luma * P.core > P.luma * p.core) on[(size_t)c] = 1;
        }
        /* Sky as dark as the outline can touch it: only what is within reach of the lettering, and a star in that sky is
         * a letter to nobody: the largest group of letters counts, and the words of the subtitle, which stand on their own
         * in a small picture (TOOLS was lost here on the Thor), so every group of some size inside the logo's place. */
        std::vector<int> ni; const std::vector<Piece> np = pieces(grow(grow(shrink(core, rad(1)), rad(1)), rad(9)), core, luma, ni); int nb = 0;
        for (int c = 1; c < (int)np.size(); c++) if (np[(size_t)c].core > np[(size_t)nb].core) nb = c;
        std::vector<char> letters(np.size(), 0);
        for (int c = 1; c < (int)np.size(); c++) {
            const Piece& p = np[(size_t)c]; const int cx = (p.x0 + p.x1) / 2, cy = (p.y0 + p.y1) / 2;
            letters[(size_t)c] = c == nb || (p.core * 250 > np[(size_t)nb].core && cx >= P.x0 && cx <= P.x1 && cy >= P.y0 && cy <= P.y0 + ph * 27 / 20);
        }
        Bytes out((size_t)n); for (int i = 0; i < n; i++) out[(size_t)i] = id[(size_t)i] && on[(size_t)id[(size_t)i]] && letters[(size_t)ni[(size_t)i]];
        /* The dark edge around every letter is wider than this everywhere: whole, also where sky as dark as the edge ran into it. */
        Bytes own = up; for (int i = 0; i < n; i++) own[(size_t)i] = own[(size_t)i] && letters[(size_t)ni[(size_t)i]] && out[(size_t)i];
        own = grow(own, rad(3)); for (int i = 0; i < n; i++) out[(size_t)i] = out[(size_t)i] || own[(size_t)i];
        out = unreached(out);                                          /* the dark holes inside */
        seen.resize((size_t)n); for (int i = 0; i < n; i++) seen[(size_t)i] = (unsigned char)((core[(size_t)i] ? 160 : luma[(size_t)i] <= dark ? 80 : 0) + (out[(size_t)i] ? 60 : 0));
        long long cnt = 0, cc = 0; int x0 = mw, y0 = mh, x1 = -1, y1 = -1;
        for (int i = 0; i < n; i++) if (out[(size_t)i]) { cnt++; cc += core[(size_t)i]; const int x = i % mw, y = i / mw; x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
        if (x1 < x0) return no("nothing left after the cut");
        const double bw = x1 - x0 + 1, bh = y1 - y0 + 1, asp = bw / bh / stretch, fill = (double)cnt / (bw * bh), let = (double)cc / (double)cnt, mid = ((x0 + x1) / 2.0 - bx0) / pw;
        snprintf(t, sizeof t, "width %.2f of the frame, shape %.2f, filled %.2f, letters %.2f, middle %.2f", bw / pw, asp, fill, let, mid);
        *why = t;
        if (bw / pw < 0.5 || bw / pw > 0.8 || asp < 2.35 || asp > 3.05 || fill < 0.68 || let < 0.70 || mid < 0.42 || mid > 0.58) { *why = "not the whole logo: " + *why; return Bytes(); }
        /* full size, the edge softened */
        const int fx0 = std::max(0, x0 * k - 2), fy0 = std::max(0, y0 * k - 2), fx1 = std::min(w - 1, x1 * k + k + 1), fy1 = std::min(h - 1, y1 * k + k + 1);
        const int cw = fx1 - fx0 + 1, ch = fy1 - fy0 + 1;
        Bytes o((size_t)cw * ch * 4);
        auto at = [&](int x, int y) -> int { return x >= 0 && y >= 0 && x < mw * k && y < mh * k ? out[(size_t)(y / k) * mw + x / k] : 0; };
        const int r = std::max(1, k - 1 + (k == 1)), side = 2 * r + 1;
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
            int a = 0;
            for (int j = -r; j <= r; j++) for (int i = -r; i <= r; i++) a += at(fx0 + x + i, fy0 + y + j);
            unsigned char* d = &o[((size_t)y * cw + x) * 4];
            memcpy(d, &best[((size_t)(fy0 + y) * w + fx0 + x) * 3], 3);
            d[3] = (unsigned char)(a * 255 / (side * side));
        }
        *ow = cw; *oh = ch;
        if (stretch > 1.06 || stretch < 0.94) {                        /* back to its own shape */
            const int nw = std::max(1, (int)(cw / stretch + 0.5)); Bytes p((size_t)nw * ch * 4);
            for (int y = 0; y < ch; y++) for (int x = 0; x < nw; x++) {
                const double f = std::min((double)cw - 1, std::max(0.0, (x + 0.5) * stretch - 0.5)); const int i = std::min(std::max(0, cw - 2), (int)f); const double a = f - i;
                for (int q = 0; q < 4; q++) p[((size_t)y * nw + x) * 4 + q] = (unsigned char)(o[((size_t)y * cw + i) * 4 + q] * (1 - a) + o[((size_t)y * cw + std::min(cw - 1, i + 1)) * 4 + q] * a + 0.5);
            }
            *ow = nw; return p;
        }
        return o;
    }
    /* 2 x 2 opening */
    Bytes shrink2(const Bytes& a) const { Bytes o(a.size(), 0); for (int y = 0; y + 1 < mh; y++) for (int x = 0; x + 1 < mw; x++) { const size_t i = (size_t)y * mw + x; o[i] = a[i] && a[i + 1] && a[i + mw] && a[i + mw + 1]; } return o; }
    Bytes grow2(const Bytes& a) const { Bytes o(a.size(), 0); for (int y = 0; y + 1 < mh; y++) for (int x = 0; x + 1 < mw; x++) { const size_t i = (size_t)y * mw + x; if (a[i]) o[i] = o[i + 1] = o[i + mw] = o[i + mw + 1] = 1; } return o; }
};

/* The mark of a cut made by this version, in the PNG itself (a text chunk after its header). Both launchers draw the
 * file only when it has it (store.cpp, TodStore.java), and a start of the game without it makes a new one. */
static const char kMark[] = "RACiT-logo\0cut 2";   /* 16 bytes */
static inline uint32_t png_crc(const unsigned char* p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static inline void png_mark(Bytes& png)
{
    if (png.size() < 33 || memcmp(&png[12], "IHDR", 4) != 0) return;
    const uint32_t len = (uint32_t)sizeof kMark - 1; Bytes c(8 + len + 4);
    c[0] = 0; c[1] = 0; c[2] = 0; c[3] = (unsigned char)len; memcpy(&c[4], "tEXt", 4); memcpy(&c[8], kMark, len);
    const uint32_t crc = png_crc(&c[4], 4 + len);
    for (int i = 0; i < 4; i++) c[8 + len + (size_t)i] = (unsigned char)(crc >> (24 - 8 * i));
    png.insert(png.begin() + 33, c.begin(), c.end());
}
/* head = the first bytes of the file (64 are enough) */
static inline bool png_marked(const unsigned char* head, size_t n) { return n >= 33 + 8 + sizeof kMark - 1 && memcmp(head + 37, "tEXt", 4) == 0 && memcmp(head + 41, kMark, sizeof kMark - 1) == 0; }

}  // namespace tod_logo_cut
