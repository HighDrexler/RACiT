/*
 * Patched Options archive, made by tod.exe itself (release 1.2.1; the Python tools/menu/menu_patch.py makes the same bytes).
 *
 * The port's rows in the game's own Options page (src/ui/tod_settings_menu.cpp) need the user's global_cached.psarc with
 * the "optHandler" Lua chunk of /built/anark/frontend/built.dat and /built/anark/pause/built.dat replaced by ours
 * (tools/menu/lua/optHandler.lua, compiled to Lua 5.0 bytecode and embedded as menu_opt_handler.inc by
 * tools/menu/gen_menu_inc.py). Nothing of the game is stored in this repository: the patch is spliced into the user's
 * own file at start, into the mods folder (src/patches/mods.cpp), twice (disc copy and HDD copy, same bytes):
 *
 *   <mods>\PS3_GAME\USRDIR\packed\game\global_cached.psarc
 *   <mods>\game\BCUS98127\USRDIR\packed\game\global_cached.psarc
 *   <mods>\global_cached.menu.stamp         size + hash of the original's TOC + script id + size of the output
 *
 * Same steps as menu_patch.py: entries found by NAME in the manifest (entry 0), chunk 0 of each built.dat replaced by the
 * chunk fitted to the stock slot (debug info dropped, an unused string constant pads the rest: a chunk of another length
 * moves the later sections and the game fails to load the last script), the psarc rewritten IN PLACE (TOC and block-size
 * table keep their length, the new data is appended at the end). The original is only read.
 *
 *   TOD_MENU=0 : nothing is done.  Any error: one "[menu] skipped: <reason>" line, partial output deleted, stock menu.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <algorithm>
#include <string>
#include <vector>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <zlib.h>

namespace fs = std::filesystem;

namespace {

#if __has_include("menu_opt_handler.inc")
#include "menu_opt_handler.inc"
#define TOD_HAVE_MENU_SCRIPT 1
#else   /* a source tree without the generated script: builds, and the stock Options menu stays */
#define TOD_HAVE_MENU_SCRIPT 0
#define TOD_MENU_SCRIPT_ID "none"
static const unsigned char kOptHandlerA[1] = { 0 };
static const unsigned char kOptHandlerB[1] = { 0 };
#endif

typedef std::vector<uint8_t> Bytes;

struct Fail { std::string why; };
[[noreturn]] void fail(const std::string& s) { throw Fail{s}; }

uint64_t be(const uint8_t* p, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = (v << 8) | p[i]; return v; }
void put_be(uint8_t* p, uint64_t v, int n) { for (int i = n - 1; i >= 0; i--) { p[i] = (uint8_t)v; v >>= 8; } }
uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

uint64_t fnv(uint64_t h, const uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }

struct Psarc {
    fs::path path;
    Bytes hdr, toc, tbl;
    uint32_t toc_len = 0, esz = 0, n = 0, bs = 0;
    int w = 2;
    uint64_t file_size = 0;
    struct Ent { uint32_t b0; uint64_t usize, off; };
    std::vector<Ent> ents;
    std::vector<uint32_t> sizes;
    std::ifstream f;

    void open(const fs::path& p) {
        path = p;
        std::error_code ec;
        file_size = fs::file_size(p, ec);
        if (ec) fail("cannot stat " + p.string());
        f.open(p, std::ios::binary);
        if (!f) fail("cannot open " + p.string());
        hdr.resize(32);
        f.read((char*)hdr.data(), 32);
        if (!f || memcmp(hdr.data(), "PSAR", 4) != 0 || memcmp(hdr.data() + 8, "zlib", 4) != 0) fail("not a zlib PSARC");
        toc_len = (uint32_t)be(&hdr[12], 4); esz = (uint32_t)be(&hdr[16], 4);
        n = (uint32_t)be(&hdr[20], 4); bs = (uint32_t)be(&hdr[24], 4);
        w = bs <= 65536 ? 2 : (bs <= 16u * 1024 * 1024 ? 3 : 4);
        if (esz < 30 || (uint64_t)n * esz + 32 > toc_len || toc_len > (64u << 20) || bs == 0 || bs > (64u << 20)) fail("bad PSARC header");
        toc.resize((size_t)n * esz);
        f.read((char*)toc.data(), (std::streamsize)toc.size());
        tbl.resize(toc_len - 32 - toc.size());
        f.read((char*)tbl.data(), (std::streamsize)tbl.size());
        if (!f) fail("short PSARC table of contents");
        ents.resize(n);
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t* e = &toc[(size_t)i * esz];
            ents[i] = {(uint32_t)be(e + 16, 4), be(e + 20, 5), be(e + 25, 5)};
        }
        sizes.resize(tbl.size() / w);
        for (size_t i = 0; i < sizes.size(); i++) sizes[i] = (uint32_t)be(&tbl[i * w], w);
    }

    Bytes extract(uint32_t idx) {
        if (idx >= n) fail("entry out of range");
        const Ent& e = ents[idx];
        Bytes out;
        out.reserve((size_t)e.usize);
        f.clear();
        f.seekg((std::streamoff)e.off);
        uint32_t bi = e.b0;
        Bytes raw, dec(bs);
        while (out.size() < e.usize) {
            const size_t want = (size_t)std::min<uint64_t>(bs, e.usize - out.size());
            if (bi >= sizes.size()) fail("block index out of range");
            size_t z = sizes[bi];
            if (z == 0 && want == 65536) z = 65536;
            raw.resize(z);
            f.read((char*)raw.data(), (std::streamsize)z);
            if (!f) fail("short read in an entry");
            if (z == want) out.insert(out.end(), raw.begin(), raw.end());
            else {
                uLongf dl = (uLongf)dec.size();
                if (uncompress(dec.data(), &dl, raw.data(), (uLong)z) != Z_OK) fail("zlib error in an entry");
                out.insert(out.end(), dec.begin(), dec.begin() + dl);
            }
            bi++;
        }
        out.resize((size_t)e.usize);
        return out;
    }
};

/* menu_patch.py pad_fill: PAD0PAD1..PADF, restarting at each gap */
void pad_fill(uint8_t* p, size_t n)
{
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        const size_t k = i / 4, c = i % 4;
        p[i] = c == 0 ? 'P' : c == 1 ? 'A' : c == 2 ? 'D' : (uint8_t)hex[k & 15];
    }
}

/* lua50_patch.py split_chunks + fit_chunk + rebuild_container, for the case the chunk keeps its length (always true here) */
Bytes patch_dat(const Bytes& d)
{
    if (d.size() < 0x40) fail("built.dat too small");
    const uint32_t nsec = (uint32_t)be(&d[8], 4);
    if (nsec == 0 || nsec > 64 || 0x20 + 16u * nsec > d.size()) fail("bad built.dat section table");
    struct Sec { uint32_t id, off, cnt, size; };
    std::vector<Sec> secs(nsec);
    for (uint32_t i = 0; i < nsec; i++) {
        const uint8_t* s = &d[0x20 + 16 * i];
        secs[i] = {(uint32_t)be(s, 4), (uint32_t)be(s + 4, 4), (uint32_t)be(s + 8, 4), (uint32_t)be(s + 12, 4)};
    }
    int si = -1;
    for (uint32_t i = 0; i < nsec; i++) if (secs[i].id == 0x20730) { si = (int)i; break; }
    if (si < 0 || (uint32_t)si + 1 >= nsec) fail("no script section in built.dat");
    const Sec sec = secs[si];
    if ((uint64_t)sec.off + sec.size > d.size()) fail("script section outside the file");
    const uint32_t nch = (uint32_t)be(&d[sec.off], 4);
    if (nch == 0 || nch > 4096 || (uint64_t)sec.off + 4 + 4 * (nch + 2) > d.size()) fail("bad script section");
    const uint32_t o0 = (uint32_t)be(&d[sec.off + 4], 4), o1 = (uint32_t)be(&d[sec.off + 8], 4);
    const uint32_t first = sec.off + 4 + 4 * (nch + 2);
    if (o1 <= o0 || (uint64_t)first + o1 > sec.off + (uint64_t)sec.size) fail("bad chunk offsets");
    const uint32_t a = first + o0, slot = o1 - o0;
    /* chunk 0 must be the stock "optHandler" (header 14 + test number 4, then the source name) */
    static const uint8_t head[] = {0x1b, 'L', 'u', 'a', 0x50, 0x01, 0x04, 0x04, 0x04, 0x06, 0x08, 0x09, 0x09, 0x04, 0x3b, 0xaf, 0xef, 0x4b};
    static const uint8_t src[] = {11, 0, 0, 0, 'o', 'p', 't', 'H', 'a', 'n', 'd', 'l', 'e', 'r', 0};
    if (memcmp(&d[a], head, sizeof head) != 0 || memcmp(&d[a + 18], src, sizeof src) != 0) fail("chunk 0 is not optHandler: unknown built.dat");
    const size_t base = sizeof kOptHandlerA + sizeof kOptHandlerB;
    if (slot < base + 6) fail("slot too small for the script");
    const size_t pad = slot - base;                       /* a padding constant is 1 + 4 + (pad - 5) bytes */
    Bytes chunk;
    chunk.reserve(slot);
    chunk.insert(chunk.end(), kOptHandlerA, kOptHandlerA + sizeof kOptHandlerA);
    chunk.push_back(4);
    const uint32_t slen = (uint32_t)(pad - 5);
    for (int i = 0; i < 4; i++) chunk.push_back((uint8_t)(slen >> (8 * i)));
    chunk.insert(chunk.end(), slen - 1, 'P');
    chunk.push_back(0);
    chunk.insert(chunk.end(), kOptHandlerB, kOptHandlerB + sizeof kOptHandlerB);
    if (chunk.size() != slot) fail("internal: chunk size");
    const uint32_t nxt_old = secs[si + 1].off;
    const uint32_t body_end = sec.off + sec.size;
    const uint32_t new_nxt = (body_end + 0x7F) & ~0x7Fu;
    if (new_nxt != nxt_old || body_end > nxt_old) fail("unexpected section alignment in built.dat");
    Bytes out(d);
    memcpy(&out[a], chunk.data(), slot);
    pad_fill(&out[body_end], nxt_old - body_end);
    return out;
}

/* The USA disc 01.00 (public issue 218). The program is made from 02.00, which finds the game's files by their place in
 * /packed/game/global_cached.toc, a fixed list of 16-byte rows; 02.00 has one row more, /disc/pic1_jp.png at 0x1120, so with
 * 01.00's list every later file (all level tables) is the wrong one and the first level never loads. The row is put into the
 * copy, pointing at the disc's own /disc/pic1.png. The list ends in its pointers (offsets into the list itself), from a pair
 * (0, first word) to the end: whatever points at or past the new row moves by 16. Empty result: not 01.00's list. */
const char* const kTable = "/packed/game/global_cached.toc";
Bytes table_0100(const Bytes& t)
{
    const uint32_t at = 0x1120, n = (uint32_t)t.size();
    auto u = [&](uint32_t o) { return (uint32_t)be(&t[o], 4); };
    auto is = [&](uint32_t o, const char* nm) { const size_t l = strlen(nm) + 1; return o < n && l <= n - o && memcmp(&t[o], nm, l) == 0; };
    if (n < 0x2000 || n % 4 || u(0) != 0x160C) return Bytes();          /* 02.00: 0x161C */
    uint32_t src = 0;
    for (uint32_t o = 0xFEC; o < at; o += 16) if (is(u(o), "/disc/pic1.png")) src = o;
    uint32_t list = 0;
    for (uint32_t o = at; o + 8 <= n; o += 4) if (u(o) == 0 && u(o + 4) == u(0)) { list = o; break; }
    if (!src || !list) fail("01.00's file list has another layout");
    auto mv = [&](uint32_t w) { return w >= at ? w + 16 : w; };
    Bytes out(t.begin(), t.begin() + at);
    out.insert(out.end(), t.begin() + src, t.begin() + src + 16);
    out.insert(out.end(), t.begin() + at, t.end());
    put_be(&out[at], mv(u(src)), 4);
    uint32_t k = list, last = 0;                                          /* first part: (place, pointer already at that place) */
    for (; k + 8 <= n && u(k) + 4 <= list && (k == list || u(k) > last) && u(u(k)) == u(k + 4); k += 8) {
        last = u(k);
        put_be(&out[mv(last)], mv(u(k + 4)), 4);
    }
    if (k - list < 8 * 100) fail("01.00's file list has another layout (pointers)");
    Bytes tail;
    auto add = [&](uint32_t w) { uint8_t b[4]; put_be(b, w, 4); tail.insert(tail.end(), b, b + 4); };
    bool put = false;
    for (uint32_t o = list; o < n; o += 4) {
        if (!put && o < k && (o - list) % 8 == 0 && u(o) >= at) { add(at); add(mv(u(src))); put = true; }
        add(mv(u(o)));
    }
    if (!put) fail("01.00's file list has another layout (row)");
    out.resize(list + 16);
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
}

/* entries by name in the manifest (entry 0); manifest line k = TOC entry k+1 */
std::vector<std::string> manifest(Psarc& s)
{
    const Bytes man = s.extract(0);
    std::vector<std::string> names;
    std::string cur;
    for (size_t i = 0; i <= man.size(); i++) {
        if (i < man.size() && man[i] != '\n') { cur += (char)man[i]; continue; }
        const size_t a = cur.find_first_not_of("\r\0 ", 0, 3), b = cur.find_last_not_of("\r\0 ", std::string::npos, 3);
        if (a != std::string::npos) names.push_back(cur.substr(a, b - a + 1));
        cur.clear();
    }
    return names;
}

uint32_t entry_of(const std::vector<std::string>& names, const std::string& t)
{
    for (size_t i = 0; i < names.size(); i++) if (names[i] == t) return (uint32_t)i + 1;
    fail("entry not found in the manifest: " + t);
}

/* 01.00's decrypter puzzle (class size 0x5320) has 20 path entries of 8 bytes, 02.00's (0x53C0) 40, in its data as in the program.
 * gameplay.dat keeps such a block for every puzzle and one as the class default. The 20 empty entries are put in, whatever
 * lies behind them moves (sections start at a multiple of 0x80), and the file's own pointer list (offset and count at 0x10)
 * says which words are offsets. The result is 02.00's file byte for byte, on all five levels. Empty result: no old block. */
const uint32_t kPuzzleOld = 0x5320, kPuzzleNew = 0x53C0, kPuzzleAdd = kPuzzleNew - kPuzzleOld, kPuzzleCut = 0x3C;
Bytes gameplay_0100(const Bytes& x)
{
    auto u = [&](uint64_t o) { if (o % 4 || o + 4 > x.size()) fail("gameplay.dat: offset outside the file"); return (uint32_t)be(&x[(size_t)o], 4); };
    struct Sec { uint32_t off, cnt, size; uint64_t len; };
    const uint32_t nsec = u(8), fix = u(16), nfix = u(20);
    if (u(0) != 0x49474857 || !nsec || nsec > 64 || x.size() > (64u << 20) || (uint64_t)fix + 4ull * nfix != x.size()) fail("gameplay.dat has another layout");
    std::vector<Sec> order;
    Sec inst{}, sizes{}, defs{};                                     /* placed objects (0x48 each), class sizes, class defaults */
    for (uint32_t i = 0; i < nsec; i++) {
        const uint32_t r = 32 + 16 * i, cnt = u(r + 8);
        Sec c{u(r + 4), cnt, u(r + 12), 0};
        c.len = cnt >> 28 ? (uint64_t)c.size * (cnt & 0xFFFFFF) : c.size;
        if (c.off % 4 || c.off + c.len > fix) fail("gameplay.dat: section outside the file");
        order.push_back(c);
        if (u(r) == 0x7340) inst = c; else if (u(r) == 0x25380) sizes = c; else if (u(r) == 0x25340) defs = c;
    }
    std::sort(order.begin(), order.end(), [](const Sec& a, const Sec& b) { return a.off < b.off; });
    for (size_t i = 0; i < order.size(); i++) if (order[i].off + order[i].len > (i + 1 < order.size() ? order[i + 1].off : fix)) fail("gameplay.dat: sections overlap");
    if (order[0].off < 32 + 16 * nsec || order.back().off + order.back().len != fix) fail("gameplay.dat has another layout");
    if (inst.size != 0x48 || sizes.size != 4 || defs.size != 4 || sizes.cnt != defs.cnt) fail("gameplay.dat: object tables not found");
    std::vector<uint32_t> blk, words;                                /* old blocks; places that hold a block's size */
    for (uint64_t o = inst.off; o < inst.off + inst.len; o += 0x48) if (u(o + 56) == kPuzzleOld) { blk.push_back(u(o)); words.push_back((uint32_t)o + 56); }
    for (uint32_t o = 0; o < sizes.len; o += 4) if (u(sizes.off + o) == kPuzzleOld) { blk.push_back(u(defs.off + o)); words.push_back(sizes.off + o); }
    if (blk.empty()) return Bytes();
    std::sort(blk.begin(), blk.end());
    blk.erase(std::unique(blk.begin(), blk.end()), blk.end());

    Bytes out(x.begin(), x.begin() + order[0].off);
    std::vector<std::pair<uint32_t, uint32_t>> moved{{0, 0}};         /* from this old offset on: moved by */
    size_t placed = 0;
    for (const Sec& c : order) {
        if (c.off % 128 == 0) { const size_t e = out.size(); out.resize((e + 127) & ~(size_t)127); pad_fill(out.data() + e, out.size() - e); }
        moved.push_back({c.off, (uint32_t)(out.size() - c.off)});
        uint32_t p = c.off;
        for (uint32_t b : blk) {
            if (b < c.off || b >= c.off + c.len) continue;
            if (b < p || (uint64_t)b + kPuzzleOld > c.off + c.len || u(b + 0x18) != kPuzzleOld - 0x30) fail("gameplay.dat: unexpected puzzle block");
            out.insert(out.end(), x.begin() + p, x.begin() + b + kPuzzleCut);
            out.resize(out.size() + kPuzzleAdd);
            p = b + kPuzzleCut;
            moved.push_back({p, moved.back().second + kPuzzleAdd});
            placed++;
        }
        out.insert(out.end(), x.begin() + p, x.begin() + (size_t)(c.off + c.len));
    }
    if (placed != blk.size()) fail("gameplay.dat: puzzle block outside the sections");
    moved.push_back({fix, (uint32_t)(out.size() - fix)});
    out.insert(out.end(), x.begin() + fix, x.end());

    auto mv = [&](uint32_t v) {
        size_t i = moved.size() - 1;
        while (moved[i].first > v) i--;
        return v + moved[i].second;
    };
    auto set = [&](uint32_t old_place, uint32_t v) { put_be(&out.at((size_t)mv(old_place) + 3) - 3, v, 4); };
    for (uint32_t i = 0; i < nsec; i++) {
        const uint32_t r = 32 + 16 * i, off = u(r + 4), size = u(r + 12);
        uint32_t add = 0;
        if (!(u(r + 8) >> 28)) for (uint32_t b : blk) if (b >= off && b - off < size) add += kPuzzleAdd;
        set(r + 4, mv(off));
        set(r + 12, size + add);
    }
    set(16, mv(fix));
    for (uint32_t i = 0; i < nfix; i++) {
        const uint32_t q = u(fix + 4 * i);
        set(fix + 4 * i, mv(q));
        set(q, mv(u(q)));
    }
    for (uint32_t w : words) set(w, kPuzzleNew);
    for (uint32_t b : blk) set(b + 0x18, kPuzzleNew - 0x30);
    return out;
}

struct Planned { uint32_t idx; uint64_t usize; std::vector<uint32_t> blocks; Bytes blob; };

Planned plan(uint32_t idx, const Bytes& raw, uint32_t bs, int w)
{
    Planned p; p.idx = idx; p.usize = raw.size();
    Bytes z;
    for (size_t o = 0; o < std::max<size_t>(raw.size(), 1); o += bs) {
        const size_t len = std::min<size_t>(bs, raw.size() - o);
        uLongf zl = compressBound((uLong)len);
        z.resize(zl);
        if (compress2(z.data(), &zl, raw.data() + o, (uLong)len, 9) != Z_OK) fail("zlib compress failed");
        const uint8_t* src = z.data();
        size_t n = zl;
        if (n >= len) { src = raw.data() + o; n = len; }     /* stored */
        p.blob.insert(p.blob.end(), src, src + n);
        p.blocks.push_back((w == 2 && n == 65536) ? 0 : (uint32_t)n);
    }
    return p;
}

void write_file(const fs::path& out, Psarc& s, const std::vector<Planned>& planned)
{
    Bytes tbl(s.tbl), toc(s.toc);
    uint64_t pos = s.file_size;
    for (const Planned& p : planned) {
        const Psarc::Ent& e = s.ents[p.idx];
        const uint64_t old_nb = (e.usize + s.bs - 1) / s.bs;
        if (p.blocks.size() > old_nb) fail("entry needs more blocks than it had");
        for (uint64_t k = 0; k < old_nb; k++) put_be(&tbl[(e.b0 + k) * s.w], k < p.blocks.size() ? p.blocks[k] : 0, s.w);
        uint8_t* t = &toc[(size_t)p.idx * s.esz];
        put_be(t + 20, p.usize, 5);
        put_be(t + 25, pos, 5);
        pos += p.blob.size();
    }
    std::ofstream o(out, std::ios::binary | std::ios::trunc);
    if (!o) fail("cannot create " + out.string());
    o.write((const char*)s.hdr.data(), (std::streamsize)s.hdr.size());
    o.write((const char*)toc.data(), (std::streamsize)toc.size());
    o.write((const char*)tbl.data(), (std::streamsize)tbl.size());
    s.f.clear();
    s.f.seekg(s.toc_len);
    Bytes buf(8u << 20);
    for (;;) {
        s.f.read((char*)buf.data(), (std::streamsize)buf.size());
        const std::streamsize g = s.f.gcount();
        if (g <= 0) break;
        o.write((const char*)buf.data(), g);
    }
    for (const Planned& p : planned) o.write((const char*)p.blob.data(), (std::streamsize)p.blob.size());
    o.flush();
    if (!o) fail("write error (disk full?)");
}

const char* const kTargets[2] = {"/built/anark/frontend/built.dat", "/built/anark/pause/built.dat"};

std::string fingerprint(Psarc& s)
{
    uint64_t h = 1469598103934665603ull;
    h = fnv(h, s.hdr.data(), s.hdr.size());
    h = fnv(h, s.toc.data(), s.toc.size());
    h = fnv(h, s.tbl.data(), s.tbl.size());
    char b[128];
    snprintf(b, sizeof b, "script=%s size=%llu toc=%016llx", TOD_MENU_SCRIPT_ID, (unsigned long long)s.file_size, (unsigned long long)h);
    return b;
}

std::string read_text(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return s;
}

/* The five levels with a decrypter, for a 01.00 disc: a copy of level_cached.psarc in the mods folder with gameplay.dat converted
 * (gameplay_0100) and its size in the level's file list. About 780 MB in all, made once. With another disc our copies go.
 * Returns the lists of the copies in use (name, content): global_cached.psarc holds each of them a second time, and that is the
 * one the game takes the sizes from. With the old size there gameplay.dat is cut off and the level hangs while loading. */
using Lists = std::vector<std::pair<std::string, Bytes>>;
const char* const kPuzzleLevels[5] = {"fastoon_return", "imperial fight fest", "meridian city", "sargasso", "zordoom prison"};

Lists levels(const fs::path& mods, bool v0100)
{
    Lists out_lists;
    const char* vr = getenv("PS3_VFS_ROOT");
    const fs::path root = (vr && *vr) ? fs::path(vr) : fs::path("game/disc");
    for (const char* lv : kPuzzleLevels) {
        std::error_code ec;
        const std::string l = lv;
        const fs::path tail = fs::path("USRDIR") / "packed" / "levels" / l / "level_cached.psarc";
        const fs::path out = mods / "PS3_GAME" / tail, stamp = mods / ("level_cached." + l + ".0100.stamp"), tmp = out.string() + ".tmp";
        const bool had_stamp = fs::is_regular_file(stamp, ec);
        if (!v0100) {
            if (had_stamp) { fs::remove(out, ec); fs::remove(stamp, ec); }
            continue;
        }
        if (!had_stamp && fs::exists(out, ec)) { fprintf(stderr, "[menu] 01.00: %s has a file of its own in the mods folder, left alone\n", lv); continue; }
        const std::string gn = "/built/levels/" + l + "/gameplay.dat", tn = "/packed/levels/" + l + "/level_cached.toc";
        bool making = false;
        /* the disc's own level then: no half-made copy may stay, its list is not in use */
        auto failed = [&](const char* why) {
            fprintf(stderr, "[menu] 01.00: %s NOT converted, its decrypter puzzles will not work: %s\n", lv, why);
            fs::remove(tmp, ec);
            if (making || had_stamp) { fs::remove(out, ec); fs::remove(stamp, ec); }
        };
        try {
            fs::path src = root / "PS3_GAME" / tail;
            if (!fs::is_regular_file(src, ec)) src = root / tail;
            Psarc s;
            s.open(src);
            const std::string fp = fingerprint(s) + " puzzle=4";
            if (had_stamp && fs::is_regular_file(out, ec) && read_text(stamp) == fp + " out=" + std::to_string((unsigned long long)fs::file_size(out, ec)) + "\n") {
                Psarc have;
                have.open(out);
                out_lists.push_back({tn, have.extract(entry_of(manifest(have), tn))});
                continue;
            }
            const auto t0 = std::chrono::steady_clock::now();
            fs::remove(out, ec);
            if (fs::exists(out, ec)) fail("cannot replace " + out.string());
            fs::remove(stamp, ec);
            making = true;
            if (fs::space(mods, ec).available < s.file_size + (600ull << 20)) fail("not enough free disk space");   /* 600 MB: global_cached.psarc twice, needed more */
            const std::vector<std::string> names = manifest(s);
            const uint32_t gi = entry_of(names, gn), ti = entry_of(names, tn);
            const Bytes old = s.extract(gi), now = gameplay_0100(old);
            if (now.empty()) fail("no puzzle of the old size");
            Bytes list = s.extract(ti);
            const auto at = std::search(list.begin(), list.end(), gn.c_str(), gn.c_str() + gn.size() + 1);
            uint32_t rows = 0;                                      /* row: name, size, 0, 0 */
            for (size_t o = 0; at != list.end() && o + 8 <= list.size(); o += 4)
                if (be(&list[o], 4) == (uint64_t)(at - list.begin()) && be(&list[o + 4], 4) == old.size()) { put_be(&list[o + 4], now.size(), 4); rows++; }
            if (rows != 1) fail("gameplay.dat not found in the level's file list");
            std::vector<Planned> planned;
            planned.push_back(plan(gi, now, s.bs, s.w));
            planned.push_back(plan(ti, list, s.bs, s.w));
            fs::create_directories(out.parent_path(), ec);
            write_file(tmp, s, planned);
            fs::rename(tmp, out, ec);
            if (ec) fail("cannot rename into " + out.string());
            std::ofstream st(stamp, std::ios::binary | std::ios::trunc);
            st << fp << " out=" << (unsigned long long)fs::file_size(out, ec) << "\n";
            st.close();
            if (!st) fail("cannot write the stamp");
            out_lists.push_back({tn, list});
            fprintf(stderr, "[menu] 01.00: %s converted in %ld ms\n", lv, (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        } catch (const std::exception& e) { failed(e.what()); } catch (const Fail& f) { failed(f.why.c_str()); }
    }
    return out_lists;
}

/* menu: put the port's Options script in. Without it only a 01.00 disc gets a copy (its file lists). */
void run(const fs::path& mods, bool menu, bool* v0100)
{
    std::error_code ec;
    const char* vr = getenv("PS3_VFS_ROOT");
    const fs::path root = (vr && *vr) ? fs::path(vr) : fs::path("game/disc");
    fs::path src = root / "PS3_GAME" / "USRDIR" / "packed" / "game" / "global_cached.psarc";
    if (!fs::is_regular_file(src, ec)) src = root / "USRDIR" / "packed" / "game" / "global_cached.psarc";
    if (!fs::is_regular_file(src, ec)) fail("original global_cached.psarc not found under " + root.string());
    const fs::path tail = fs::path("packed") / "game" / "global_cached.psarc";
    const fs::path first = mods / "PS3_GAME" / "USRDIR" / tail;
    const fs::path second = mods / "game" / "BCUS98127" / "USRDIR" / tail;
    const fs::path stamp = mods / "global_cached.menu.stamp";

    Psarc s;
    s.open(src);
    const std::vector<std::string> names = manifest(s);
    auto entry = [&](const char* t) { return entry_of(names, t); };
    const uint32_t ti = entry(kTable);
    const Bytes list = table_0100(s.extract(ti));
    *v0100 = !list.empty();
    const Lists lists = levels(mods, *v0100);
    if (!menu && list.empty()) return;
    std::string fp = fingerprint(s) + (list.empty() ? "" : menu ? " list=0100" : " list=0100 menu=0");
    if (!lists.empty()) {
        uint64_t h = 1469598103934665603ull;
        for (const auto& l : lists) h = fnv(h, l.second.data(), l.second.size());
        char b[32];
        snprintf(b, sizeof b, " levels=%016llx", (unsigned long long)h);
        fp += b;
    }
    const bool had_stamp = fs::is_regular_file(stamp, ec);
    if (had_stamp && fs::is_regular_file(first, ec) && fs::is_regular_file(second, ec)) {
        const uint64_t n1 = fs::file_size(first, ec), n2 = fs::file_size(second, ec);
        const std::string want = fp + " out=" + std::to_string((unsigned long long)n1) + "\n";
        if (n1 == n2 && read_text(stamp) == want) {
            fprintf(stderr, "[menu] up to date\n");
            return;
        }
    }
    const auto t0 = std::chrono::steady_clock::now();
    const fs::path t1 = first.string() + ".tmp", t2 = second.string() + ".tmp";
    try {
        if (had_stamp) fs::remove(stamp, ec);
        fs::create_directories(first.parent_path(), ec);
        fs::create_directories(second.parent_path(), ec);
        std::vector<Planned> planned;
        if (menu) for (const char* t : kTargets) { const uint32_t i = entry(t); planned.push_back(plan(i, patch_dat(s.extract(i)), s.bs, s.w)); }
        if (!list.empty()) planned.push_back(plan(ti, list, s.bs, s.w));
        for (const auto& l : lists) planned.push_back(plan(entry(l.first.c_str()), l.second, s.bs, s.w));
        write_file(t1, s, planned);
        fs::copy_file(t1, t2, fs::copy_options::overwrite_existing, ec);
        if (ec) fail("cannot copy to " + t2.string());
        const uint64_t outsz = fs::file_size(t1, ec);
        fs::remove(first, ec); fs::remove(second, ec);
        fs::rename(t1, first, ec);
        if (ec) fail("cannot rename into " + first.string());
        fs::rename(t2, second, ec);
        if (ec) fail("cannot rename into " + second.string());
        std::ofstream st(stamp, std::ios::binary | std::ios::trunc);
        st << fp << " out=" << (unsigned long long)outsz << "\n";
        st.close();
        if (!st) fail("cannot write the stamp");
        const long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        fprintf(stderr, "[menu] patched archive built in %ld ms\n", ms);
    } catch (...) {
        fs::remove(t1, ec); fs::remove(t2, ec);
        if (had_stamp) { fs::remove(first, ec); fs::remove(second, ec); fs::remove(stamp, ec); }   /* stale copies of ours must not stay */
        throw;
    }
}

}  // namespace

extern "C" void tod_menu_archive_ensure(const char* mods_dir)
{
    const char* on = getenv("TOD_MENU");
    bool menu = !(on && !strcmp(on, "0"));
    if (!mods_dir || !*mods_dir) return;
    if (menu && !TOD_HAVE_MENU_SCRIPT) { fprintf(stderr, "[menu] skipped: built without menu_opt_handler.inc\n"); menu = false; }
    for (;;) {
        bool v0100 = false;
        std::string why;
        try {
            run(fs::path(mods_dir), menu, &v0100);
            if (v0100) fprintf(stderr, "[menu] USA disc 01.00: file lists converted for the 02.00 program\n");
            return;
        } catch (const Fail& f) { why = f.why; } catch (const std::exception& e) { why = e.what(); }
        fprintf(stderr, "[menu] skipped: %s\n", why.c_str());
        if (!v0100 || !menu) return;
        menu = false;                                   /* 01.00 cannot do without its list: once more without the Options rows */
    }
}

/* alert10: read one file of the user's own global_cached.psarc (e.g. "/built/fonts/test/font1/font.dat"), nothing is copied
 * anywhere. *data is malloc'ed (free it). Returns 1 on success, 0 when the archive or the entry is not there. */
extern "C" int tod_game_archive_read(const char* entry, unsigned char** data, size_t* size)
{
    *data = NULL; *size = 0;
    try {
        std::error_code ec;
        const char* vr = getenv("PS3_VFS_ROOT");
        const fs::path root = (vr && *vr) ? fs::path(vr) : fs::path("game/disc");
        fs::path src = root / "PS3_GAME" / "USRDIR" / "packed" / "game" / "global_cached.psarc";
        if (!fs::is_regular_file(src, ec)) src = root / "USRDIR" / "packed" / "game" / "global_cached.psarc";
        if (!fs::is_regular_file(src, ec)) return 0;
        Psarc s;
        s.open(src);
        const Bytes man = s.extract(0);
        std::string cur; uint32_t line = 0;
        for (size_t i = 0; i <= man.size(); i++) {
            if (i == man.size() || man[i] == '\n') {
                while (!cur.empty() && (cur.back() == '\r' || cur.back() == '\0' || cur.back() == ' ')) cur.pop_back();
                if (cur == entry) {
                    const Bytes b = s.extract(line + 1);
                    *data = (unsigned char*)malloc(b.size() ? b.size() : 1);
                    if (!*data) return 0;
                    if (!b.empty()) memcpy(*data, b.data(), b.size());
                    *size = b.size();
                    return 1;
                }
                cur.clear(); line++;
            } else cur += (char)man[i];
        }
    } catch (...) {}
    return 0;
}
