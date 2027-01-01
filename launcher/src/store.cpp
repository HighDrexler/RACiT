#include "store.h"
#include "elf_patch.h"
#include "iso.h"
#include "platform.h"
#include "program_magic.h"
#include "release_asset.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX   // windows.h min/max macros break std::min/std::max with MSVC
#endif
#include <windows.h>
#else
#include <unistd.h>
extern char** environ;
#endif
#if defined(_MSC_VER) && !defined(__clang__) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>   // MSVC: __cpuid, __cpuidex, _xgetbv (it has no cpuid.h)
#define RACIT_CPUID_MSVC 1
#elif defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
#include <cpuid.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <thread>
#include <unordered_set>
#ifdef __APPLE__
#include <copyfile.h>
#endif

// ---- settings files ------------------------------------------------------------
// The discs this launcher knows. The lifted code is made from one disc's program,
// so a build folder holds one game program per disc, each in a standard and an
// older-processor (compat) version:
//   RaCACiT.exe, RaCACiT_compat.exe                       USA      BCUS98124
//   RaCACiT_BCES00511.exe, RaCACiT_BCES00511_compat.exe   Europe   BCES00511
// Into the Nexus (USA BCUS99245): RaCNexus.exe, RaCNexus_compat.exe (Windows).
#ifdef __APPLE__
const GameProfile kRacitProfile = { "racit", "A Crack in Time", "Ratchet & Clank Future: A Crack in Time", "RATCHET & CLANK FUTURE", L"",
    { { "BCUS98124", "USA", RACIT_GAME_EXE, L"RaCACiT_compat.exe", "406bded328d9dbdfa9684ed392554ca34c76f4ed95aa21685f622d3ab2b04592" },
      { "BCES00511", "Europe", L"RaCACiT_BCES00511.exe", L"RaCACiT_BCES00511_compat.exe", "6debdca0f181f35d98ebe23faabe2531b697c558b4e3384b06630173400674c1" } }, true, { "BCUS98124", "BCES00511" }, "1.3" };
const GameProfile kNexusProfile = { "nexus", "Into the Nexus", "Ratchet & Clank: Into the Nexus", "RATCHET & CLANK", L"nexus",
    { { "BCUS99245", "USA", L"RaCNexus", nullptr, "ca1a1a293d211095fc834eaaa10cd5fa9248b0e0328919fdeadeed1675c52c3f" } }, false, { "BCUS99245", "NPUA80908" }, "0.3" };
#else
const GameProfile kRacitProfile = { "racit", "A Crack in Time", "Ratchet & Clank Future: A Crack in Time", "RATCHET & CLANK FUTURE", L"",
    { { "BCUS98124", "USA", L"RaCACiT.exe", L"RaCACiT_compat.exe", "406bded328d9dbdfa9684ed392554ca34c76f4ed95aa21685f622d3ab2b04592" },
      { "BCES00511", "Europe", L"RaCACiT_BCES00511.exe", L"RaCACiT_BCES00511_compat.exe", "6debdca0f181f35d98ebe23faabe2531b697c558b4e3384b06630173400674c1" } }, true, { "BCUS98124", "BCES00511" }, "1.7" };
const GameProfile kNexusProfile = { "nexus", "Into the Nexus", "Ratchet & Clank: Into the Nexus", "RATCHET & CLANK", L"nexus",
    { { "BCUS99245", "USA", L"RaCNexus.exe", L"RaCNexus_compat.exe", "ca1a1a293d211095fc834eaaa10cd5fa9248b0e0328919fdeadeed1675c52c3f" } }, false, { "BCUS99245", "NPUA80908" }, "0.7" };
#endif
// Tools of Destruction (USA BCUS98127): tod.exe, Tools of Destruction Recompiled (TeRo17,
// github.com/Re-TeRo17/ratchet-tod-recomp) by way of HighDrexler's fork, retargeted to the USA
// disc in ../rac-tod. Windows only; tod_compat.exe is the version for processors without AVX2.
const GameProfile kTodProfile = { "tod", "Tools of Destruction", "Ratchet & Clank Future: Tools of Destruction", "RATCHET & CLANK FUTURE", L"tod",
    { { "BCUS98127", "USA", L"tod.exe", L"tod_compat.exe", "0ee9a8414c8fc182bc19fa2a523e6d050d0be76138b3733ae515798d77d2468c", "02.00" } }, false, { "BCUS98127" }, "0.7" };
// Quest for Booty: RACiT's own port (../rac-qfb; it uses code from ../rac-tod). A static recompile is tied to one
// EBOOT, so each release has a program of its own, named by its title id (rac-qfb src/qfb_release.h). The USA
// release first, the main one as for the other games: in America the game came out on the PlayStation Store only
// (NPUA80145 1.00, a folder with PARAM.SFO and USRDIR, no PS3_GAME: game_dir_of). Then the European disc
// (BCES00301 1.01), still supported. Windows only.
const GameProfile kQfbProfile = { "qfb", "Quest for Booty", "Ratchet & Clank Future: Quest for Booty", "RATCHET & CLANK FUTURE", L"qfb",
    { { "NPUA80145", "USA", L"qfb_NPUA80145.exe", L"qfb_NPUA80145_compat.exe", "046f83ed462a6e9fb65cc5a40be10f57a596870b36ad63fab87c7b718fde7bde" },
      { "BCES00301", "Europe", L"qfb_BCES00301.exe", L"qfb_BCES00301_compat.exe", "4d35a01d5154d2ca301b813bf293965f96e44e0f964a67a0496b0256c1bf04f1" } },
    false, { "NPUA80145", "BCES00301" }, "0.7" };
const GameProfile* g_prof = &kRacitProfile;

std::string GameProfile::disc_list() const
{
    std::string s;
    for (size_t i = 0; i < discs.size(); i++) s += (i ? (i + 1 == discs.size() ? " or " : ", ") : "") + std::string(discs[i].id);
    return s;
}
std::string GameProfile::disc_version() const { return discs.front().version ? discs.front().version : "1.00"; }
static const GameDisc* disc_of(const std::string& id)
{
    for (auto& d : g_prof->discs) if (id == d.id) return &d;
    return nullptr;
}
static bool supported_title(const std::string& id) { return disc_of(id) != nullptr; }

// ---- which program EBOOT.elf is ----------------------------------------------------
// A build runs only the program it was lifted from: its code has that program's data
// addresses built in. Another program in the disc's place (update 1.20's EBOOT.elf, another
// region's, another version's) puts its data elsewhere, and the game starts to a black
// window (a player's log, 2026-12-12: update 1.20's EBOOT.elf, entry 0x00CA6B98, run by the
// USA disc's build). So the program's layout is checked, not its hash: a patched copy of
// the right program keeps its layout and still plays.
struct ElfLayout {
    uint32_t entry = 0, tls = 0, loads = 0;   // entry OPD, PT_TLS address, how many PT_LOADs
    uint32_t load[6][2] = {};                 // the PT_LOADs with memory: address, size
};
static const struct { const char* sha256; ElfLayout l; } kElfLayouts[] = {
    // A Crack in Time, USA BCUS98124 1.00
    { "406bded328d9dbdfa9684ed392554ca34c76f4ed95aa21685f622d3ab2b04592",
      { 0x00CA6C90, 0x00D33458, 2, { { 0x00010000, 0x00C0AAE0 }, { 0x00C20000, 0x00519FB0 } } } },
    // A Crack in Time, Europe BCES00511 1.00
    { "6debdca0f181f35d98ebe23faabe2531b697c558b4e3384b06630173400674c1",
      { 0x00CA6D48, 0x00D33518, 2, { { 0x00010000, 0x00C0B2E0 }, { 0x00C20000, 0x0051A0B0 } } } },
    // Into the Nexus, USA BCUS99245
    { "ca1a1a293d211095fc834eaaa10cd5fa9248b0e0328919fdeadeed1675c52c3f",
      { 0x00D7BF98, 0x00D8B3D0, 3, { { 0x00010000, 0x00D30BE8 }, { 0x00D50000, 0x004383A8 }, { 0x10000000, 0x0004C800 } } } },
    // Tools of Destruction, USA BCUS98127
    { "0ee9a8414c8fc182bc19fa2a523e6d050d0be76138b3733ae515798d77d2468c",
      { 0x00859418, 0x008AD4E0, 4, { { 0x00010000, 0x0082C648 }, { 0x00840000, 0x0006D4E8 }, { 0x10000000, 0x00056B80 },
                                     { 0x10060000, 0x0082C570 } } } },
    // Quest for Booty, USA NPUA80145 1.00 (the PlayStation Store release; there was no USA disc)
    { "046f83ed462a6e9fb65cc5a40be10f57a596870b36ad63fab87c7b718fde7bde",
      { 0x00805AB8, 0x00857EFC, 2, { { 0x00010000, 0x007D05C8 }, { 0x007F0000, 0x007D3BD0 } } } },
    // Quest for Booty, Europe BCES00301 1.01
    { "4d35a01d5154d2ca301b813bf293965f96e44e0f964a67a0496b0256c1bf04f1",
      { 0x00805AB8, 0x00857F04, 2, { { 0x00010000, 0x007D06C8 }, { 0x007F0000, 0x007D3BD0 } } } },
};
static const char* kElf120 = "dd304912f85cb9afc344f4a0d4e071d05a08b2af8de216d458b26060417549ad";   // update 1.20 (USA)

// A big-endian 64-bit PS3 ELF's entry, TLS and loaded segments, from its first 4 KB.
static bool read_elf_layout(const fs::path& p, ElfLayout* l)
{
    const std::string h = read_text(p, 4096);
    if (h.size() < 0x40 || h.compare(0, 4, "\x7F" "ELF") != 0 || h[4] != 2 || h[5] != 2) return false;
    auto u16 = [&](size_t o) { return (uint32_t)(unsigned char)h[o] << 8 | (unsigned char)h[o + 1]; };
    auto u32 = [&](size_t o) { return u16(o) << 16 | u16(o + 2); };
    auto a64 = [&](size_t o) { return u32(o) ? 0xFFFFFFFFu : u32(o + 4); };   // PS3 addresses fit in 32 bits
    *l = ElfLayout();
    l->entry = a64(0x18);
    const size_t phoff = a64(0x20), phent = u16(0x36), phnum = u16(0x38);
    if (phent < 56 || phoff > h.size() || phnum * phent > h.size() - phoff) return false;
    for (size_t i = 0; i < phnum; i++) {
        const size_t o = phoff + i * phent;
        const uint32_t type = u32(o), vaddr = a64(o + 0x10), memsz = a64(o + 0x28);
        if (type == 7) l->tls = vaddr;   // PT_TLS
        else if (type == 1 && memsz) {   // PT_LOAD
            if (l->loads == 6) return false;
            l->load[l->loads][0] = vaddr; l->load[l->loads][1] = memsz; l->loads++;
        }
    }
    return true;
}
static bool same_layout(const ElfLayout& a, const ElfLayout& b)
{
    if (a.entry != b.entry || a.tls != b.tls || a.loads != b.loads) return false;
    for (uint32_t i = 0; i < a.loads; i++)
        if (a.load[i][0] != b.load[i][0] || a.load[i][1] != b.load[i][1]) return false;
    return true;
}
// Another release's program that a build plays by way of its own: a patch in the build's folder turns the player's
// EBOOT.elf into the one the build is made from (elf_patch.h, Store::playable_elf). Without the patch the message
// names the program and does not send the player to unlock EBOOT.BIN again (public issue 218).
static const struct {
    const char* title_id; const char* name; const char* fix;
    const char* sha256;      // the only file the patch is for
    const wchar_t* patch;    // in builds\vNN (scripts/make_elf_patch.py)
    const wchar_t* made;     // what it makes, in data\cache
    ElfLayout l;
} kOtherPrograms[] = {
    // Tools of Destruction, the first USA disc: PARAM.SFO VERSION 01.00 (APP_VER is 01.00 on both discs). 0x280 bytes
    // less code and 8 bytes less data than 02.00: 39 functions differ, and the addresses after them.
    { "BCUS98127", "version 01.00 of the USA disc (BCUS98127)",
      "Your EBOOT.elf is the right one for your disc, but the first USA disc has a different program, which this build "
      "does not play yet. It plays version 02.00, the Greatest Hits disc. Unlocking EBOOT.BIN again gives the same file.",
      "b04e0fb3f50311461316b1609bcf08ae889551a94d4262922fe1b57f3386a23b", L"EBOOT_0100.patch", L"EBOOT_0200.elf",
      { 0x00859418, 0x008AD4D8, 4, { { 0x00010000, 0x0082C3C8 }, { 0x00840000, 0x0006D4E0 }, { 0x10000000, 0x00056B80 },
                            { 0x10060000, 0x0082C570 } } } },
};
static int other_program(const GameProfile& prof, const ElfLayout& have)   // its place in kOtherPrograms, or -1
{
    for (int i = 0; i < (int)(sizeof kOtherPrograms / sizeof *kOtherPrograms); i++)
        for (auto& d : prof.discs) if (!strcmp(d.id, kOtherPrograms[i].title_id) && same_layout(have, kOtherPrograms[i].l)) return i;
    return -1;
}
static const ElfLayout* layout_of(const GameDisc& d)
{
    for (auto& k : kElfLayouts) if (!strcmp(k.sha256, d.elf_sha256)) return &k.l;
    return nullptr;
}
// Can a build of `prof` play the program at p in the disc slot of a `title_id` game folder?
// No layout of its own to check against, or an ELF whose layout this does not read: yes, as
// before. When not, what the program is instead ("EBOOT.elf is update 1.20's, not the disc's").
// *other: its place in kOtherPrograms when it is exactly that file, which the patch is for.
static std::string elf_mismatch_uncached(const GameProfile& prof, const fs::path& p, const std::string& title_id, int* other)
{
    *other = -1;
    ElfLayout have;
    if (!read_elf_layout(p, &have)) return {};
    const GameDisc* own = nullptr;
    for (auto& d : prof.discs) if (title_id == d.id) own = &d;
    for (auto& d : prof.discs) {
        if (own && &d != own) continue;
        const ElfLayout* want = layout_of(d);
        if (!want || same_layout(have, *want)) return {};
    }
    const std::string sum = sha256_file(p);
    const int o = other_program(prof, have);
    if (o >= 0 && sum == kOtherPrograms[o].sha256) *other = o;
    if (o >= 0) return "EBOOT.elf is " + std::string(*other < 0 ? "a changed copy of " : "") + kOtherPrograms[o].name + ". This build plays version " + prof.disc_version();
    if (sum == kElf120) return "EBOOT.elf is update 1.20's, not the disc's";
    for (auto& d : prof.discs) {
        const ElfLayout* l = layout_of(d);
        if (&d != own && (sum == d.elf_sha256 || (l && same_layout(have, *l))))
            return "EBOOT.elf is the " + std::string(d.region) + (strncmp(d.id, "NP", 2) ? " disc's (" : " PlayStation Store release's (") +
                   d.id + "), not " + title_id + "'s";
    }
    // Quest for Booty: the USA release (1.00) was never a disc, and the European disc is 1.01.
    if (has_store_release(prof)) return "EBOOT.elf is another version's, not the one this build plays (" + (own ? std::string(own->id) : prof.disc_list()) + ")";
    return "EBOOT.elf is another version's, not the disc's version " + prof.disc_version() + " (" + (own ? std::string(own->id) : prof.disc_list()) + ")";
}
// The same, worked out once per file: the home screen asks each time it is drawn.
static std::string elf_mismatch(const GameProfile& prof, const fs::path& p, const std::string& title_id, int* other)
{
    std::error_code ec;
    const uintmax_t size = fs::file_size(p, ec);
    const fs::file_time_type time = fs::last_write_time(p, ec);
    struct Seen { const GameProfile* prof = nullptr; fs::path path; std::string title; uintmax_t size = 0; fs::file_time_type time{}; std::string why; int other = -1; };
    static std::mutex mu;
    static std::vector<Seen> seen;
    {
        std::lock_guard<std::mutex> lk(mu);
        for (auto& s : seen) if (s.prof == &prof && s.path == p && s.title == title_id && s.size == size && s.time == time) { *other = s.other; return s.why; }
    }
    const std::string why = elf_mismatch_uncached(prof, p, title_id, other);
    std::lock_guard<std::mutex> lk(mu);
    for (auto& s : seen) if (s.prof == &prof) { s = Seen{ &prof, p, title_id, size, time, why, *other }; return why; }
    seen.push_back(Seen{ &prof, p, title_id, size, time, why, *other });
    return why;
}
static const char* kElfFix = "Play needs the disc's own program. In RPCS3 (Utilities > Decrypt PS3 Binaries), unlock the "
                             "EBOOT.BIN in the game's PS3_GAME/USRDIR (Set up > Show EBOOT.BIN), not an update's from RPCS3's "
                             "dev_hdd0/game folder, then add the EBOOT.elf it makes in Set up, step 2.";
// Quest for Booty: in America it came out on the PlayStation Store only, so its program is in RPCS3's dev_hdd0/game.
static const char* kElfFixStore = "Play needs the game's own program. In RPCS3 (Utilities > Decrypt PS3 Binaries), unlock the "
                                  "EBOOT.BIN in the game's USRDIR (Set up > Show EBOOT.BIN) -- USA: the PlayStation Store game's "
                                  "folder (RPCS3: dev_hdd0/game/NPUA80145); Europe: the disc's PS3_GAME/USRDIR -- then add the "
                                  "EBOOT.elf it makes in Set up, step 2.";
static bool is_save_folder_of(const GameProfile& game, const std::string& n)
{
    for (const char* id : game.save_ids) if (n.rfind(id, 0) == 0) return true;
    return false;
}
static bool is_save_folder(const std::string& n) { return is_save_folder_of(*g_prof, n); }
// The disc's program; an unknown id gets the first disc's. compat with no older-processor
// version: a name that does not exist, so Play says so.
static const wchar_t* game_program(const std::string& id, bool compat = false)
{
    const GameDisc* d = disc_of(id);
    if (!d) d = &g_prof->discs.front();
    return compat ? (d->compat_exe ? d->compat_exe : L"(no older-processor version)") : d->exe;
}
static bool has_program_of(const GameProfile& game, const fs::path& dir)
{
    std::error_code ec;
    for (auto& d : game.discs) if (fs::exists(dir / d.exe, ec)) return true;
    return false;
}
static bool has_game_program(const fs::path& dir) { return has_program_of(*g_prof, dir); }

static bool line_key(const std::string& line, std::string* key, std::string* val, bool* commented)
{
    std::string l = trim(line);
    *commented = false;
    if (!l.empty() && l[0] == '#') { *commented = true; l = l.substr(1); }
    const size_t eq = l.find('=');
    if (eq == std::string::npos || eq == 0) return false;
    const std::string k = trim(l.substr(0, eq));
    for (char c : k) if (!(isalnum((unsigned char)c) || c == '_')) return false;
    *key = k;
    std::string v = trim(l.substr(eq + 1));
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
    *val = v;
    return true;
}

static bool same_key(const std::string& a, const std::string& b) { return lower(a) == lower(b); }

bool SettingsFile::load()
{
    lines.clear();
    std::error_code ec;
    if (!fs::exists(path, ec)) return false;
    const std::string t = read_text(path);
    size_t i = 0;
    while (i < t.size()) {
        size_t j = t.find('\n', i);
        if (j == std::string::npos) j = t.size();
        std::string l = t.substr(i, j - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        lines.push_back(l);
        i = j + 1;
    }
    return true;
}

bool SettingsFile::save() const
{
    std::string t;
    for (const auto& l : lines) { t += l; t += "\r\n"; }
    return write_text_atomic(path, t);
}

std::string SettingsFile::get(const std::string& key, const std::string& def) const
{
    std::string r = def, k, v; bool c;
    for (const auto& l : lines) if (line_key(l, &k, &v, &c) && !c && same_key(k, key)) r = v;   // the last one wins, as in the game
    return r;
}

bool SettingsFile::has(const std::string& key) const
{
    std::string k, v; bool c;
    for (const auto& l : lines) if (line_key(l, &k, &v, &c) && !c && same_key(k, key)) return true;
    return false;
}

void SettingsFile::put(const std::string& key, const std::string& value)
{
    std::string k, v; bool c; bool done = false;
    for (auto& l : lines) if (line_key(l, &k, &v, &c) && !c && same_key(k, key)) { l = key + "=" + value; done = true; }
    if (done) return;
    for (auto& l : lines) if (line_key(l, &k, &v, &c) && c && same_key(k, key) && trim(l).rfind("#" + k, 0) == 0) { l = key + "=" + value; return; }
    static const char* head = "# --- Set from the launcher ---";
    if (std::find(lines.begin(), lines.end(), head) == lines.end()) {
        if (!lines.empty() && !trim(lines.back()).empty()) lines.push_back("");
        lines.push_back(head);
    }
    lines.push_back(key + "=" + value);
}

void SettingsFile::remove(const std::string& key)
{
    std::string k, v; bool c;
    for (auto& l : lines) if (line_key(l, &k, &v, &c) && !c && same_key(k, key)) l = "#" + l;
}

// ---- store -----------------------------------------------------------------------
static const char* kSettingsTemplateRest =
    "# NAME=value lines, the same names as a release's settings.txt. The launcher's\r\n"
    "# Settings screen and the in-game menu (F1) both edit this file; lines you add\r\n"
    "# by hand are kept.\r\n"
    "#\r\n"
    "# GAME = the folder that contains your disc dump's PS3_GAME folder (set by Import).\r\n"
    "# A relative GAME path starts in the launcher folder.\r\n"
    "# --- Cutscenes ---\r\n"
    "RACACIT_START_SKIPS_MOVIES=1\r\n"
    "RACACIT_ALL_CUTSCENES_SKIPPABLE=1\r\n";

static const char* kIniTemplate =
    "# RACiT Launcher options (NAME=value)\r\n"
    "# Look for a new release on GitHub when the launcher opens (at most every 6 hours): 1 = yes\r\n"
    "check_updates=1\r\n"
    "# The launcher window while the game runs: minimize, hide or stay\r\n"
    "while_playing=minimize\r\n"
    "# Back up the saves each time Play is pressed: 1 = yes\r\n"
    "backup_on_play=1\r\n"
    "# How many save backups and old logs to keep\r\n"
    "keep_backups=8\r\n"
    "keep_logs=10\r\n"
    "# With update 1.20 added: which version Play runs, 1.20 or 1.00\r\n"
    "play_version=1.20\r\n";

// launcher\mods\dualsense_plus\mod.json, for a game folder that has no copy (Store::Store).
static const char kDsPlusModJson[] =
    "{\r\n"
    "  \"id\": \"dualsense_plus\",\r\n"
    "  \"name\": \"DualSense Plus\",\r\n"
    "  \"version\": \"1.0\",\r\n"
    "  \"author\": \"RACiT\",\r\n"
    "  \"description\": \"PS5 DualSense extras: game sounds on the controller speaker, haptic feedback, adaptive triggers, the light bar, motion, and Fire on R2 (Rift Apart layout) with prompts to match. Off: every controller, a DualSense too, plays as a plain pad with the game's own layout and prompts. Your choices in Settings > Controls are kept while it is off.\",\r\n"
    "  \"settings\": { \"RACACIT_DUALSENSE_PLUS\": \"1\" }\r\n"
    "}\r\n";

// tod\mods\dualsense_plus\mod.json: the same mod for Tools of Destruction, whose port has no speaker sounds
// (rac-tod ps3recomp libs/input/cellPad.c + ds_haptics.c, src/input/tod_dualsense.cpp read RACACIT_DUALSENSE_PLUS).
static const char kDsPlusModJsonTod[] =
    "{\r\n"
    "  \"id\": \"dualsense_plus\",\r\n"
    "  \"name\": \"DualSense Plus\",\r\n"
    "  \"version\": \"1.0\",\r\n"
    "  \"author\": \"RACiT\",\r\n"
    "  \"description\": \"PS5 DualSense extras: adaptive triggers that feel like each weapon, haptic feedback (USB), the light bar, motion, and Fire on R2 with prompts to match. Off: every controller, a DualSense too, plays as a plain pad with the game's own layout and prompts. Your choices in Settings > Controller are kept while it is off.\",\r\n"
    "  \"settings\": { \"RACACIT_DUALSENSE_PLUS\": \"1\" }\r\n"
    "}\r\n";

// launcher\mods\photo_mode\mod.json, for a game folder that has no copy (Store::Store).
static const char kPhotoModeModJson[] =
    "{\r\n"
    "  \"id\": \"photo_mode\",\r\n"
    "  \"name\": \"Photo Mode\",\r\n"
    "  \"version\": \"1.0\",\r\n"
    "  \"author\": \"RACiT\",\r\n"
    "  \"description\": \"A photo mode like the ones in Rift Apart and Spider-Man: pause the world, fly a free camera, change the lens (field of view, roll, focus blur, exposure, vignette, grain), pick a filter, crop to a frame with a border and stamp, hide Ratchet, and save the picture as a PNG in the photos folder. Open it in play with F2, Select + R3 on a controller, or Photo mode in the F1 settings menu.\",\r\n"
    "  \"settings\": { \"RACACIT_PHOTO_MODE\": \"1\" }\r\n"
    "}\r\n";

// tod\mods\photo_mode\mod.json: the same mod for Tools of Destruction (rac-tod src/ui/tod_photo.cpp and
// src/stubs/photo_cam.cpp read RACACIT_PHOTO_MODE; the F1 page's System tab has the Photo mode button).
static const char kPhotoModeModJsonTod[] =
    "{\r\n"
    "  \"id\": \"photo_mode\",\r\n"
    "  \"name\": \"Photo Mode\",\r\n"
    "  \"version\": \"1.0\",\r\n"
    "  \"author\": \"RACiT\",\r\n"
    "  \"description\": \"A photo mode like the ones in Rift Apart and Spider-Man: pause the world, fly a free camera, change the lens (field of view, roll, focus blur, exposure, vignette, grain), pick a filter, crop to a frame with a border and stamp, hide Ratchet, and save the picture as a PNG in the photos folder. Open it in play with F2, Select + R3 on a controller, or Photo mode on the System tab of the F1 settings page.\",\r\n"
    "  \"settings\": { \"RACACIT_PHOTO_MODE\": \"1\" }\r\n"
    "}\r\n";

Store::Store(fs::path r, const GameProfile* p) : root(std::move(r)), prof(p)
{
    std::error_code ec;
    for (const fs::path& d : { data(), cache(), logs(), builds_dir(), mods_dir(), backups(), assets() }) fs::create_directories(d, ec);
    settings.path = data() / L"settings.txt";
    // One launcher.ini for every game: the launcher's own options.
    ini.path = (prof->folder[0] ? root.parent_path() : root) / L"launcher.ini";
    if (!settings.load()) {
        // Tools of Destruction's own settings are its tod.ini (beside this file; F1 in the game): this file only
        // records where the game is. A Crack in Time's cutscene keys would mean nothing to it.
        if (prof == &kTodProfile)
            write_text_atomic(settings.path, std::string("# ") + prof->full_name + " (PC recompilation) -- the launcher's record\r\n"
                              "# GAME = the folder that contains your disc dump's PS3_GAME folder (set by Import).\r\n"
                              "# A relative GAME path starts in the launcher folder.\r\n"
                              "# The game's own settings are in tod.ini, beside this file (F1 in the game edits it).\r\n");
        // Quest for Booty reads this file itself (QFB_INI, Store::launch_qfb) and its Settings menu (F1) writes it.
        else if (prof == &kQfbProfile)
            write_text_atomic(settings.path, std::string("# ") + prof->full_name + " (PC recompilation) -- game settings\r\n"
                              "# NAME=value lines. The launcher's Settings screen and the in-game menu (F1) both edit\r\n"
                              "# this file; lines you add by hand are kept.\r\n"
                              "#\r\n"
                              "# GAME = the folder that contains your disc dump's PS3_GAME folder (set by Import).\r\n"
                              "# A relative GAME path starts in the launcher folder.\r\n");
        else
            write_text_atomic(settings.path, std::string("# ") + prof->full_name + " (PC recompilation) -- game settings\r\n" + kSettingsTemplateRest);
        settings.load();
    }
    if (!ini.load()) { write_text_atomic(ini.path, kIniTemplate); ini.load(); }
    // Into the Nexus's copy of the stock DualSense Plus mod (A Crack in Time's comes in the zip's
    // mods\): the 1.2 zip had none in nexus\mods, and an update installs builds, not mods, so a
    // player could not get it at all. Once per install (a marker in data\, not launcher.ini: the
    // other game's Store saves its own copy of that later), so removing the mod keeps it removed.
    // Tools of Destruction gets its own copy too (2026-12-11, test build 2), with its own description.
    if (prof->folder && *prof->folder && !fs::exists(data() / L"ds_plus_seeded.txt", ec)) {
        const fs::path d = mods_dir() / L"dualsense_plus";
        if (!fs::exists(d / L"mod.json", ec)) {
            fs::create_directories(d, ec);
            write_text_atomic(d / L"mod.json", prof == &kTodProfile ? kDsPlusModJsonTod : kDsPlusModJson);
        }
        write_text_atomic(data() / L"ds_plus_seeded.txt",
                          "The launcher added mods\\dualsense_plus here once (Store::Store).\r\n");
    }
    // The Photo mode mod (2026-12-08), both games: an update installs A Crack in Time's mods\ from
    // the zip but never Into the Nexus's, and an install made before it has neither. Off until the
    // player turns it on in Mods (RACACIT_MODS_ENABLED); once per install, as above.
    // Tools of Destruction too since its test build 3 (2026-12-11), with its own description.
    if (!fs::exists(data() / L"photo_mode_seeded.txt", ec)) {
        const fs::path d = mods_dir() / L"photo_mode";
        if (!fs::exists(d / L"mod.json", ec)) {
            fs::create_directories(d, ec);
            write_text_atomic(d / L"mod.json", prof == &kTodProfile ? kPhotoModeModJsonTod : kPhotoModeModJson);
        }
        write_text_atomic(data() / L"photo_mode_seeded.txt",
                          "The launcher added mods\\photo_mode here once (Store::Store).\r\n");
    }
}

void Store::reload() { settings.load(); ini.load(); }

static uint32_t le32(const unsigned char* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char* p) { return (uint16_t)(p[0] | p[1] << 8); }

static std::map<std::string, std::string> parse_sfo(const std::string& d)
{
    std::map<std::string, std::string> out;
    const auto* u = (const unsigned char*)d.data();
    if (d.size() < 20 || memcmp(u, "\0PSF", 4)) return out;
    const uint32_t keys = le32(u + 8), vals = le32(u + 12), n = le32(u + 16);
    for (uint32_t i = 0; i < n && 20 + i * 16 + 16 <= d.size(); i++) {
        const unsigned char* e = u + 20 + i * 16;
        const uint32_t ko = keys + le16(e), fmt = le16(e + 2), len = le32(e + 4), vo = vals + le32(e + 12);
        if (ko >= d.size() || vo + len > d.size()) continue;
        std::string k(d.c_str() + ko);
        if (fmt == 0x0204 || fmt == 0x0004) {
            std::string v(d.data() + vo, len);
            while (!v.empty() && v.back() == '\0') v.pop_back();
            out[k] = v;
        }
    }
    return out;
}
static std::map<std::string, std::string> read_sfo(const fs::path& p) { return parse_sfo(read_text(p, 1 << 20)); }

fs::path game_dir_of(const fs::path& root)
{
    std::error_code ec;
    if (!root.empty() && !fs::is_directory(root / L"PS3_GAME", ec) && fs::exists(root / L"PARAM.SFO", ec) && fs::is_directory(root / L"USRDIR", ec))
        return root;
    return root / L"PS3_GAME";
}
// A PlayStation Store game of this profile's (its folder: PARAM.SFO, USRDIR, no PS3_GAME). A disc's PS3_GAME looks the
// same from inside, so a folder named PS3_GAME is not one.
static bool is_store_game(const fs::path& d)
{
    std::error_code ec;
    if (lower(u8(d.filename())) == "ps3_game" || fs::is_directory(d / L"PS3_GAME", ec)) return false;
    if (!fs::exists(d / L"PARAM.SFO", ec) || !fs::is_directory(d / L"USRDIR", ec)) return false;
    return supported_title(read_sfo(d / L"PARAM.SFO")["TITLE_ID"]);
}
bool has_store_release(const GameProfile& p)
{
    for (auto& d : p.discs) if (!strncmp(d.id, "NP", 2)) return true;
    return false;
}

GameInfo Store::game() const
{
    GameInfo g;
    const std::string gs = settings.get("GAME");
    // Relative to the launcher folder: Into the Nexus's root is its nexus\ folder inside it.
    // (A 1.0.1 setting relative to nexus\ itself still works when only that folder has the game.)
    const fs::path launcher_dir = prof->folder && *prof->folder ? root.parent_path() : root;
    g.root = gs.empty() ? game_copy() : launcher_dir / upath(gs);
    if (!gs.empty() && launcher_dir != root && upath(gs).is_relative()) {
        // The launcher folder's candidate wins only if it holds this game; else nexus\<GAME> if that does.
        std::error_code e0;
        auto holds_this_game = [&](const fs::path& r) {
            if (!fs::is_directory(game_dir_of(r), e0)) return false;
            const std::string id = read_sfo(game_dir_of(r) / L"PARAM.SFO")["TITLE_ID"];
            return !id.empty() && supported_title(id);
        };
        if (!holds_this_game(g.root) && holds_this_game(root / upath(gs))) g.root = root / upath(gs);
    }
    std::error_code ec;
    g.dir = game_dir_of(g.root);
    if (!fs::is_directory(g.dir, ec)) {
        g.status = gs.empty() ? "Not imported yet" : "PS3_GAME not found in " + gs;
        return g;
    }
    auto sfo = read_sfo(g.dir / L"PARAM.SFO");
    g.title = sfo["TITLE"]; g.title_id = sfo["TITLE_ID"]; g.app_ver = sfo["APP_VER"];
    if (!g.title_id.empty() && !supported_title(g.title_id)) {
        g.status = "This is " + g.title_id + " (" + g.title + "), not " + g_prof->name + " (" + g_prof->disc_list() + ")";
        return g;
    }
    const fs::path eb = g.dir / L"USRDIR" / L"EBOOT.elf";
    const std::string head = read_text(eb, 4);
    // Update 1.20 with its own EBOOT.elf needs only the disc's data.
    if (head.compare(0, 4, "\x7F" "ELF") != 0 && !plays_update(g.title_id)) {
        g.need_decrypt = true;
        g.status = head.size() < 4 ? "No EBOOT.elf yet" : "EBOOT.elf is still encrypted";
        return g;
    }
    // Another version's program in the disc's place starts to a black window (elf_mismatch).
    // Update 1.20, when it plays, runs its own EBOOT.elf: the disc's is not used then.
    if (head.compare(0, 4, "\x7F" "ELF") == 0) {
        int other = -1;
        const std::string why = elf_mismatch(*prof, eb, g.title_id, &other);
        const bool patched = other >= 0 && fs::exists(build_for(false, g.title_id).dir / kOtherPrograms[other].patch, ec);   // playable_elf
        if (!why.empty() && !patched && !plays_update(g.title_id)) {
            g.need_decrypt = true;
            g.wrong_elf = true;
            g.status = why;
            g.fix = other >= 0 ? kOtherPrograms[other].fix : has_store_release(*prof) ? kElfFixStore : kElfFix;
            if (other < 0 && !sfo["VERSION"].empty()) g.status += ". Your copy's PARAM.SFO says version " + sfo["VERSION"];
            return g;
        }
    }
    g.ok = true;
    g.status = "Ready";
    return g;
}

fs::path Store::game_folder_from_pick(const fs::path& picked, std::string* why)
{
    std::error_code ec;
    auto has = [&](const fs::path& d) { return fs::is_directory(d / L"PS3_GAME", ec); };
    if (has(picked)) return picked;
    if (lower(u8(picked.filename())) == "ps3_game" && fs::is_directory(picked, ec)) return picked.parent_path();
    // A PlayStation Store game (game_dir_of): its folder is the game's root.
    if (is_store_game(picked)) return picked;
    // USRDIR itself (where EBOOT.BIN / EBOOT.elf are): PS3_GAME's parent, or a Store game's folder.
    if (lower(u8(picked.filename())) == "usrdir" && fs::exists(picked.parent_path() / L"PARAM.SFO", ec))
        return is_store_game(picked.parent_path()) ? picked.parent_path() : picked.parent_path().parent_path();
    if (fs::exists(picked / L"PARAM.SFO", ec) && fs::is_directory(picked / L"USRDIR", ec)) return picked.parent_path();
    // A dump often sits one or two folders further down ("Name (USA)\Name (USA)\PS3_GAME"); a Store game in
    // RPCS3's dev_hdd0/game (or dev_hdd0) one or two down too.
    for (auto& a : fs::directory_iterator(picked, ec)) {
        if (!a.is_directory(ec)) continue;
        if (has(a.path()) || is_store_game(a.path())) return a.path();
        for (auto& b : fs::directory_iterator(a.path(), ec))
            if (b.is_directory(ec) && (has(b.path()) || is_store_game(b.path()))) return b.path();
    }
    if (why) *why = "No PS3_GAME folder in " + u8(picked) + (has_store_release(*g_prof)
                    ? " (pick the folder that contains PS3_GAME, or a PlayStation Store game's folder with PARAM.SFO and USRDIR)."
                    : " (pick the folder that contains PS3_GAME).");
    return {};
}

std::string Store::use_game_in_place(const fs::path& picked)
{
    std::string why;
    const fs::path g = game_folder_from_pick(picked, &why);
    if (g.empty()) return why;
    settings.put("GAME", u8(g));
    if (!settings.save()) return "Could not write " + u8(settings.path);
    refresh_art();
    return {};
}

// Room for `need` bytes in the launcher's copy of the game (game_copy()), then the old copy out of the way.
static std::string make_room(Store* s, uint64_t need)
{
    std::error_code ec;
    fs::create_directories(s->game_copy(), ec);
#ifdef _WIN32
    ULARGE_INTEGER free_{};
    if (GetDiskFreeSpaceExW(s->game_copy().c_str(), &free_, nullptr, nullptr) && free_.QuadPart < need + (512ull << 20))
        return "Not enough space: the game needs " + format_size(need) + ", " + format_size(free_.QuadPart) + " free on this drive.";
#else
    const fs::space_info space = fs::space(s->game_copy(), ec);
    if (!ec && space.available < need + (512ull << 20))
        return "Not enough space: the game needs " + format_size(need) + ", " + format_size(space.available) + " free on this drive.";
    ec.clear();
#endif
    // An EBOOT.elf already in the launcher's copy is kept for the new one.
    const fs::path old_elf = s->game_copy() / L"PS3_GAME" / L"USRDIR" / L"EBOOT.elf";
    bool k = false;
    if (fs::exists(old_elf, ec) && !fs::exists(s->pending_elf(), ec) && Store::check_elf(old_elf, &k).empty())
        fs::rename(old_elf, s->pending_elf(), ec);
    delete_tree(s->game_copy() / L"PS3_GAME");
    return {};
}

std::string Store::import_iso(const fs::path& iso, Progress* p, std::string* summary)
{
    p->set_line("Reading " + u8(iso.filename()));
    IsoImage img;
    std::string r = img.open(iso);
    if (!r.empty()) return r;
    const IsoFile* sfo = img.find("PS3_GAME/PARAM.SFO");
    if (!sfo) return u8(iso.filename()) + " is not a PS3 game disc image (no PS3_GAME\\PARAM.SFO in it).";
    const std::string psf("\0PSF", 4);
    std::string d = img.read(*sfo);
    std::string how = "a decrypted image";
    if (d.compare(0, 4, psf) != 0) {
        if (!img.has_encrypted_regions()) return u8(iso.filename()) + ": its PARAM.SFO cannot be read (a damaged image?).";
        fs::path kf;
        const std::string key = find_dkey(iso, &kf);
        if (key.empty())
            return "This .iso is encrypted (a Redump dump). Its disc key unlocks it: put the .dkey file that comes with the "
                   "dump beside the .iso, named like it (" + u8(iso.stem()) + ".dkey), then import again.";
        if (!(r = img.set_key(key)).empty()) return u8(kf.filename()) + ": " + r;
        d = img.read(*sfo);
        if (d.compare(0, 4, psf) != 0) return u8(kf.filename()) + " does not unlock this .iso (the key of another disc?).";
        how = "a Redump image, unlocked with " + u8(kf.filename());
    }
    const auto info = parse_sfo(d);
    const std::string id = info.count("TITLE_ID") ? info.at("TITLE_ID") : "";
    if (!supported_title(id))
        return "This is " + (id.empty() ? std::string("an unknown game") : id + " (" + (info.count("TITLE") ? info.at("TITLE") : "") + ")") +
               ", not " + g_prof->name + " (" + g_prof->disc_list() + ").";
    // PS3_GAME and the disc's PS3_DISC.SFB; not PS3_UPDATE (system software for a console).
    std::vector<const IsoFile*> want; uint64_t need = 0;
    for (auto& f : img.files())
        if (lower(f.path).rfind("ps3_game/", 0) == 0 || lower(f.path) == "ps3_disc.sfb") { want.push_back(&f); need += f.size; }
    p->total = need;
    std::error_code ec;
    if (!(r = make_room(this, need)).empty()) return r;
    for (const IsoFile* f : want) {
        p->set_line(f->path);
        fs::path out = game_copy();
        size_t a = 0;
        for (size_t b; (b = f->path.find('/', a)) != std::string::npos; a = b + 1) out /= upath(f->path.substr(a, b - a));
        out /= upath(f->path.substr(a));
        if (!(r = img.extract(*f, out, p)).empty()) { delete_tree(game_copy() / L"PS3_GAME"); return r; }
    }
    // A wrong key or region table shows here: the disc's EBOOT.BIN starts "SCE\0".
    if (const IsoFile* eb = img.find("PS3_GAME/USRDIR/EBOOT.BIN"))
        if (img.read(*eb, 4) != std::string("SCE\0", 4)) {
            delete_tree(game_copy() / L"PS3_GAME");
            return "The image did not unpack correctly (its EBOOT.BIN is not readable). Is the .iso complete?";
        }
    settings.remove("GAME");   // the launcher's own copy (game\)
    if (!settings.save()) return "Could not write " + u8(settings.path);
    refresh_art();
    std::string elf_note;
    if (fs::exists(pending_elf(), ec)) {
        const std::string e = add_elf(pending_elf());
        elf_note = e.empty() ? " EBOOT.elf is in place." : " EBOOT.elf: " + e;
    }
    if (summary) *summary = "Imported " + format_size(need) + " from " + how + "." + elf_note;
    return {};
}

bool on_disc_drive(const fs::path& p)
{
#ifdef _WIN32
    const fs::path drive = fs::absolute(p).root_path();
    return GetDriveTypeW(drive.c_str()) == DRIVE_CDROM;
#else
    (void)p; return false;
#endif
}

std::string Store::import_disc(const fs::path& picked, Progress* p, std::string* summary)
{
    std::string r;
    const fs::path from = game_folder_from_pick(picked, &r);
    if (from.empty()) return r;
    const fs::path src = game_dir_of(from);
    p->set_line("Reading " + u8(src));
    auto info = read_sfo(src / L"PARAM.SFO");
    const std::string id = info["TITLE_ID"];
    if (id.empty()) return u8(src / L"PARAM.SFO") + " cannot be read: is it a PS3 disc, and is its image a decrypted one?";
    if (!supported_title(id)) return "This is " + id + " (" + info["TITLE"] + "), not " + g_prof->name + " (" + g_prof->disc_list() + ").";
    if (read_text(src / L"USRDIR" / L"EBOOT.BIN", 4).substr(0, 4) != std::string("SCE\0", 4))
        return "The disc's files are encrypted (a mounted Redump .iso?). Import the .iso itself, with its .dkey file beside it.";
    const uint64_t need = tree_size(src);
    p->total = need;
    if (!(r = make_room(this, need)).empty()) return r;
    if (!(r = copy_tree(src, game_copy() / L"PS3_GAME", p)).empty()) { delete_tree(game_copy() / L"PS3_GAME"); return r; }
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(game_copy() / L"PS3_GAME", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, ec);   // a disc's files are read-only
    ec.clear();
    if (fs::exists(from / L"PS3_DISC.SFB", ec)) fs::copy_file(from / L"PS3_DISC.SFB", game_copy() / L"PS3_DISC.SFB", fs::copy_options::overwrite_existing, ec);
    fs::permissions(game_copy() / L"PS3_DISC.SFB", fs::perms::owner_write, fs::perm_options::add, ec);
    settings.remove("GAME");   // the launcher's own copy (game\)
    if (!settings.save()) return "Could not write " + u8(settings.path);
    refresh_art();
    std::string elf_note;
    if (fs::exists(pending_elf(), ec)) {
        const std::string e = add_elf(pending_elf());
        elf_note = e.empty() ? " EBOOT.elf is in place." : " EBOOT.elf: " + e;
    }
    if (summary) *summary = "Imported " + format_size(need) + " from the disc." + elf_note;
    return {};
}

std::string Store::check_elf(const fs::path& elf, bool* known, int* version)
{
    *known = false;
    if (version) *version = 0;
    const std::string h = read_text(elf, 64);
    if (h.size() >= 4 && h.compare(0, 4, std::string("SCE\0", 4)) == 0)
        return "This is the locked EBOOT.BIN (or a copy of it). Unlock it with RPCS3 first: Utilities > Decrypt PS3 Binaries.";
    if (h.size() < 20 || h.compare(0, 4, "\x7F" "ELF") != 0) return u8(elf.filename()) + " is not an ELF program.";
    if (h[4] != 2 || h[5] != 2 || (unsigned char)h[18] != 0 || (unsigned char)h[19] != 0x15) return u8(elf.filename()) + " is not a PS3 program.";
    const std::string sum = sha256_file(elf);
    int v = 0;
    for (auto& d : g_prof->discs) if (sum == d.elf_sha256) v = 100;
    for (auto& o : kOtherPrograms) for (auto& d : g_prof->discs) if (sum == o.sha256 && !strcmp(d.id, o.title_id)) v = 100;   // played with the build's patch
    if (sum == kElf120) v = 120;   // update 1.20 (USA): builds\vNN-u120
    if (!v) {   // a patched copy keeps a disc program's layout; another version's cannot play (elf_mismatch)
        ElfLayout have;
        bool fits = !read_elf_layout(elf, &have);
        for (auto& d : g_prof->discs) { const ElfLayout* l = layout_of(d); if (!l || same_layout(have, *l)) fits = true; }
        const int other = fits ? -1 : other_program(*g_prof, have);
        if (other >= 0) return "This is a changed copy of " + std::string(kOtherPrograms[other].name) + ": it has to be the disc's own. " + kElfFix;
        if (!fits && has_store_release(*g_prof)) return "This EBOOT.elf is another version's: this build plays " + g_prof->disc_list() + ". " + kElfFixStore;
        if (!fits) return "This EBOOT.elf is another version's: this build plays the disc's version " + g_prof->disc_version() + " (" + g_prof->disc_list() +
                          "). " + kElfFix;
    }
    *known = v != 0;
    if (version) *version = v;
    return {};
}

std::string Store::add_elf(const fs::path& elf)
{
    bool known = false;
    int v = 0;
    std::string r = check_elf(elf, &known, &v);
    if (!r.empty()) return r;
    std::error_code ec;
    if (v == 120) {   // update 1.20's: beside the update's files, the disc's EBOOT.elf stays
        if (!supports_update120()) return "Update 1.20 requires A Crack in Time.";
        fs::create_directories(update_dir(), ec);
        if (!(fs::exists(update_elf(), ec) && fs::equivalent(elf, update_elf(), ec)) &&
            !fs::copy_file(elf, update_elf(), fs::copy_options::overwrite_existing, ec))
            return "Could not copy it to " + u8(update_elf()) + ": " + ec.message();
        return {};
    }
    const GameInfo g = game();
    const bool have_game = !g.dir.empty() && fs::is_directory(g.dir, ec);
    const fs::path to = have_game ? g.dir / L"USRDIR" / L"EBOOT.elf" : pending_elf();
    if (!(fs::exists(to, ec) && fs::equivalent(elf, to, ec))) {
        fs::create_directories(to.parent_path(), ec);
        if (!fs::copy_file(elf, to, fs::copy_options::overwrite_existing, ec)) return "Could not copy it to " + u8(to) + ": " + ec.message();
    }
    if (have_game) fs::remove(pending_elf(), ec);
    return {};
}

// ---- update 1.20 ----------------------------------------------------------------------
bool Store::update_added() const
{
    auto sfo = read_sfo(update_dir() / L"PARAM.SFO");
    return sfo["TITLE_ID"] == "BCUS98124" && sfo["APP_VER"] == "01.20";
}

bool Store::update_ready() const
{
    return update_added() && sha256_file(update_elf()) == kElf120;
}

bool Store::plays_update() const
{
    return plays_update(game().title_id);
}

bool Store::plays_update(const std::string& title_id) const
{
    return supports_update120() && title_id == "BCUS98124" && ini.get("play_version", "1.20") != "1.00"
        && update_ready() && build_for(true, title_id).version != 0;
}

bool Store::supports_update120() const
{
    return prof == &kRacitProfile;
}

std::string Store::import_update(const fs::path& picked, Progress* p, std::string* summary)
{
    if (!supports_update120()) return "Update 1.20 requires A Crack in Time.";
    std::error_code ec;
    if (lower(u8(picked.extension())) == ".pkg")
        return "A .pkg is locked with PlayStation keys, which the launcher does not ship. Install it in RPCS3 "
               "(File > Install Packages), then pick the folder it made: dev_hdd0/game/BCUS98124.";
    // The installed update: PARAM.SFO and USRDIR. Its USRDIR, or dev_hdd0 / dev_hdd0/game above it, also do.
    fs::path d;
    for (const fs::path& c : { picked, picked.parent_path(), picked / L"BCUS98124", picked / L"game" / L"BCUS98124" })
        if (fs::exists(c / L"PARAM.SFO", ec) && fs::is_directory(c / L"USRDIR", ec)) { d = c; break; }
    if (d.empty()) return "No update in " + u8(picked) + ". Pick the folder that holds PARAM.SFO and USRDIR (RPCS3: dev_hdd0/game/BCUS98124).";
    auto sfo = read_sfo(d / L"PARAM.SFO");
    if (sfo["TITLE_ID"] != "BCUS98124") return "This is " + (sfo["TITLE_ID"].empty() ? std::string("not a PS3 game update") : sfo["TITLE_ID"]) + ", not A Crack in Time USA (BCUS98124).";
    if (sfo["APP_VER"] != "01.20") return "This is version " + sfo["APP_VER"] + " of the game. The launcher plays update 1.20 (or the disc's 1.00).";
    const fs::path tmp = data() / L"update.new";
    const fs::path previous = data() / L"update.previous";
    if (fs::exists(previous, ec) && !fs::exists(update_dir(), ec)) {
        fs::rename(previous, update_dir(), ec);
        if (ec) return "Could not restore the previous update: " + ec.message();
    }
    if (!delete_tree(tmp)) return "Could not clear " + u8(tmp);
    auto stop = [&](const std::string& message) { delete_tree(tmp); return message; };
    p->total = tree_size(d);
    std::string r = copy_tree(d, tmp, p);
    if (!r.empty()) return stop(r);
    // A decrypted EBOOT.elf in the update's folder (RPCS3 writes it beside EBOOT.BIN) is taken
    // as the 1.20 program, not kept with the update's data.
    std::string elf_note;
    const fs::path staged_elf = tmp / L"EBOOT.elf";
    const fs::path found = tmp / L"USRDIR" / L"EBOOT.elf";
    if (sha256_file(staged_elf) == kElf120) {
        elf_note = " Its EBOOT.elf was there too.";
    } else if (sha256_file(found) == kElf120) {
        fs::rename(found, staged_elf, ec);
        if (ec) return stop("Could not stage the update's EBOOT.elf: " + ec.message());
        elf_note = " Its EBOOT.elf was there too.";
    } else if (sha256_file(update_elf()) == kElf120) {
        if (!fs::copy_file(update_elf(), staged_elf, fs::copy_options::overwrite_existing, ec))
            return stop("Could not keep the update's EBOOT.elf: " + ec.message());
    } else {
        fs::remove(staged_elf, ec);
        if (ec) return stop("Could not remove the unmatched EBOOT.elf from the staged update: " + ec.message());
    }
    const bool replacing = fs::exists(update_dir(), ec);
    if (ec) return stop("Could not check the existing update: " + ec.message());
    if (replacing) {
        if (!delete_tree(previous)) return stop("Could not clear " + u8(previous));
        fs::rename(update_dir(), previous, ec);
        if (ec) return stop("Could not move the existing update aside: " + ec.message());
    }
    fs::rename(tmp, update_dir(), ec);
    if (ec) {
        r = "Could not put the update in " + u8(update_dir()) + ": " + ec.message();
        if (replacing) {
            fs::rename(previous, update_dir(), ec);
            if (ec) r += " The original is still in " + u8(previous) + ": " + ec.message();
        }
        return stop(r);
    }
    if (replacing) delete_tree(previous);
    if (summary) *summary = "Update 1.20 added." + elf_note + (update_ready() ? " Play runs version 1.20."
                          : " Now add its EBOOT.elf: its USRDIR/EBOOT.BIN, decrypted with RPCS3.");
    return {};
}

// The 1.20 build's dev_hdd0: the update's files in game/BCUS98124, the disc's installed data
// beside them (files the update does not have; cloned, so each version writes its own), and
// home -- the saves -- shared with the disc's dev_hdd0.
static bool clone_file(const fs::path& from, const fs::path& to)
{
#ifdef __APPLE__
    if (copyfile(from.c_str(), to.c_str(), nullptr, COPYFILE_CLONE | COPYFILE_EXCL) == 0) return true;
#endif
    std::error_code ec;
    return fs::copy_file(from, to, fs::copy_options::skip_existing, ec);
}

std::string Store::prepare_update_hdd()
{
    std::error_code ec;
    const fs::path inst = hdd_update() / L"game" / L"BCUS98124";
    fs::create_directories(inst, ec);
    if (!fs::copy_file(update_dir() / L"PARAM.SFO", inst / L"PARAM.SFO", fs::copy_options::overwrite_existing, ec))
        return "cannot copy PARAM.SFO into " + u8(inst) + ": " + ec.message();
    Progress p;
    std::string r = copy_tree(update_dir() / L"USRDIR", inst / L"USRDIR", &p);
    if (!r.empty()) return r;
    const fs::path disc = hdd() / L"game" / L"BCUS98124";
    if (fs::exists(disc, ec) && fs::is_directory(disc, ec))
        for (auto it = fs::recursive_directory_iterator(disc, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const fs::path to = inst / it->path().lexically_relative(disc);
            if (it->is_directory(ec)) { fs::create_directories(to, ec); continue; }
            if (it->is_regular_file(ec) && !fs::exists(to, ec) && !clone_file(it->path(), to))
                return "cannot copy " + u8(it->path()) + " into " + u8(to);
        }
    if (ec) return "cannot read the disc's installed data: " + ec.message();
    const fs::path disc_home = hdd() / L"home";
    fs::create_directories(disc_home, ec);
    if (ec) return "cannot open the disc's save folder: " + ec.message();
    const fs::path home = hdd_update() / L"home";
    if (fs::exists(fs::symlink_status(home, ec)) && !fs::equivalent(home, disc_home, ec))
        return "There is a separate save folder at " + u8(home) + ". Move it aside before using the disc's saves with update 1.20.";
    return {};
}

// The art comes from the disc the profile points at -- and only from a disc of
// this profile's game: pointing Into the Nexus at A Crack in Time's folder copied
// ACiT's icon and background into nexus\assets, and they stayed after the folder
// was put right (tester report, 2026-11-24), because the art was only fetched again when
// pic0.png was missing. assets\art_source.txt names the disc the art is from
// (title id + folder); art_current() compares it with the profile's disc now.
static std::string art_stamp(const GameInfo& g) { return g.title_id + "|" + u8(g.root); }
static bool art_disc(const GameInfo& g) { return !g.title_id.empty() && supported_title(g.title_id); }
bool Store::art_current() const
{
    const GameInfo g = game();
    std::error_code ec;   // another game's disc (or none): current once refresh_art has cleared the art
    if (!art_disc(g)) return !fs::exists(icon(), ec) && !fs::exists(background(), ec) && !fs::exists(logo(), ec);
    if (art_stamp_cache_.empty()) art_stamp_cache_ = trim(read_text(assets() / L"art_source.txt", 4096));
    if (art_stamp_cache_.empty()) art_stamp_cache_ = "?";
    return art_stamp_cache_ == art_stamp(g);
}

// A PNG with an alpha channel (colour type 4 or 6) or a tRNS chunk: a logo cut out of its background.
bool Store::icon_is_logo() const
{
    if (icon_logo_ >= 0) return icon_logo_ == 1;
    icon_logo_ = 0;
    const std::string b = read_text(icon(), 1 << 16);
    if (b.size() < 33 || b.compare(1, 3, "PNG") != 0) return false;
    const unsigned char ct = (unsigned char)b[25];
    if (ct == 4 || ct == 6 || b.find("tRNS") != std::string::npos) icon_logo_ = 1;
    return icon_logo_ == 1;
}

fs::path Store::logo_art() const
{
    if (icon_is_logo()) return icon();
    std::error_code ec;
    /* Tools of Destruction's logo, cut out of its boot movie by the game (rac-tod src/ui/tod_logo_cut.h: png_marked). Only
     * a cut with the mark of 2026-12-30: older ones had letters missing; the title text until the game has made a new
     * one. Asked every frame: the file is read again only when its time changes. */
    const fs::file_time_type t = fs::last_write_time(game_logo(), ec);
    if (ec) return {};
    if (logo_mark_ < 0 || t != logo_time_) {
        const std::string h = read_text(game_logo(), 64);
        logo_time_ = t;
        logo_mark_ = h.size() >= 57 && h.compare(37, 20, std::string("tEXtRACiT-logo\0cut 2", 20)) == 0;
    }
    if (logo_mark_ == 1 && art_disc(game())) return game_logo();
    return {};
}

std::string Store::refresh_art()
{
    const GameInfo g = game();
    std::error_code ec;
    icon_logo_ = -1;
    const fs::path pg = g.dir.empty() ? g.root / L"PS3_GAME" : g.dir;
    if (!art_disc(g)) {   // another game's disc (or none): its art is not this game's
        for (const fs::path& p : { icon(), background(), logo(), game_logo(), assets() / L"logo_tries.txt", assets() / L"art_source.txt" }) fs::remove(p, ec);
        art_stamp_cache_.clear();
        return {};
    }
    int n = 0;
    fs::create_directories(assets(), ec);
    auto take = [&](const wchar_t* from, const fs::path& to) {
        if (fs::exists(pg / from, ec)) { fs::copy_file(pg / from, to, fs::copy_options::overwrite_existing, ec); return !ec; }
        fs::remove(to, ec);   // the disc has none: no other disc's left behind
        return false;
    };
    n += take(L"ICON0.PNG", icon());
    n += take(L"PIC1.PNG", background());
    take(L"PIC0.PNG", logo());
    write_text_atomic(assets() / L"art_source.txt", art_stamp(g) + "\r\n");
    art_stamp_cache_ = art_stamp(g);
    return n ? std::string() : "The game folder has no ICON0.PNG / PIC1.PNG.";
}

// ---- an existing release folder ----------------------------------------------------
static int version_of_name(const std::string& name)
{
    // RaCACiT_v65, v65, 65
    for (size_t i = 0; i < name.size(); i++) {
        if ((name[i] == 'v' || name[i] == 'V') && i + 1 < name.size() && isdigit((unsigned char)name[i + 1])) return atoi(name.c_str() + i + 1);
    }
    return !name.empty() && isdigit((unsigned char)name[0]) ? atoi(name.c_str()) : 0;
}

std::vector<fs::path> Store::find_old_installs() const
{
    std::vector<std::pair<int, fs::path>> v;
    std::error_code ec;
    const fs::path parent = root.parent_path();
    for (auto& d : fs::directory_iterator(parent, ec)) {
        if (!d.is_directory(ec) || fs::equivalent(d.path(), root, ec)) continue;
        if (has_game_program(d.path()) && fs::exists(d.path() / L"settings.txt", ec))
            v.push_back({ version_of_name(u8(d.path().filename())), d.path() });
    }
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<fs::path> out;   // the newest three (a release folder holds dozens)
    for (auto& e : v) if (out.size() < 3) out.push_back(e.second);
    return out;
}

bool cpu_has_avx2()
{
#if !defined(__x86_64__) && !defined(__i386__) && !defined(_M_X64) && !defined(_M_IX86)
    return true;   // not an x86 processor: there is no older-processor build to pick
#elif defined(RACIT_CPUID_MSVC)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    const unsigned c1 = (unsigned)r[2];
    if (!(c1 & (1u << 12)) || !(c1 & (1u << 27)) || !(c1 & (1u << 28))) return false;   /* FMA, OSXSAVE, AVX */
    if ((_xgetbv(0) & 6u) != 6u) return false;                                       /* YMM state saved */
    __cpuidex(r, 7, 0);
    if (!((unsigned)r[1] & (1u << 5)) || !((unsigned)r[1] & (1u << 8))) return false;   /* AVX2, BMI2 */
    return !GetEnvironmentVariableA("RACACIT_TEST_NO_AVX2", nullptr, 0);
#else
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & (1u << 12)) || !(c & (1u << 27)) || !(c & (1u << 28))) return false;
    unsigned lo, hi;                                       /* FMA, OSXSAVE, AVX; then YMM state saved */
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6u) != 6u) return false;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return false;
    if (!(b & (1u << 5)) || !(b & (1u << 8))) return false;   /* AVX2, BMI2 */
#ifdef _WIN32
    return !GetEnvironmentVariableA("RACACIT_TEST_NO_AVX2", nullptr, 0);
#else
    return !getenv("RACACIT_TEST_NO_AVX2");
#endif
#endif
}

static bool launcher_owned_key(const std::string& k)
{
    static const char* own[] = { "PS3_HDD0_ROOT", "PS3_HDD0_HOME_ROOT", "PS3_UPDATE_PARAM_SFO", "PS3_VFS_ROOT",
                                 "RSX_SHADER_CACHE", "RSX_PIPELINE_CACHE", "RSX_PIPELINE_LIST",
                                 "RACACIT_SETTINGS_FILE", "RACACIT_LOG_FILE", "RACACIT_MODS",
                                 "RACACIT_CODE_MODS", "RACIT_GAME_VERSION" };
    for (const char* o : own) if (same_key(k, o)) return true;
    return false;
}

std::string Store::migrate_from(const fs::path& old, Progress* p, std::string* summary)
{
    SettingsFile os; os.path = old / L"settings.txt";
    if (!os.load()) return "No settings.txt in " + u8(old);
    const std::string mods_on = settings.get("RACACIT_MODS_ENABLED");
    const std::string hdd_src = os.get("PS3_HDD0_ROOT");
    const std::string game_src = os.get("GAME");
    // The old file's lines (its comments too); what the launcher sets itself is left as a comment.
    SettingsFile ns = settings;
    ns.lines.clear();
    std::string k, v; bool c;
    for (const auto& l : os.lines) {
        if (line_key(l, &k, &v, &c) && !c && launcher_owned_key(k)) ns.lines.push_back("# (the launcher sets this) " + l);
        else ns.lines.push_back(l);
    }
    if (!mods_on.empty()) ns.put("RACACIT_MODS_ENABLED", mods_on);
    if (!game_src.empty()) ns.put("GAME", u8(old / upath(game_src)));
    settings = ns;
    if (!settings.save()) return "Could not write " + u8(settings.path);
    std::string s = "Settings from " + u8(old.filename()) + ".";

    // Saves and the rest of the PS3 hard drive.
    std::error_code ec;
    const fs::path src = hdd_src.empty() ? old / L"dev_hdd0" : upath(hdd_src);
    if (fs::is_directory(src, ec) && !fs::equivalent(src, hdd(), ec)) {
        if (!save_slots().empty()) backup_saves("before-migrate", nullptr);
        p->set_line("Measuring " + u8(src));
        p->done = 0; p->total = tree_size(src);
        const std::string r = copy_tree(src, hdd(), p);
        if (!r.empty()) return r;
        s += " Saves and HDD data copied (" + format_size(p->total) + ").";
    } else s += " No dev_hdd0 to copy.";
    if (import_old_trophies(old, u8(old.filename()), true)) s += " Its trophies brought along.";

    int nc = 0;
    for (const wchar_t* cf : { L"shadercache.bin", L"pipelinecache.bin", L"pipelinelist.bin" })
        if (fs::exists(old / cf, ec)) { fs::copy_file(old / cf, cache() / cf, fs::copy_options::overwrite_existing, ec); nc += !ec; }
    if (nc) s += " Shader caches copied.";

    // Its build too, unless that version is installed already (the launcher's own
    // copy of it may be newer: launcher support added).
    int ver = 0, have = version_of_name(u8(old.filename()));
    bool installed = false;
    for (auto& b : builds()) if (b.version == have) installed = true;
    if (installed) s += " Build v" + std::to_string(have) + " is installed already (kept).";
    else if (has_game_program(old) && install_build_folder(old, &ver, builds().empty()).empty())
        s += " Build v" + std::to_string(ver) + " installed.";
    refresh_art();
    if (summary) *summary = s;
    return {};
}

// ---- an earlier launcher ---------------------------------------------------------------
// Beside this one, one folder further in, or in a folder next to the one this is in: a zip
// unpacked with Windows' "Extract all" nests the launcher in a folder named like itself.
// One named 0.8 first (what players come from; test copies may sit beside it), then played
// ones (a launcher only opened has nothing to bring), then the newest.
std::vector<fs::path> Store::find_old_launchers() const
{
    struct Found { bool named; bool played; fs::file_time_type when; fs::path dir; };
    std::vector<Found> v;
    std::error_code ec;
    auto consider = [&](const fs::path& d) {
        if (!fs::exists(d / L"RaCACiT Launcher.exe", ec) || !fs::exists(d / L"data" / L"settings.txt", ec)) return;
        if (fs::equivalent(d, root, ec)) return;
        for (const auto& f : v) if (fs::equivalent(f.dir, d, ec)) return;
        v.push_back({ u8(d.filename()).find("0.8") != std::string::npos,
                      fs::is_directory(d / L"data" / L"dev_hdd0" / L"home" / L"00000001" / L"savedata", ec),
                      fs::last_write_time(d / L"data" / L"settings.txt", ec), d });
    };
    auto scan = [&](const fs::path& parent) {
        std::error_code e1;
        for (fs::directory_iterator a(parent, fs::directory_options::skip_permission_denied, e1), e; !e1 && a != e; a.increment(e1)) {
            std::error_code e2;
            if (!a->is_directory(e2)) continue;
            consider(a->path());
            for (fs::directory_iterator b(a->path(), fs::directory_options::skip_permission_denied, e2); !e2 && b != e; b.increment(e2)) {
                std::error_code e3;
                if (b->is_directory(e3)) consider(b->path());
            }
        }
    };
    const fs::path parent = root.parent_path();
    scan(parent);
    if (parent.parent_path() != parent) scan(parent.parent_path());
    std::sort(v.begin(), v.end(), [](const Found& a, const Found& b) {
        if (a.named != b.named) return a.named;
        return a.played != b.played ? a.played : a.when > b.when; });
    std::vector<fs::path> out;
    for (auto& f : v) out.push_back(f.dir);
    return out;
}

// Until 0.9.7 a build kept its trophies beside itself (builds\vNN\gamedata\trophies\NPWR00941.json,
// or gamedata\trophies in a plain release folder). The game merges every file it finds in its
// trophy folder's import\ at start (sceNpTrophy.c); copied there, named after where they came from.
// `dir` holds build folders, or is one when `single`. Returns how many were copied.
int Store::import_old_trophies(const fs::path& dir, const std::string& from, bool single)
{
    std::error_code ec;
    const fs::path imp = hdd() / L"home" / L"00000001" / L"trophy" / L"NPWR00941_00" / L"import";
    int n = 0;
    auto take = [&](const fs::path& build) {
        std::error_code e2;
        const fs::path j = build / L"gamedata" / L"trophies" / L"NPWR00941.json";
        if (!fs::is_regular_file(j, e2)) return;
        fs::create_directories(imp, e2);
        const fs::path to = imp / (widen(from) + L"_" + build.filename().wstring() + L".json");
        fs::copy_file(j, to, fs::copy_options::overwrite_existing, e2);
        n += !e2;
    };
    if (single) take(dir);
    else
        for (fs::directory_iterator b(dir, fs::directory_options::skip_permission_denied, ec), e; !ec && b != e; b.increment(ec)) {
            std::error_code e2;
            if (b->is_directory(e2)) take(b->path());
        }
    return n;
}

std::string Store::migrate_from_launcher(const fs::path& old, Progress* p, std::string* summary)
{
    std::error_code ec;
    if (fs::equivalent(old, root, ec)) return "That is this launcher's own folder.";
    SettingsFile os; os.path = old / L"data" / L"settings.txt";
    if (!os.load()) return "No data\\settings.txt in " + u8(old) + " (pick the folder that holds RaCACiT Launcher.exe).";
    std::string s;

    // Saves and the rest of the PS3 hard drive. This launcher's saves are backed up first, and
    // nothing is overwritten if that fails. Settings come last: a failed copy leaves them as they were.
    const fs::path src = old / L"data" / L"dev_hdd0";
    if (fs::is_directory(src, ec) && !fs::equivalent(src, hdd(), ec)) {
        const std::string b = backup_saves("before-migrate", nullptr);
        if (!b.empty()) return "Could not back up this launcher's saves first: " + b;
        p->set_line("Measuring " + u8(src));
        p->done = 0; p->total = tree_size(src);
        const std::string r = copy_tree(src, hdd(), p);
        if (!r.empty()) return r;
        s += "Saves and HDD data copied (" + format_size(p->total) + ").";
    } else s += "No saves to copy.";
    if (const int nt = import_old_trophies(old / L"builds", u8(old.filename())))
        s += " Trophies of " + std::to_string(nt) + " older builds brought along.";

    int nc = 0;
    fs::create_directories(cache(), ec);
    for (const wchar_t* cf : { L"shadercache.bin", L"pipelinecache.bin", L"pipelinelist.bin" })
        if (fs::exists(old / L"data" / L"cache" / cf, ec)) {
            fs::copy_file(old / L"data" / L"cache" / cf, cache() / cf, fs::copy_options::overwrite_existing, ec);
            nc += !ec;
        }
    if (nc) s += " Shader caches copied.";

    // Its save backups: zips, and the folders made when tar.exe failed (Store::backup_saves).
    int nb = 0;
    fs::create_directories(backups(), ec);
    { std::error_code e1;
      for (fs::directory_iterator f(old / L"backups", e1), e; !e1 && f != e; f.increment(e1)) {
          std::error_code e2;
          const fs::path to = backups() / f->path().filename();
          if (u8(f->path().filename()).rfind("saves-", 0) != 0 || fs::exists(to, e2)) continue;
          if (f->is_directory(e2)) {
              // Copied beside it first, so a copy that fails part way never shows up as a backup.
              // Not under the saves- prefix, so restore, pruning and later migrations never see it.
              const fs::path part = backups() / (L"partial-" + f->path().filename().wstring());
              fs::remove_all(part, e2);
              Progress bp;
              if (copy_tree(f->path(), part, &bp).empty()) { fs::rename(part, to, e2); nb += !e2; }
              if (fs::exists(part, e2)) fs::remove_all(part, e2);
          }
          else if (f->path().extension() == L".zip") { fs::copy_file(f->path(), to, e2); nb += !e2; }
      } }
    if (nb) s += " " + std::to_string(nb) + " save backups copied.";

    // The options in launcher.ini.
    std::string k, v; bool c;
    SettingsFile oi; oi.path = old / L"launcher.ini";
    if (oi.load()) {
        for (const auto& l : oi.lines) if (line_key(l, &k, &v, &c) && !c) ini.put(k, v);
        ini.save();
    }

    // Settings: its lines, what the launcher sets itself left as a comment. The game: this
    // launcher's if it works already; else the old one's GAME; else the old one's own copy, used
    // where it is (about 25 GB, and the old folder stays as it is).
    const GameInfo here = game();
    const std::string here_game = settings.get("GAME");
    SettingsFile ns = settings;
    ns.lines.clear();
    for (const auto& l : os.lines) {
        if (line_key(l, &k, &v, &c) && !c && launcher_owned_key(k)) ns.lines.push_back("# (the launcher sets this) " + l);
        else ns.lines.push_back(l);
    }
    const std::string old_game = os.get("GAME");
    const fs::path old_game_root = old / upath(old_game);
    const fs::path old_copy = old / L"game";
    if (here.ok) {
        if (here_game.empty()) ns.remove("GAME"); else ns.put("GAME", here_game);
        s += " Game: this launcher's own, kept.";
    } else if (!old_game.empty() && fs::is_directory(old_game_root / L"PS3_GAME", ec)) {
        ns.put("GAME", u8(old_game_root));
        s += " Game: " + u8(old_game_root) + ", as before.";
    } else if (fs::is_directory(old_copy / L"PS3_GAME", ec)) {
        ns.put("GAME", u8(old_copy));
        s += " Game: played from " + u8(old_copy) + ", not copied. Keep that folder, or import the .iso again here.";
    } else {
        if (!old_game.empty()) ns.remove("GAME");
        s += " No game there: import it in Set up.";
    }
    settings = ns;
    if (!settings.save()) return "Could not write " + u8(settings.path);
    refresh_art();
    if (summary) *summary = "From " + u8(old.filename()) + ": " + s;
    return {};
}

// ---- builds ------------------------------------------------------------------------
std::vector<BuildInfo> Store::builds() const
{
    std::vector<BuildInfo> out;
    std::error_code ec;
    for (auto& d : fs::directory_iterator(builds_dir(), ec)) {
        if (!d.is_directory(ec)) continue;
        const std::string n = u8(d.path().filename());
        // This store's own game, whichever is on screen (the updater runs on A Crack in Time's).
        if (n.size() < 2 || n[0] != 'v' || !has_program_of(*prof, d.path())) continue;
        BuildInfo b; b.version = atoi(n.c_str() + 1); b.dir = d.path();
        b.update120 = n.size() > 5 && lower(n.substr(n.size() - 5)) == "-u120";
        std::string rd = read_text(d.path() / L"README.txt", 400);
        b.notes_first_line = trim(rd.substr(0, rd.find('\n')));
        if (b.version > 0) out.push_back(b);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.version > b.version; });
    return out;
}

BuildInfo Store::current_build() const
{
    // The newest build that ships with the launcher, always.
    return build_for(false);
}

BuildInfo Store::build_for(bool update120) const
{
    return build_for(update120, game().title_id);
}

BuildInfo Store::build_for(bool update120, const std::string& title_id) const
{
    // ...that has this disc's program; a build may hold only one of them.
    std::error_code ec;
    const wchar_t* program = game_program(title_id);
    const auto installed = builds();
    const BuildInfo* fallback = nullptr;
    for (const auto& b : installed) {
        if (b.update120 != update120) continue;
        if (fs::exists(b.dir / program, ec)) return b;
        if (!update120 && !fallback) fallback = &b;
    }
    return fallback ? *fallback : BuildInfo{};
}

bool Store::set_current(int version) { return write_text_atomic(builds_dir() / L"current.txt", std::to_string(version) + "\r\n"); }

std::string Store::install_build_folder(const fs::path& from, int* version, bool make_current)
{
    std::error_code ec;
    if (!has_game_program(from)) return "No " + narrow(g_prof->discs.front().exe) + " in " + u8(from);
    int v = atoi(trim(read_text(from / L"version.txt", 64)).c_str());
    if (!v) v = version_of_name(u8(from.filename()));
    if (!v) {   // "... Windows build v65 ..." in the README
        const std::string rd = read_text(from / L"README.txt", 4096);
        const size_t at = rd.find("build v");
        if (at != std::string::npos) v = atoi(rd.c_str() + at + 7);
    }
    if (v <= 0) return "Cannot tell which build " + u8(from) + " is (no version.txt).";
    const fs::path dst = builds_dir() / (L"v" + std::to_wstring(v));
    const fs::path tmp = builds_dir() / (L".v" + std::to_wstring(v) + L".new");
    delete_tree(tmp);
    fs::create_directories(tmp, ec);
    for (const wchar_t* f : { RACIT_GAME_EXE, L"RaCACiT_compat.exe", L"RaCACiT_BCES00511.exe", L"RaCACiT_BCES00511_compat.exe",
                              L"RaCNexus.exe", L"RaCNexus_compat.exe", L"SDL2.dll",
                              L"README.txt", L"version.txt", L"RaCACiT.map" })
        if (fs::exists(from / f, ec)) {
            fs::copy_file(from / f, tmp / f, fs::copy_options::overwrite_existing, ec);
            if (ec) { delete_tree(tmp); return "Copying " + narrow(f) + " failed: " + ec.message(); }
        }
#ifdef __APPLE__
    // The libraries the Mac build runs with (Vulkan loader, MoltenVK, SDL), beside it in lib/.
    if (fs::is_directory(from / L"lib", ec)) {
        Progress lp;
        const std::string r = copy_tree(from / L"lib", tmp / L"lib", &lp);
        if (!r.empty()) { delete_tree(tmp); return "Copying lib failed: " + r; }
    }
#endif
    write_text_atomic(tmp / L"version.txt", std::to_string(v) + "\r\n");
    delete_tree(dst);
    fs::rename(tmp, dst, ec);
    if (ec) { delete_tree(tmp); return "Could not put the build in place (is it running?): " + ec.message(); }
    if (version) *version = v;
    if (make_current) set_current(v);
    return {};
}

// ---- updates ---------------------------------------------------------------------------
// GET https://api.github.com/repos/HighDrexler/RACiT/releases/latest (no sign-in; GitHub allows
// 60 asks an hour per connection). Only an address on this repository's own releases is ever
// downloaded. RACACIT_UPDATE_TEST_API, for the launcher's tests, stands in for GitHub, and only
// on this PC: http://127.0.0.1:port/...
// The release LIST (newest first), not /latest: Android releases (tag "android-v...", an .apk)
// share the repository, and the newest of those must not hide the newest Windows release.
static const char* kReleasesApi = "https://api.github.com/repos/HighDrexler/RACiT/releases?per_page=30";
static const char* kReleasePages = "https://github.com/HighDrexler/RACiT/releases/";
static const char* kReleaseDownloads = "https://github.com/HighDrexler/RACiT/releases/download/";

static std::string test_api()
{
    const char* e = getenv("RACACIT_UPDATE_TEST_API");
    return e && !strncmp(e, "http://127.0.0.1:", 17) ? e : "";
}
static bool under(const std::string& url, const std::string& base)
{
    return url.rfind(base, 0) == 0 && url.find("..") == std::string::npos && url.find('\\') == std::string::npos && url.find('@') == std::string::npos;
}
static bool release_download_ok(const std::string& url)
{
    const std::string t = test_api();
    if (!t.empty()) return under(url, t.substr(0, t.find('/', 7) + 1));
    return under(url, kReleaseDownloads);
}

// The release's text as plain text: no Markdown marks, not too long for the screen (the rest
// is on the release's page).
static std::string plain_notes(const std::string& md)
{
    std::string out;
    size_t i = 0;
    while (i < md.size() && out.size() < 900) {
        size_t j = md.find('\n', i);
        if (j == std::string::npos) j = md.size();
        std::string l = md.substr(i, j - i);
        i = j + 1;
        if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t at = 0;
        while (at < l.size() && l[at] == '#') at++;
        if (at) l = trim(l.substr(at));
        for (const char* mark : { "**", "__", "`" })
            for (size_t k; (k = l.find(mark)) != std::string::npos;) l.erase(k, strlen(mark));
        if (!(l.empty() && (out.empty() || (out.size() >= 2 && out.compare(out.size() - 2, 2, "\n\n") == 0)))) out += l + "\n";
    }
    bool cut = i < md.size();
    if (out.size() > 900) {
        size_t k = out.rfind(' ', 900);
        out.resize(k == std::string::npos ? 900 : k);
        cut = true;
    }
    out = trim(out);
    return cut ? out + " ..." : out;
}

std::string Store::fetch_latest_release(ReleaseInfo* out)
{
    *out = ReleaseInfo();
    const std::string test = test_api();
    std::string body; int status = 0;
    const std::string r = http_get(test.empty() ? kReleasesApi : test, &body, nullptr, nullptr, &status,
                                   L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n");
    if (!r.empty()) {
        if (status == 0) return "Could not reach GitHub. Check your internet connection and try again.";
        if (status == 403 || status == 429) return "GitHub is limiting how often this connection can ask (60 times an hour). Try again later.";
        if (status == 404) return "There is no release on GitHub yet.";
        return "GitHub answered " + std::to_string(status) + ". Try again later.";
    }
    Json all; std::string err;
    if (!json_parse(body, &all, &err) || (all.type != Json::Obj && all.type != Json::Arr)) return "GitHub's answer could not be read. Try again later.";
    // The newest published release for this platform: not a draft or pre-release, not tagged for
    // Android, and with this platform's .zip among its files (release_asset.h). (The test server
    // may answer with one object.)
    const Json* pick = all.type == Json::Obj ? &all : nullptr;
    if (!pick)
        for (const Json& r : all.a) {
            if (r.type != Json::Obj || r["draft"].b || r["prerelease"].b) continue;
            if (lower(r.str("tag_name")).rfind("android", 0) == 0) continue;
            bool has = false;
            for (const Json& a : r["assets"].a) {
                const std::string low = lower(a.str("name"));
                if (release_asset_here(low)) has = true;
            }
            if (has) { pick = &r; break; }
        }
#ifdef __APPLE__
    if (!pick) return "There is no macOS release on GitHub yet.";
#else
    if (!pick) return "There is no Windows release on GitHub yet.";
#endif
    const Json& j = *pick;
    out->tag = trim(j.str("tag_name"));
    if (out->tag.empty()) return "GitHub's answer has no release in it. Try again later.";
    out->name = trim(j.str("name", out->tag));
    if (out->name.empty()) out->name = out->tag;
    out->notes = plain_notes(j.str("body"));
    const std::string page = j.str("html_url");
    if (under(page, kReleasePages) || !test.empty()) out->page = page;
    // The asset: this platform's .zip (release_asset.h). Anything else is listed for the message only.
    for (const Json& a : j["assets"].a) {
        const std::string n = a.str("name"), low = lower(n), url = a.str("browser_download_url");
        if (out->asset.empty() && release_asset_here(low) && release_download_ok(url)) {
            out->asset = n; out->url = url; out->size = (uint64_t)a.num("size");
            const std::string d = lower(a.str("digest"));
            if (d.rfind("sha256:", 0) == 0) out->sha256 = d.substr(7);
        } else if (!n.empty()) out->other_assets += (out->other_assets.empty() ? "" : ", ") + n;
    }
    return {};
}

static std::vector<long> version_parts(const std::string& s)
{
    std::vector<long> v;
    size_t i = !s.empty() && (s[0] == 'v' || s[0] == 'V') ? 1 : 0;
    while (i < s.size() && isdigit((unsigned char)s[i])) {
        long n = 0;
        while (i < s.size() && isdigit((unsigned char)s[i]) && n < 100000000) n = n * 10 + (s[i++] - '0');
        v.push_back(n);
        if (i + 1 < s.size() && s[i] == '.' && isdigit((unsigned char)s[i + 1])) i++;
        else break;
    }
    return v;
}

int Store::compare_versions(const std::string& a, const std::string& b)
{
    const auto x = version_parts(a), y = version_parts(b);
    if (x.empty() || y.empty()) return x.empty() ? (y.empty() ? 0 : -1) : 1;   // a tag that is no version is never newer
    for (size_t i = 0; i < std::max(x.size(), y.size()); i++) {
        const long p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q) return p < q ? -1 : 1;
    }
    return 0;
}

std::string Store::installed_release(const std::string& launcher_version) const
{
    const std::string done = trim(read_text(builds_dir() / L"release.txt", 64));
    return compare_versions(done, launcher_version) > 0 ? done : launcher_version;
}

#ifdef __APPLE__
// What install_release set aside on macOS: the old .app bundle, holding the launcher program.
static bool is_old_launcher_app(const fs::path& app)
{
    std::error_code ec;
    return fs::is_directory(app, ec) && fs::is_regular_file(app / L"Contents" / L"MacOS" / L"RaCACiT Launcher", ec);
}
#endif

void Store::clean_update_leftovers()
{
    delete_tree(root / L".update");
    // The launcher this one replaced: it may still be on its way out.
    std::error_code ec;
#ifdef _WIN32
    fs::path old = exe_path(); old += L".old";
    if (!fs::exists(old, ec)) return;
    std::thread([old] {
        for (int i = 0; i < 40; i++) {
            if (DeleteFileW(old.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return;
            Sleep(250);
        }
    }).detach();
#elif defined(__APPLE__)
    // install_release sets the whole .app aside as <app>.old beside it: only that, when it
    // still holds the launcher program, goes as a folder. Anything else of that name (and a
    // stray <program>.old inside Contents/MacOS) is removed only if it's a file or empty.
    fs::path old_app = app_bundle_path(); old_app += L".old";
    if (is_old_launcher_app(old_app)) fs::remove_all(old_app, ec);
    else fs::remove(old_app, ec);
    fs::path old = exe_path(); old += L".old";
    fs::remove(old, ec);
#else
    fs::path old = exe_path(); old += L".old";
    fs::remove(old, ec);   // nothing holds a replaced program open here
#endif
}

std::string Store::download_release(const ReleaseInfo& rel, Progress* p)
{
    if (rel.url.empty() || !release_download_ok(rel.url)) return "This release has no launcher .zip to install.";
    const fs::path dir = root / L".update";
    delete_tree(dir);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) return "Could not write to this folder (" + u8(root) + "): " + ec.message();
    const uint64_t room = free_space(root);
    if (rel.size && room && room < rel.size * 4) {
        delete_tree(dir);
        return "Not enough free space: the update needs about " + format_size(rel.size * 4) + " on this drive, and " + format_size(room) + " is free.";
    }
    const fs::path part = dir / L"release.zip.part", zip = dir / L"release.zip";
    p->set_line("Downloading " + rel.asset);
    p->done = 0; p->total = rel.size;
    int status = 0;
    std::string r = http_get(rel.url, nullptr, &part, p, &status);
    if (!r.empty()) {
        delete_tree(dir);
        if (r == "cancelled") return r;
        return status == 0 || r == "the download broke off" ? "The download did not finish. Check your internet connection and try again. Nothing was changed." :
               "The download failed: " + r + ". Nothing was changed.";
    }
    const uint64_t got = fs::file_size(part, ec);
    if (rel.size && got != rel.size) {
        delete_tree(dir);
        return "The download did not finish or is the wrong size (" + format_size(got) + ", should be " + format_size(rel.size) + "). Try again. Nothing was changed.";
    }
    if (rel.sha256.size() == 64) {
        p->set_line("Checking the download");
        p->done = 0; p->total = got;
        const std::string have = sha256_file(part, p);
        if (p->cancel) { delete_tree(dir); return "cancelled"; }
        if (have != rel.sha256) { delete_tree(dir); return "The download does not match GitHub's checksum. Nothing was changed."; }
    }
    fs::rename(part, zip, ec);
    if (ec) { delete_tree(dir); return "Could not keep the download: " + ec.message(); }
    return {};
}

// Which part of a release a zip entry is, under the folder it is packed in (or none): the
// launcher exe, README.txt, mods\<id>\..., builds\vNN\... and the other games' builds: Into the
// Nexus's nexus\builds\vNN\... (since 1.0.1), Tools of Destruction's tod\builds (1.4) and Quest
// for Booty's qfb\builds (after 1.4). Everything else -- a data\, game\, backups\ or launcher.ini by mistake
// among it -- is never even unpacked. (1.0.0 took no nexus\ part: a 1.0.0 launcher updating to
// 1.0.1 leaves Into the Nexus as it was, and 1.0.1 offers the release again to finish it --
// app.cpp nexus_behind.)
static bool build_folder_part(const std::string& n, size_t at)   /* n[at..] = "vNN/..." */
{
    if (n.size() <= at || n[at] != 'v') return false;
    const size_t e = n.find('/', at + 1);
    const size_t digits_end = n.find_first_not_of("0123456789", at + 1);
    // builds/vNN/ or (A Crack in Time's update 1.20) builds/vNN-u120/
    return e != std::string::npos && digits_end > at + 1 &&
        (digits_end == e || (digits_end + 5 == e && n.compare(digits_end, 5, "-u120") == 0));
}
static bool release_part(const std::string& rel_name)
{
    const std::string n = lower(rel_name);
    if (n == "readme.txt") return true;
#ifdef __APPLE__
    // The macOS launcher is a bundle: everything under RaCACiT Launcher.app/.
    if (n.rfind(lower(narrow(RACIT_LAUNCHER_FILE)) + "/", 0) == 0) return true;
#endif
    if (n.find('/') == std::string::npos) return n.size() > 4 && n.compare(n.size() - 4, 4, ".exe") == 0 && n.find("launcher") != std::string::npos;
    if (n.rfind("mods/", 0) == 0) return n.size() > 5 && n.find('/', 5) != std::string::npos;
    if (n.rfind("builds/", 0) == 0) return build_folder_part(n, 7);
    if (n.rfind("nexus/builds/", 0) == 0) return build_folder_part(n, 13);
    if (n.rfind("tod/builds/", 0) == 0) return build_folder_part(n, 11);   // Tools of Destruction, from 1.4
    if (n.rfind("qfb/builds/", 0) == 0) return build_folder_part(n, 11);   // Quest for Booty, from the release after 1.4
    return false;
}
#ifdef __APPLE__
static const wchar_t* const kNexusProgram = L"RaCNexus";
#else
static const wchar_t* const kNexusProgram = L"RaCNexus.exe";
#endif
static const wchar_t* const kTodProgram = L"tod.exe";   // Windows only
static const wchar_t* const kQfbProgram = L"qfb_NPUA80145.exe";   // Quest for Booty: the USA release's (main); also qfb_BCES00301.exe
static const wchar_t* const kQfbProgramEU = L"qfb_BCES00301.exe";   // test builds 1-2 had only the European disc's

/* Keep a game's newest build folder (top) and the one before it; delete older ones. */
static void keep_two_builds(const fs::path& builds, int top, const wchar_t* program)
{
    std::error_code ec;
    std::vector<std::pair<int, fs::path>> nb;
    for (auto& d : fs::directory_iterator(builds, ec)) {
        const std::string n = u8(d.path().filename());
        if (!d.is_directory(ec) || n.size() < 2 || n[0] != 'v' || !fs::exists(d.path() / program, ec)) continue;
        const int v = atoi(n.c_str() + 1);
        if (v > 0) nb.push_back({ v, d.path() });
    }
    int before = 0;
    for (const auto& b : nb) if (b.first < top) before = std::max(before, b.first);
    for (const auto& b : nb) if (b.first != top && b.first != before) delete_tree(b.second);
}

static bool looks_like_program(const fs::path& p)
{
    const std::string h = read_text(p, 4);
    return looks_like_program_head(reinterpret_cast<const unsigned char*>(h.data()), h.size());
}

std::string Store::install_release(const ReleaseInfo& rel, Progress* p, std::string* summary, bool* restart)
{
    *restart = false;
    std::error_code ec;
    const fs::path dir = root / L".update", zip = dir / L"release.zip", fresh = dir / L"new", aside = dir / L"old";
    auto stop = [&](const std::string& why) { delete_tree(dir); return why; };
    const fs::path nexus_builds = root / L"nexus" / L"builds", tod_builds = root / kTodProfile.folder / L"builds",
                   qfb_builds = root / kQfbProfile.folder / L"builds";
    auto game_running = [&] { return process_running_under(builds_dir()) || process_running_under(nexus_builds) ||
                                     process_running_under(tod_builds) || process_running_under(qfb_builds); };
    if (game_running()) return stop("The game is running. Close it, then install the update.");

    // 1. Unpack beside everything.
    p->set_line("Reading the release");
    std::vector<ZipEntry> all;
    std::string r = zip_list(zip, &all);
    if (!r.empty()) return stop("The release could not be read: " + r + ". Nothing was changed.");
    std::string base;   // the folder everything is packed in, if any
    auto is_main = [](const std::string& s) {
        const std::string n = lower(s);
        if (n.rfind("builds/", 0) == 0 || n.rfind("nexus/builds/", 0) == 0 || n.rfind("tod/builds/", 0) == 0 ||
            n.rfind("qfb/builds/", 0) == 0) return true;
#ifdef __APPLE__
        if (n.rfind(lower(narrow(RACIT_LAUNCHER_FILE)) + "/", 0) == 0) return true;
#endif
        return s.find('/') == std::string::npos && release_part(s) && n != "readme.txt";
    };
    for (const auto& e : all) {
        if (is_main(e.name)) { base.clear(); break; }
        const size_t s = e.name.find('/');
        if (s != std::string::npos && is_main(e.name.substr(s + 1))) { base = e.name.substr(0, s + 1); break; }
    }
    uint64_t need = 0;
    std::vector<std::pair<ZipEntry, std::string>> take;
    for (const auto& e : all) {
        if (e.is_dir || e.name.rfind(base, 0) != 0) continue;
        const std::string n = e.name.substr(base.size());
        if (release_part(n)) { take.push_back({ e, n }); need += e.size; }
    }
    const uint64_t room = free_space(root);
    if (room && room < need + (64u << 20)) return stop("Not enough free space: unpacking needs " + format_size(need) + " on this drive, and " + format_size(room) + " is free.");
    p->done = 0; p->total = need;
    for (const auto& t : take) {
        p->set_line("Unpacking " + t.second);
        r = zip_unpack_entry(zip, t.first, fresh / widen(t.second), p);
        if (r == "cancelled") return stop(r);
        if (!r.empty()) return stop("The release could not be unpacked: " + r + ". Nothing was changed.");
    }

    // 2. What came out: a build, a launcher, or it is not a release.
    p->total = 0; p->set_line("Checking the release");
    std::vector<fs::path> new_builds;
    int top_build = 0;
    for (auto& d : fs::directory_iterator(fresh / L"builds", ec)) {
        const int v = atoi(u8(d.path().filename()).c_str() + 1);
        if (!d.is_directory(ec) || v <= 0) continue;
        new_builds.push_back(d.path());
        top_build = std::max(top_build, v);
    }
    for (const auto& b : new_builds)
        if (!looks_like_program(b / RACIT_GAME_EXE) && !looks_like_program(b / L"RaCACiT_BCES00511.exe")) return stop("The release's build " + u8(b.filename()) + " has no game program. Nothing was changed.");
    std::vector<fs::path> new_nexus;
    int top_nexus = 0;
    for (auto& d : fs::directory_iterator(fresh / L"nexus" / L"builds", ec)) {
        const int v = atoi(u8(d.path().filename()).c_str() + 1);
        if (!d.is_directory(ec) || v <= 0) continue;
        if (!looks_like_program(d.path() / kNexusProgram)) return stop("The release's Into the Nexus build " + u8(d.path().filename()) + " has no game program. Nothing was changed.");
        new_nexus.push_back(d.path());
        top_nexus = std::max(top_nexus, v);
    }
    std::vector<fs::path> new_tod;   // Tools of Destruction (Windows releases from 1.4)
    int top_tod = 0;
    for (auto& d : fs::directory_iterator(fresh / L"tod" / L"builds", ec)) {
        const int v = atoi(u8(d.path().filename()).c_str() + 1);
        if (!d.is_directory(ec) || v <= 0) continue;
        if (!looks_like_program(d.path() / kTodProgram)) return stop("The release's Tools of Destruction build " + u8(d.path().filename()) + " has no game program. Nothing was changed.");
        new_tod.push_back(d.path());
        top_tod = std::max(top_tod, v);
    }
    std::vector<fs::path> new_qfb;   // Quest for Booty (Windows)
    int top_qfb = 0;
    for (auto& d : fs::directory_iterator(fresh / L"qfb" / L"builds", ec)) {
        const int v = atoi(u8(d.path().filename()).c_str() + 1);
        if (!d.is_directory(ec) || v <= 0) continue;
        if (!looks_like_program(d.path() / kQfbProgram) && !looks_like_program(d.path() / kQfbProgramEU)) return stop("The release's Quest for Booty build " + u8(d.path().filename()) + " has no game program. Nothing was changed.");
        new_qfb.push_back(d.path());
        top_qfb = std::max(top_qfb, v);
    }
    fs::path new_launcher;
#ifdef __APPLE__
    // The launcher is the .app; its program is Contents/MacOS/RaCACiT Launcher.
    auto program_of = [](const fs::path& app) { return app / L"Contents" / L"MacOS" / L"RaCACiT Launcher"; };
    if (fs::is_directory(fresh / RACIT_LAUNCHER_FILE, ec)) new_launcher = fresh / RACIT_LAUNCHER_FILE;
    if (new_builds.empty() && new_nexus.empty() && new_tod.empty() && new_qfb.empty() && new_launcher.empty()) return stop("That release holds no game build and no launcher. Nothing was changed.");
    const fs::path self = app_bundle_path().parent_path() == root ? app_bundle_path() : root / RACIT_LAUNCHER_FILE;
    if (!new_launcher.empty()) {
        if (!looks_like_program(program_of(new_launcher))) return stop("The release's launcher is not a program. Nothing was changed.");
        const int code = run_argv({ u8(program_of(new_launcher)), "--self-test" }, fresh, &p->cancel);
#else
    for (auto& f : fs::directory_iterator(fresh, ec))
        if (f.is_regular_file(ec) && lower(u8(f.path().extension())) == ".exe") new_launcher = f.path();
    if (new_builds.empty() && new_nexus.empty() && new_tod.empty() && new_qfb.empty() && new_launcher.empty()) return stop("That release holds no game build and no launcher. Nothing was changed.");
    // The launcher in the zip must at least start on this PC before it replaces this one.
    const fs::path self = exe_path().parent_path() == root ? exe_path() : root / RACIT_LAUNCHER_FILE;
    if (!new_launcher.empty() && sha256_file(new_launcher) == sha256_file(self)) new_launcher.clear();   // the same one
    if (!new_launcher.empty()) {
        if (!looks_like_program(new_launcher)) return stop("The release's launcher is not a program. Nothing was changed.");
        const int code = run_hidden(L"\"" + new_launcher.wstring() + L"\" --self-test", fresh, &p->cancel);
#endif
        if (p->cancel) return stop("cancelled");
        if (code != 0) return stop("The release's new launcher did not start on this PC (" + std::to_string(code) + "). Nothing was changed.");
    }

    // 3. The saves, first. No backup, no update.
    if (p->cancel) return stop("cancelled");
    if (game_running()) return stop("The game is running. Close it, then install the update.");
    p->set_line("Backing up your saves");
    fs::path made;
    r = backup_saves("before-update", &made);
    if (!r.empty()) return stop("Backing up your saves failed, so nothing was installed: " + r);
    // Into the Nexus's saves too: its build is replaced as well (until 1.3.1 only A Crack in Time's
    // were backed up). Its folder exists once the launcher has started (app.cpp makes its store).
    if (prof == &kRacitProfile && fs::is_directory(root / kNexusProfile.folder, ec)) {
        Store nx(root / kNexusProfile.folder, &kNexusProfile);
        r = nx.backup_saves("before-update", nullptr);
        if (!r.empty()) return stop("Backing up your Into the Nexus saves failed, so nothing was installed: " + r);
    }
    if (prof == &kRacitProfile && !new_tod.empty() && fs::is_directory(root / kTodProfile.folder, ec)) {
        Store td(root / kTodProfile.folder, &kTodProfile);
        r = td.backup_saves("before-update", nullptr);
        if (!r.empty()) return stop("Backing up your Tools of Destruction saves failed, so nothing was installed: " + r);
    }
    if (prof == &kRacitProfile && !new_qfb.empty() && fs::is_directory(root / kQfbProfile.folder, ec)) {
        Store qb(root / kQfbProfile.folder, &kQfbProfile);
        r = qb.backup_saves("before-update", nullptr);
        if (!r.empty()) return stop("Backing up your Quest for Booty saves failed, so nothing was installed: " + r);
    }

    // 4. The swap: each piece renamed in, its old copy kept until all are in. Past here Cancel does nothing.
    p->set_line("Installing");
    fs::create_directories(aside, ec);
    struct Moved { fs::path dst, old; };
    std::vector<Moved> moved;
    int nth = 0;
    auto undo = [&] {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
            std::error_code e2;
            delete_tree(it->dst);
            if (!it->old.empty()) fs::rename(it->old, it->dst, e2);
        }
    };
    auto put = [&](const fs::path& from, const fs::path& dst, fs::path old = {}) -> bool {
        std::error_code e2;
        const bool had = fs::exists(dst, e2);
        if (had) {
            if (old.empty()) old = aside / std::to_wstring(nth++);
            fs::rename(dst, old, e2);
            if (e2) return false;
        }
        fs::create_directories(dst.parent_path(), e2);
        e2.clear();
        fs::rename(from, dst, e2);
        if (e2) { std::error_code e3; if (had) fs::rename(old, dst, e3); return false; }
        moved.push_back({ dst, had ? old : fs::path() });
        return true;
    };
    bool ok = true;
    for (const auto& b : new_builds) ok = ok && put(b, builds_dir() / b.filename());
    for (const auto& b : new_nexus) ok = ok && put(b, nexus_builds / b.filename());
    for (const auto& b : new_tod) ok = ok && put(b, tod_builds / b.filename());
    for (const auto& b : new_qfb) ok = ok && put(b, qfb_builds / b.filename());
    for (auto& m : fs::directory_iterator(fresh / L"mods", ec)) ok = ok && put(m.path(), mods_dir() / m.path().filename());
    if (fs::exists(fresh / L"README.txt", ec)) ok = ok && put(fresh / L"README.txt", root / L"README.txt");
    fs::path self_old = self; self_old += L".old";
    if (ok && !new_launcher.empty()) {
        // A running exe can be renamed but not deleted: this one goes aside beside itself, and the next
        // start deletes it. The new launcher takes its name, whatever the player calls it.
        // Only what an earlier update set aside: a file (Windows), or on macOS the old .app
        // bundle. A folder of any other kind that happens to have that name is left alone,
        // and the update then stops at the rename instead of deleting it.
        {
            std::error_code gone;
#ifdef __APPLE__
            if (is_old_launcher_app(self_old))
                fs::remove_all(self_old, gone);
            else
#endif
                fs::remove(self_old, gone);
        }
        ok = put(new_launcher, self, self_old);
    }
    if (!ok) {
        undo();
        return stop("A file could not be replaced (is something using this folder?), so your install was put back as it was.");
    }

    // 5. Keep the new build, the previous build, and the latest build for each disc and game version.
    if (top_build) {
        set_current(top_build);
        int before = 0;
        const auto installed = builds();
        for (const auto& b : installed) if (b.version < top_build) before = std::max(before, b.version);
        std::set<std::pair<std::string, bool>> has_newest;
        for (const auto& b : installed) {
            bool keep = b.version == top_build || b.version == before;
            for (const auto& disc : prof->discs) {
                if (fs::exists(b.dir / disc.exe, ec) && has_newest.emplace(disc.id, b.update120).second)
                    keep = true;
            }
            if (!keep) delete_tree(b.dir);
        }
    }
    // The other three games: Play starts the newest build; the one before stays.
    if (top_nexus) keep_two_builds(nexus_builds, top_nexus, kNexusProgram);
    if (top_tod) keep_two_builds(tod_builds, top_tod, kTodProgram);
    if (top_qfb) keep_two_builds(qfb_builds, top_qfb, kQfbProgram);
    write_text_atomic(builds_dir() / L"release.txt", rel.tag + "\r\n");
    *restart = !new_launcher.empty();
    std::string s = rel.name + " is installed.";
    if (top_build) s += " Play starts build v" + std::to_string(top_build) + ".";
    if (top_nexus) s += " Into the Nexus starts build v" + std::to_string(top_nexus) + ".";
    if (top_tod) s += " Tools of Destruction starts build v" + std::to_string(top_tod) + ".";
    if (top_qfb) s += " Quest for Booty starts build v" + std::to_string(top_qfb) + ".";
    s += " Your saves, settings, shader caches and game were left as they were";
    s += made.empty() ? "." : "; a save backup was made first (" + u8(made.filename()) + ").";
    if (summary) *summary = s;
    delete_tree(dir);
    return {};
}

// ---- mods ------------------------------------------------------------------------------
static std::string sanitize_id(const std::string& s)
{
    std::string o;
    for (char c : s) o += (isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-') ? c : '_';
    return o.empty() ? "mod" : o;
}

std::vector<ModInfo> Store::mods() const
{
    std::vector<ModInfo> out;
    std::error_code ec;
    for (auto& d : fs::directory_iterator(mods_dir(), ec)) {
        if (!d.is_directory(ec)) continue;
        const std::string n = u8(d.path().filename());
        if (n.empty() || n[0] == '.') continue;
        ModInfo m; m.dir = d.path(); m.id = n; m.name = n;
        const fs::path j = d.path() / L"mod.json";
        if (fs::exists(j, ec)) {
            Json js; std::string err;
            if (json_parse(read_text(j, 1 << 16), &js, &err)) {
                m.name = js.str("name", n); m.version = js.str("version"); m.author = js.str("author");
                m.description = js.str("description");
                // "code": "my_mod.dll": a code mod (game/racit_mod.h), a DLL inside the mod's folder.
                std::string code = js.str("code");
                // A LunaSDK manifest names no "code": its module is "module",
                // or <guid>.sprx, the PS3 file as on RPCS3 (a <guid>.dll built for Windows goes first).
                m.guid = js.str("guid");
                if (code.empty() && !m.guid.empty()) {
                    const bool ui = js["ui"].type == Json::Obj;
                    code = js.str("module");
                    if (code.empty() && fs::is_regular_file(d.path() / widen(m.guid + ".dll"), ec)) code = m.guid + ".dll";
                    if (code.empty() && !ui) code = m.guid + ".sprx";
                    if (code.empty()) m.problem = "It only changes the game's menus (LunaSDK \"ui\"), which does not work here yet.";
                    else if (ui) m.note = "Its changes to the game's menus (LunaSDK \"ui\") do not work here yet. Its code runs.";
                    // Raw addresses fit one executable only; LunaSDK's own loader refuses the rest too.
                    if (js["unsafe"].b && lower(js.str("eboot_sha1")) != "5953bee08ed282fe1ecd3a37bb2faad93c52c263")
                        m.problem = "It uses fixed addresses of another version of the game (LunaSDK \"unsafe\"), so it cannot run here.";
                    for (const Json& v : js["dependencies"].a) {   // "guid" or "guid:versions" (the versions are not checked)
                        const std::string need = trim(v.s.substr(0, v.s.find(':')));
                        if (!need.empty() && need != m.guid) m.needs.push_back(need);
                    }
                }
                if (!code.empty() && m.problem.empty()) {
                    const fs::path cp = (d.path() / widen(code)).lexically_normal();
                    const std::wstring rel = cp.lexically_relative(d.path()).wstring();
                    const std::string ext = lower(u8(cp.extension()));
                    const bool ps3 = ext == ".sprx" || ext == ".prx";
                    if (rel.empty() || rel.rfind(L"..", 0) == 0 || (ext != ".dll" && !ps3))
                        m.problem = "mod.json must name a .dll or .sprx inside the mod's folder.";
                    else if (!fs::is_regular_file(cp, ec))
                        m.problem = "mod.json names " + code + ", which is not in the mod's folder.";
                    else { m.code = cp; m.ps3 = ps3; }
                }
                // "settings": {"NAME": "value"}: game settings while the mod is on. Not the ones
                // the launcher sets itself (paths, log) -- those stay the launcher's.
                for (auto& kv : js["settings"].o) {
                    const Json& v = kv.second;
                    const std::string val = v.type == Json::Str ? v.s : v.type == Json::Bool ? (v.b ? "1" : "0")
                                          : v.type == Json::Num ? std::to_string((long long)v.n) : std::string();
                    if (!kv.first.empty() && !launcher_owned_key(kv.first) && !same_key(kv.first, "GAME")) m.settings.push_back({ kv.first, val });
                }
            } else m.problem = "mod.json is not valid JSON (" + err + ").";
        }
        m.has_files = fs::is_directory(d.path() / L"files", ec);
        if (m.problem.empty() && !m.has_files && m.settings.empty() && m.code.empty()) m.problem = "No files\\ folder, code or settings: nothing to change.";
        out.push_back(m);
    }
    for (auto& m : out)
        for (auto& need : m.needs)
            if (m.problem.empty() && std::none_of(out.begin(), out.end(), [&](const ModInfo& x) { return x.guid == need; }))
                m.problem = "It needs the mod \"" + need + "\", which is not installed.";
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return lower(a.name) < lower(b.name); });
    return out;
}

std::vector<std::string> Store::enabled_mods() const
{
    std::vector<std::string> l;
    const std::string s = settings.get("RACACIT_MODS_ENABLED");
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(',', i); if (j == std::string::npos) j = s.size();
        const std::string id = trim(s.substr(i, j - i));
        if (!id.empty()) l.push_back(id);
        i = j + 1;
    }
    return l;
}

void Store::set_enabled_mods(const std::vector<std::string>& ids)
{
    std::string s;
    for (auto& id : ids) { if (!s.empty()) s += ","; s += id; }
    settings.put("RACACIT_MODS_ENABLED", s);
    settings.save();
}

void Store::set_mod_enabled(const std::string& id, bool on)
{
    auto l = enabled_mods();
    l.erase(std::remove(l.begin(), l.end(), id), l.end());
    if (on) {
        l.insert(l.begin(), id);   // the newest turned on wins (as on Android)
        const auto all = mods();
        std::vector<std::string> todo{ id };   // and the mods it needs, below it
        for (size_t i = 0; i < todo.size(); i++)
            for (auto& m : all)
                if (m.id == todo[i])
                    for (auto& need : m.needs)
                        for (auto& x : all)
                            if (x.guid == need && std::find(l.begin(), l.end(), x.id) == l.end()) {
                                l.insert(std::find(l.begin(), l.end(), m.id) + 1, x.id);
                                todo.push_back(x.id);
                            }
    }
    set_enabled_mods(l);
}

std::vector<ModInfo> Store::code_mods_to_load(bool ps3) const
{
    const auto all = mods();
    std::vector<ModInfo> on, order;   // on: the lowest priority first, which is the game's load order
    for (auto& id : enabled_mods())
        for (auto& m : all)
            if (m.id == id && m.problem.empty() && !m.code.empty() && (ps3 || !m.ps3)) on.insert(on.begin(), m);
    // Take the first whose needs are all in, again and again; what is left has a need that is off, or a circle.
    for (bool more = true; more; ) {
        more = false;
        for (auto it = on.begin(); it != on.end(); ++it) {
            const bool ready = std::all_of(it->needs.begin(), it->needs.end(), [&](const std::string& n) {
                return std::any_of(order.begin(), order.end(), [&](const ModInfo& x) { return x.guid == n; }); });
            if (!ready) continue;
            order.push_back(*it); on.erase(it); more = true;
            break;
        }
    }
    std::reverse(order.begin(), order.end());
    return order;
}

void Store::move_mod(const std::string& id, int dir)
{
    auto l = enabled_mods();
    auto it = std::find(l.begin(), l.end(), id);
    if (it == l.end()) return;
    const long i = it - l.begin(), j = i + dir;
    if (j < 0 || j >= (long)l.size()) return;
    std::swap(l[i], l[j]);
    set_enabled_mods(l);
}

std::string Store::install_mod_folder(const fs::path& dir, std::string* id_out)
{
    std::error_code ec;
    std::string id = u8(dir.filename());
    if (fs::exists(dir / L"mod.json", ec)) {
        Json js; std::string err;
        if (!json_parse(read_text(dir / L"mod.json", 1 << 16), &js, &err)) return "mod.json is not valid JSON (" + err + ").";
        id = js.str("id", js.str("guid", id));
    }
    id = sanitize_id(id);
    const fs::path dst = mods_dir() / widen(id);
    if (fs::exists(dst, ec) && fs::equivalent(dst, dir, ec)) { if (id_out) *id_out = id; return {}; }
    delete_tree(dst);
    Progress p;
    std::string r = copy_tree(dir, dst, &p);
    if (!r.empty()) return r;
    if (id_out) *id_out = id;
    return {};
}

std::string Store::install_mod_zip(const fs::path& zip, std::string* id_out)
{
    const fs::path tmp = mods_dir() / L".incoming";
    delete_tree(tmp);
    std::string r = zip_extract(zip, tmp);
    if (!r.empty()) { delete_tree(tmp); return r; }
    std::error_code ec;
    fs::path src = tmp;
    auto is_mod = [&](const fs::path& p) { return fs::exists(p / L"mod.json", ec) || fs::is_directory(p / L"files", ec); };
    // The mod may sit in folders of its own: "name\\", or LunaSDK's USRDIR\\mods\\<guid>\\.
    for (int depth = 0; depth < 6 && !is_mod(src); depth++) {
        std::vector<fs::path> kids;
        for (auto& d : fs::directory_iterator(src, ec)) if (d.is_directory(ec)) kids.push_back(d.path());
        if (kids.size() > 1) {
            delete_tree(tmp);
            return "The .zip holds more than one folder and no mod.json beside them. Unpack it and install each mod's folder.";
        }
        if (kids.empty()) break;
        src = kids[0];
    }
    if (!is_mod(src)) { delete_tree(tmp); return "There is no mod in this .zip (no mod.json and no files folder)."; }
    std::string id = src == tmp ? sanitize_id(u8(zip.stem())) : u8(src.filename());
    if (fs::exists(src / L"mod.json", ec)) {
        Json js; std::string err;
        if (!json_parse(read_text(src / L"mod.json", 1 << 16), &js, &err)) { delete_tree(tmp); return "mod.json is not valid JSON (" + err + ")."; }
        id = js.str("id", js.str("guid", id));
    }
    id = sanitize_id(id);
    const fs::path dst = mods_dir() / widen(id);
    delete_tree(dst);
    fs::rename(src, dst, ec);
    if (ec) { Progress p; r = copy_tree(src, dst, &p); if (!r.empty()) { delete_tree(tmp); return r; } }
    delete_tree(tmp);
    if (id_out) *id_out = id;
    return {};
}

std::string Store::remove_mod(const std::string& id)
{
    set_mod_enabled(id, false);
    return delete_tree(mods_dir() / widen(id)) ? std::string() : "Could not delete the mod's folder.";
}

// ---- saves -----------------------------------------------------------------------------
std::vector<fs::path> Store::save_slots() const
{
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto& d : fs::directory_iterator(saves(), ec))   // this store's game, as in builds()
        if (d.is_directory(ec) && is_save_folder_of(*prof, u8(d.path().filename()))) out.push_back(d.path());
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<fs::path> Store::backup_list() const
{
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto& f : fs::directory_iterator(backups(), ec)) {
        const std::string n = u8(f.path().filename());
        if (n.rfind("saves-", 0) != 0) continue;
        if ((f.is_regular_file(ec) && f.path().extension() == L".zip") || f.is_directory(ec)) out.push_back(f.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string Store::backup_saves(const std::string& why, fs::path* made)
{
    if (made) made->clear();
    if (save_slots().empty()) return {};
    const std::string stem = "saves-" + stamp_now() + "-" + why;
    fs::path got = backups() / widen(stem + ".zip");
    std::string r = zip_create(saves(), got);
    if (!r.empty()) {
        /* tar.exe missing (older or trimmed Windows), or failing on the path:
         * the save folders copied as they are instead. On Play this failure
         * used to stop the game from starting at all (GitHub #5). Listed,
         * restored and pruned like a zip. */
        std::error_code ec; fs::remove(got, ec);
        got = backups() / widen(stem);
        Progress p;
        const std::string r2 = copy_tree(saves(), got, &p);
        if (!r2.empty()) { delete_tree(got); return r + "; a plain copy failed too: " + r2; }
    }
    if (made) *made = got;
    const int keep = std::max(1, atoi(ini.get("keep_backups", "8").c_str()));
    auto all = backup_list();
    for (size_t i = 0; i + keep < all.size(); i++) delete_tree(all[i]);
    return {};
}

std::string Store::export_saves(const fs::path& zip)
{
    if (save_slots().empty()) return "There are no saves yet.";
    return zip_create(saves(), zip);
}

static std::vector<fs::path> find_slots(const fs::path& dir)
{
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
        if (it->is_directory(ec) && is_save_folder(u8(it->path().filename()))) { out.push_back(it->path()); it.disable_recursion_pending(); }
    }
    return out;
}

std::string Store::import_saves(const fs::path& zip)
{
    std::error_code dec;
    if (fs::is_directory(zip, dec)) {               /* a folder backup (tar.exe failed when it was made) */
        const auto slots = find_slots(zip);
        if (slots.empty()) return std::string("No ") + g_prof->name + " saves in that backup.";
        std::string r = backup_saves("before-import", nullptr);
        if (!r.empty()) return "Backing up the current saves failed: " + r;
        fs::create_directories(saves(), dec);
        for (auto& s : slots) {
            const fs::path dst = saves() / s.filename();
            delete_tree(dst);
            Progress p;
            r = copy_tree(s, dst, &p);
            if (!r.empty()) return r;
        }
        return {};
    }
    const fs::path tmp = data() / L".save-import";
    delete_tree(tmp);
    std::string r = zip_extract(zip, tmp);
    if (!r.empty()) { delete_tree(tmp); return r; }
    const auto slots = find_slots(tmp);
    if (slots.empty()) { delete_tree(tmp); return std::string("No ") + g_prof->name + " saves in that zip."; }
    r = backup_saves("before-import", nullptr);
    if (!r.empty()) { delete_tree(tmp); return "Backing up the current saves failed: " + r; }
    std::error_code ec;
    fs::create_directories(saves(), ec);
    for (auto& s : slots) {
        const fs::path dst = saves() / s.filename();
        delete_tree(dst);
        fs::rename(s, dst, ec);
        if (ec) { Progress p; r = copy_tree(s, dst, &p); if (!r.empty()) { delete_tree(tmp); return r; } }
    }
    delete_tree(tmp);
    return {};
}

std::string Store::restore_backup(const fs::path& zip) { return import_saves(zip); }

// ---- logs -----------------------------------------------------------------------------
void Store::rotate_log()
{
    std::error_code ec;
    if (!fs::exists(log(), ec) || fs::file_size(log(), ec) == 0) return;
    fs::create_directories(logs(), ec);
    fs::rename(log(), logs() / widen("log-" + stamp_now() + ".txt"), ec);
    auto all = old_logs();
    const int keep = std::max(1, atoi(ini.get("keep_logs", "10").c_str()));
    for (size_t i = keep; i < all.size(); i++) fs::remove(all[i], ec);
}

std::vector<fs::path> Store::old_logs() const
{
    std::vector<fs::path> out;
    std::error_code ec;
    for (auto& f : fs::directory_iterator(logs(), ec))
        if (f.is_regular_file(ec) && f.path().extension() == L".txt") out.push_back(f.path());
    std::sort(out.rbegin(), out.rend());
    return out;
}

// ---- shader caches ------------------------------------------------------------------------
// Each build ships the caches it was played with, in the formats the game writes:
// shadercache.bin (translated shaders: "RSXSPV01", then records { u64 k1, u64 k2, u32 words,
// u32 words ^ 0x5350565A, u32 spirv[words] }) and pipelinelist.bin (the pipeline variants
// seen: "RSXPLS01", u32 record size, u32 0, then records of that size). They were copied into
// data\cache only when it had none, so a player who started on an older build never got a
// newer build's caches: every area compiled its shaders again during play, build after build.
// A build's entries are merged once, tracked separately for the disc and update variants. The
// game itself drops the oldest when a file outgrows its cap. pipelinecache.bin is the
// graphics driver's own: copied only when there is none.
namespace {
const char kSpvMagic[8] = { 'R', 'S', 'X', 'S', 'P', 'V', '0', '1' };
const char kPlistMagic[8] = { 'R', 'S', 'X', 'P', 'L', 'S', '0', '1' };

struct SpvRec { uint64_t a, b, off; uint32_t n; };   // words at off + 24

// The whole records of a shader cache, as the game reads it (it stops at the first bad one);
// *end = where the last one ends. false: not a shader cache.
bool spv_records(const fs::path& p, std::vector<SpvRec>* out, uint64_t* end)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(p, ec);
    std::ifstream f(p, std::ios::binary);
    char m[8];
    if (ec || !f.read(m, 8) || memcmp(m, kSpvMagic, 8)) return false;
    uint64_t off = 8;
    unsigned char h[24];
    while (off + 24 <= size && f.read((char*)h, 24)) {
        SpvRec r; uint32_t check;
        memcpy(&r.a, h, 8); memcpy(&r.b, h + 8, 8); memcpy(&r.n, h + 16, 4); memcpy(&check, h + 20, 4);
        if (check != (r.n ^ 0x5350565Au) || r.n == 0 || r.n > (64u << 20) / 4u || off + 24 + (uint64_t)r.n * 4 > size) break;
        r.off = off;
        out->push_back(r);
        off += 24 + (uint64_t)r.n * 4;
        if (!f.seekg((std::streamoff)off)) break;
    }
    *end = off;
    return true;
}

// The records of `from` that `to` lacks, appended to it. false: nothing could be merged.
bool merge_shader_cache(const fs::path& from, const fs::path& to)
{
    std::vector<SpvRec> src, dst;
    uint64_t src_end = 0, dst_end = 0;
    if (!spv_records(from, &src, &src_end)) return false;
    std::error_code ec;
    if (!spv_records(to, &dst, &dst_end)) return fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    // A torn tail (the game killed mid-write) would hide everything after it: cut it first.
    if (fs::file_size(to, ec) != dst_end) { fs::resize_file(to, dst_end, ec); if (ec) return false; }
    std::set<std::pair<uint64_t, uint64_t>> have;
    for (const SpvRec& r : dst) have.insert({ r.a, r.b });
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::app);
    std::vector<char> buf;
    for (const SpvRec& r : src) {
        if (!have.insert({ r.a, r.b }).second) continue;
        buf.resize(24 + (size_t)r.n * 4);
        if (!in.seekg((std::streamoff)r.off) || !in.read(buf.data(), (std::streamsize)buf.size())) return false;
        if (!out.write(buf.data(), (std::streamsize)buf.size())) return false;
    }
    out.close();
    return (bool)out;
}

bool merge_pipeline_list(const fs::path& from, const fs::path& to)
{
    const std::string s = read_text(from, 1u << 28), d = read_text(to, 1u << 28);
    auto rec_size = [](const std::string& t) -> uint32_t {
        if (t.size() < 16 || memcmp(t.data(), kPlistMagic, 8)) return 0;
        uint32_t n; memcpy(&n, t.data() + 8, 4); return n;
    };
    const uint32_t rs = rec_size(s);
    if (!rs) return false;
    std::error_code ec;
    // Another record layout: the game would start a new list over this one anyway.
    if (rec_size(d) != rs) return fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    const size_t whole = (d.size() - 16) / rs;
    if (16 + whole * rs != d.size()) { fs::resize_file(to, 16 + whole * rs, ec); if (ec) return false; }   // a torn tail
    std::unordered_set<std::string> have;
    for (size_t i = 0; i < whole; i++) have.insert(d.substr(16 + i * rs, rs));
    std::ofstream out(to, std::ios::binary | std::ios::app);
    for (size_t i = 0; 16 + (i + 1) * rs <= s.size(); i++) {
        std::string r = s.substr(16 + i * rs, rs);
        if (have.insert(r).second && !out.write(r.data(), (std::streamsize)rs)) return false;
    }
    out.close();
    return (bool)out;
}
}  // namespace

void Store::seed_caches(const BuildInfo& b)
{
    std::error_code ec;
    const fs::path mark = cache() / (b.update120 ? L"seeded-u120.txt" : L"seeded-disc.txt");
    const bool merged = atoi(trim(read_text(mark, 64)).c_str()) == b.version;
    bool ok = true;
    bool found_seed = false;
    for (const wchar_t* cf : { L"shadercache.bin", L"pipelinecache.bin", L"pipelinelist.bin" }) {
        const fs::path from = b.dir / cf, to = cache() / cf;
        if (!fs::exists(from, ec)) { if (ec) ok = false; continue; }
        found_seed = true;
        if (!fs::exists(to, ec)) {
            if (ec || !fs::copy_file(from, to, ec)) ok = false;
            continue;
        }
        if (merged) continue;
        if (!wcscmp(cf, L"shadercache.bin")) ok = merge_shader_cache(from, to) && ok;
        else if (!wcscmp(cf, L"pipelinelist.bin")) ok = merge_pipeline_list(from, to) && ok;
    }
    if (!merged && found_seed && ok) write_text_atomic(mark, std::to_string(b.version) + "\r\n");
}

// ---- shaders: the prepare's files in data\cache ---------------------------------------------
static std::map<std::string, std::string> key_values(const fs::path& p)
{
    std::map<std::string, std::string> m;
    const std::string t = read_text(p, 1u << 16);
    size_t a = 0;
    while (a < t.size()) {
        size_t e = t.find('\n', a); if (e == std::string::npos) e = t.size();
        const std::string line = t.substr(a, e - a);
        const size_t eq = line.find('=');
        if (eq != std::string::npos && eq > 0) m[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
        a = e + 1;
    }
    return m;
}

int Store::shader_variants() const
{
    // pipelinelist.bin: "RSXPLS01", u32 record size, u32 version, then records of that size.
    std::error_code ec;
    const fs::path p = cache() / L"pipelinelist.bin";
    const uint64_t size = fs::file_size(p, ec);
    if (ec || size < 16) return 0;
    std::ifstream f(p, std::ios::binary);
    unsigned char h[16];
    if (!f.read((char*)h, 16) || memcmp(h, kPlistMagic, 8)) return 0;
    uint32_t rec; memcpy(&rec, h + 8, 4);
    return rec ? (int)((size - 16) / rec) : 0;
}

std::map<std::string, std::string> Store::shader_stamp() const { return key_values(cache() / L"shaders.stamp"); }
std::map<std::string, std::string> Store::shader_state() const { return key_values(cache() / L"shaders.state"); }
std::string Store::shader_build_tag() const
{
    const std::string title_id = game().title_id;
    return build_for(plays_update(title_id), title_id).shader_tag();
}

int Store::shader_status() const
{
    if (shader_variants() == 0) return SH_NONE;
    const auto stamp = shader_stamp(), state = shader_state();
    if (stamp.empty()) return SH_NEVER;
    const auto drv = state.find("driver"), sdrv = stamp.find("driver");
    const auto cs = state.find("cache");
    if ((cs != state.end() && cs->second == "refused") ||
        (drv != state.end() && (sdrv == stamp.end() || drv->second != sdrv->second))) return SH_DRIVER;
    const auto b = stamp.find("build");
    if (b == stamp.end() || b->second != shader_build_tag()) return SH_BUILD;
    return SH_READY;
}

bool Store::shader_progress(int out[5]) const
{
    const std::string t = read_text(cache() / L"shaders.progress", 256);
    return sscanf(t.c_str(), "%d %d %d %d %d", &out[0], &out[1], &out[2], &out[3], &out[4]) == 5;
}

// ---- launch -----------------------------------------------------------------------------
// Whether a game program has a feature: game/benchmark.cpp keeps a marker text in it.
static bool program_has(const fs::path& exe, const std::string& marker)
{
    std::ifstream f(exe, std::ios::binary);
    if (!f) return false;
    std::string buf(1 << 20, 0), carry;
    while (f) {
        f.read(&buf[0], (std::streamsize)buf.size());
        const std::string chunk = carry + buf.substr(0, (size_t)f.gcount());
        if (chunk.find(marker) != std::string::npos) return true;
        carry = chunk.size() >= marker.size() ? chunk.substr(chunk.size() - marker.size() + 1) : chunk;
    }
    return false;
}

// PS3 modules (LunaSDK .sprx, game/luna_sprx.cpp): the program writes this text to log.txt when it
// loads one (game/mods.cpp racit_mods_load), and older programs do not hold it. The European
// disc's program loads no code mods.
bool Store::runs_ps3_mods() const
{
    const GameInfo g = game();
    if (g.title_id != "BCUS98124") return false;
    const std::string gb = lower(trim(settings.get("RACACIT_GAME_BUILD")));
    const bool compat = gb == "compat" || (gb != "standard" && !cpu_has_avx2());
    const BuildInfo b = build_for(plays_update(g.title_id), g.title_id);
    if (!b.version) return false;
    const fs::path exe = b.dir / game_program(g.title_id, compat);
    std::error_code ec;
    const auto when = fs::last_write_time(exe, ec);
    if (ec) return false;
    static fs::path seen; static fs::file_time_type seen_when; static bool has;   // 230 MB: read once
    if (seen != exe || seen_when != when) { has = program_has(exe, "(LunaSDK, PS3 module)"); seen = exe; seen_when = when; }
    return has;
}
static std::wstring fwd(const fs::path& p) { std::wstring s = p.wstring(); for (auto& c : s) if (c == L'\\') c = L'/'; return s; }

std::string Store::launch(void** process, bool prepare, bool benchmark)
{
    *process = nullptr;
    reload();
    const GameInfo g = game();
    if (!g.ok) return "The game is not ready: " + g.status + (g.fix.empty() ? std::string() : ". " + g.fix);
    const bool u120 = plays_update(g.title_id);
    const BuildInfo b = build_for(u120, g.title_id);
    if (!b.version) return "No build installed: reinstall the launcher.";
    if (prof == &kTodProfile) return launch_tod(g, b, process, prepare, benchmark);
    if (prof == &kQfbProfile) return launch_qfb(g, b, process, prepare, benchmark);
    std::error_code ec;
    fs::create_directories(hdd(), ec); fs::create_directories(cache(), ec);
    if (u120) { const std::string r = prepare_update_hdd(); if (!r.empty()) return "Could not set up update 1.20: " + r; }
    const fs::path eboot = u120 ? update_elf() : g.root / L"PS3_GAME" / L"USRDIR" / L"EBOOT.elf";
    seed_caches(b);   // a prepare too: a new build's shipped pipelines are then built as well
    // A benchmark plays from a copy of the saves (game/benchmark.cpp): nothing to back up.
    if (!prepare && !benchmark && ini.get("backup_on_play", "1") != "0") {
        /* A backup that cannot be made must not keep the game from starting
         * (GitHub #5: "backup save failed, game won't open"); the reason goes
         * to logs\backup_failed.txt. */
        const std::string r = backup_saves("play", nullptr);
        if (!r.empty()) {
            std::ofstream f(logs() / L"backup_failed.txt", std::ios::binary | std::ios::app);
            if (f) f << stamp_now() << "  backup on Play failed: " << r << "\r\n";
        }
    }
    if (!prepare) rotate_log();

    std::map<std::wstring, std::wstring> set;
    {   // settings.txt as environment (the game's own reading of it does the same)
        std::string k, v; bool c;
        for (const auto& l : settings.lines)
            if (line_key(l, &k, &v, &c) && !c && !same_key(k, "GAME") && !launcher_owned_key(k)) set[widen(k)] = widen(v);
    }
    {   // Enabled mods' "settings", over settings.txt; the first in the list wins.
        const auto all = mods(); const auto en = enabled_mods();
        for (auto id = en.rbegin(); id != en.rend(); ++id)
            for (auto& m : all)
                if (m.id == *id && m.problem.empty())
                    for (auto& kv : m.settings) {
                        for (auto it = set.begin(); it != set.end(); )
                            it = _wcsicmp(it->first.c_str(), widen(kv.first).c_str()) == 0 ? set.erase(it) : std::next(it);
                        set[widen(kv.first)] = widen(kv.second);
                    }
    }
    set[L"RACACIT_SETTINGS_FILE"] = settings.path.wstring();
    set[L"PS3_VFS_ROOT"] = g.root.wstring();
    set[L"PS3_HDD0_ROOT"] = (u120 ? hdd_update() : hdd()).wstring();
    set[L"PS3_HDD0_HOME_ROOT"] = u120 ? (hdd() / L"home").wstring() : L"";
    set[L"PS3_UPDATE_PARAM_SFO"] = u120 ? (hdd_update() / L"game" / L"BCUS98124" / L"PARAM.SFO").wstring() : L"";
    set[L"RSX_SHADER_CACHE"] = (cache() / L"shadercache.bin").wstring();
    set[L"RSX_PIPELINE_CACHE"] = (cache() / L"pipelinecache.bin").wstring();
    set[L"RSX_PIPELINE_LIST"] = (cache() / L"pipelinelist.bin").wstring();
    set[L"RACACIT_LOG_FILE"] = (prepare ? prepare_log() : log()).wstring();
    if (prepare) {
        set[L"RACACIT_PREPARE"] = L"1";
        set[L"RACACIT_PREPARE_TAG"] = widen(b.shader_tag());
        fs::remove(cache() / L"shaders.progress", ec);
    }
    set[L"RACACIT_LAUNCHER"] = L"1";
    if (g_prof == &kRacitProfile && _wtoi(set[L"RACACIT_FPS_CAP"].c_str()) > 60 && set[L"RACACIT_VBLANK_HZ"].empty())
        set[L"RACACIT_VBLANK_HZ"] = set[L"RACACIT_FPS_CAP"];   // above 60 the display beat follows the limit
    // English is the setting's empty value, and then the game's runtime took the language of Windows (public #229: a German
    // PC played in German). The other languages go through RACACIT_LANGUAGE, which stands above this.
    if (g_prof == &kRacitProfile && set[L"PS3_LANG"].empty()) set[L"PS3_LANG"] = L"en";
    if (benchmark) {
        // Each run its own result file, so a second game window never overwrites the
        // one this launch shows.
        bench_result_ = data() / (L"benchmark-" + std::to_wstring((unsigned long long)
            std::chrono::system_clock::now().time_since_epoch().count()) + L".txt");
        set[L"RACACIT_BENCHMARK"] = L"1";
        set[L"RACACIT_BENCHMARK_RESULT"] = bench_result_.wstring();
    }
    set[L"RACIT_GAME_VERSION"] = widen(g_launcher_version);   // code mods' racit_api.game_version
    std::wstring modlist;
    const auto all = mods();
    for (auto& id : enabled_mods())
        for (auto& m : all)
            if (m.id == id && m.problem.empty() && m.has_files) { if (!modlist.empty()) modlist += L";"; modlist += fwd(m.dir / L"files"); }
    if (!modlist.empty()) set[L"RACACIT_MODS"] = modlist;
    // Code mods, highest priority first: id|dll or .sprx;... (the game loads them the other way round,
    // so the first one's hooks wrap the rest). RACACIT_CODE_MODS_OFF=1 (settings.txt) is safe mode.
    std::wstring codelist;
    for (auto& m : code_mods_to_load(runs_ps3_mods())) { if (!codelist.empty()) codelist += L";"; codelist += widen(m.id) + L"|" + fwd(m.code); }
    if (!codelist.empty()) set[L"RACACIT_CODE_MODS"] = codelist;

#ifdef __APPLE__
    if (prepare) return "Preparing shaders is not available on this system yet.";
    return launch_mac(b, eboot, set, process, benchmark);
#else
    std::wstring env;
    if (wchar_t* cur = GetEnvironmentStringsW()) {
        for (wchar_t* e = cur; *e; e += wcslen(e) + 1) {
            const wchar_t* eq = wcschr(e + 1, L'=');
            const std::wstring k = eq ? std::wstring(e, (size_t)(eq - e)) : std::wstring(e);
            bool ours = false;
            for (auto& kv : set) if (_wcsicmp(kv.first.c_str(), k.c_str()) == 0) ours = true;
            if (!ours) { env += e; env += L'\0'; }
        }
        FreeEnvironmentStringsW(cur);
    }
    for (auto& kv : set) { env += kv.first + L"=" + kv.second; env += L'\0'; }
    env += L'\0';

    // RACACIT_GAME_BUILD (Settings > Performance > Game build): "standard", "compat", or
    // unset = by this processor. The program is the disc's own (game_program): the
    // older-processor one sits beside the standard one in the same folder.
    const std::string gb = lower(trim(settings.get("RACACIT_GAME_BUILD")));
    const bool compat = gb == "compat" || (gb != "standard" && !cpu_has_avx2());
    const std::string prog = narrow(game_program(g.title_id, compat));
    const fs::path exe = b.dir / game_program(g.title_id, compat);
    if (!compat && !fs::exists(exe, ec))
        return "Build v" + std::to_string(b.version) + " has no program for this disc (" + g.title_id + ": " + prog + ").";
    if (const GameDisc* gd = disc_of(g.title_id); compat && gd && !gd->compat_exe)
        return "This PC's processor has no AVX2, and " + std::string(g_prof->name) + " has no version for older processors yet.";
    if (compat && !fs::exists(exe, ec))
        return gb == "compat"
            ? "Build v" + std::to_string(b.version) + " has no older-processor version (" + prog + "). "
              "Set Settings > Performance > Game build to Automatic or Standard."
            : "This PC's processor has no AVX2, and build v" + std::to_string(b.version) + " has no version for "
              "older processors (" + prog + "). Install a release that includes one.";
    if (benchmark) {
        if (!program_has(exe, "RACIT-FEATURE:benchmark-2"))
            return "Build v" + std::to_string(b.version) + " has no benchmark mode, and would play from your own saves. "
                   "Install the latest release to run the benchmark.";
        fs::remove(benchmark_result(), ec);   // a result from an earlier run is never shown as this one
    }
    std::wstring cl = L"\"" + exe.wstring() + L"\" \"" + eboot.wstring() + L"\"";
    // An older build writes log.txt beside itself: clear the last one so a stale
    // file is never taken for this session's.
    if (!prepare) {
        fs::remove(b.dir / L"log.txt", ec);
        launched_dir = b.dir;
    }
    STARTUPINFOW si{}; si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    // The prepare uses every core: below normal, so the PC stays usable while it runs.
    const DWORD flags = CREATE_UNICODE_ENVIRONMENT | (prepare ? BELOW_NORMAL_PRIORITY_CLASS : 0);
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, FALSE, flags, env.data(),
                        b.dir.c_str(), &si, &pi))
        return "Could not start " + u8(exe) + " (error " + std::to_string(GetLastError()) + ").";
    CloseHandle(pi.hThread);
    *process = pi.hProcess;
    return {};
#endif
}

// Tools of Destruction (tod.exe). It runs in data\, where its relative folders go (trophies in
// gamedata\trophies, crash reports in log\); its settings file is data\tod.ini (TOD_INI; the first start copies
// the build's tod.default.ini or tod.ini), its mods folder data\mods (TOD_MODS_DIR), its pipeline
// cache data\cache (RSX_PSO_CACHE_DIR). The player's game folder is only read: the PS3 hard drive
// is data\dev_hdd0 (PS3_HDD0_ROOT; the game's installed data and level streams go there and to
// data\cache\level_streams), the saves data\dev_hdd0\home\00000001\savedata (PS3_SAVEDATA_ROOT),
// as for the other games. Its output (stdout and stderr) is data\log.txt.
static fs::path tod_qfb_program(const BuildInfo& b, const std::string& id, std::string* why);
std::string Store::playable_elf(const BuildInfo& b, const std::string& title_id, fs::path* elf) const
{
    int other = -1;
    elf_mismatch(*prof, *elf, title_id, &other);
    const GameDisc* disc = disc_of(title_id);
    if (other < 0 || !disc) return {};
    const auto& o = kOtherPrograms[other];
    const fs::path made = cache() / o.made;
    if (sha256_file(made) != disc->elf_sha256) {   // checked at every start: about 0.03 s
        const std::string patch = read_text(b.dir / o.patch);
        ElfPatch head;
        std::string out, r;
        if (!elf_patch_head(patch, &head) || head.from != o.sha256 || head.to != disc->elf_sha256) r = "it is not the one for this disc and build";
        else r = elf_patch_apply(read_text(*elf), patch, &out);
        if (!r.empty()) return "Your disc is " + std::string(o.name) + ", and the patch this build plays it with cannot be used (" +
                               narrow(o.patch) + "): " + r + ". Reinstall the launcher.";
        std::error_code ec;
        if (!write_text_atomic(made, out)) return "Could not write " + u8(made) + ". Is the drive full?";
        if (sha256_file(made) != disc->elf_sha256) {
            fs::remove(made, ec);
            return "The program made from your EBOOT.elf (" + std::string(o.name) + ") is not right, so the game was not started. Reinstall the launcher.";
        }
    }
    *elf = made;
    return {};
}

std::string Store::launch_tod(const GameInfo& g, const BuildInfo& b, void** process, bool prepare, bool benchmark)
{
#ifndef _WIN32
    (void)g; (void)b; (void)process; (void)prepare; (void)benchmark;
    return "Tools of Destruction runs on Windows only.";
#else
    if (prepare) return "Tools of Destruction builds its shaders itself, before it plays (shaders\\pipemap.bin in its build).";
    if (benchmark) return "Tools of Destruction has no benchmark mode.";
    std::error_code ec;
    std::string why;
    const fs::path exe = tod_qfb_program(b, g.title_id, &why);
    if (!why.empty()) return why;
    fs::path eboot = g.root / L"PS3_GAME" / L"USRDIR" / L"EBOOT.elf";
    const std::string bad = playable_elf(b, g.title_id, &eboot);
    if (!bad.empty()) return bad;
    for (const fs::path& d : { hdd(), saves(), cache(), tod_mods(), data() / L"log" }) fs::create_directories(d, ec);
    if (!fs::exists(tod_ini(), ec))
        for (const wchar_t* n : { L"tod.default.ini", L"tod.ini" })
            if (fs::exists(b.dir / n, ec) && fs::copy_file(b.dir / n, tod_ini(), ec)) break;
    if (ini.get("backup_on_play", "1") != "0") {   // as for the other games: never keeps the game from starting
        const std::string r = backup_saves("play", nullptr);
        if (!r.empty()) {
            std::ofstream f(logs() / L"backup_failed.txt", std::ios::binary | std::ios::app);
            if (f) f << stamp_now() << "  backup on Play failed: " << r << "\r\n";
        }
    }
    rotate_log();
    fs::remove(b.dir / L"teleport_pid.txt", ec);   // a restart's note from an earlier session (app.cpp tod_successor)
    launched_dir = b.dir;

    std::map<std::wstring, std::wstring> set;
    set[L"PS3_VFS_ROOT"] = g.root.wstring();
    // Relative to data\ (the folder it runs in): its cellGame keeps host paths in 128-byte buffers
    // (CELL_GAME_PATH_MAX), which a deep launcher folder would overflow (Into the Nexus had that).
    set[L"PS3_HDD0_ROOT"] = L"dev_hdd0";                                  // = hdd()
    set[L"PS3_SAVEDATA_ROOT"] = L"dev_hdd0/home/00000001/savedata";       // = saves()
    set[L"TOD_INI"] = tod_ini().wstring();
    set[L"TOD_MODS_DIR"] = tod_mods().wstring();
    set[L"TOD_LEVEL_STREAMS_DIR"] = L"cache/level_streams";
    set[L"RSX_PSO_CACHE_DIR"] = L"cache";
    set[L"TOD_UPDATE_CHECK"] = L"0";   // its upstream releases are for the European disc; the launcher updates it
    set[L"RACACIT_LAUNCHER"] = L"1";
    // The launcher's mods give their "settings" as for the other games (DualSense Plus: RACACIT_DUALSENSE_PLUS=1, also
    // from settings.txt); nothing else of settings.txt: the game's settings are tod.ini's, and the environment wins over it.
    set[L"RACACIT_DUALSENSE_PLUS"] = settings.get("RACACIT_DUALSENSE_PLUS") == "1" ? L"1" : L"0";
    {
        const auto all = mods(); const auto en = enabled_mods();
        for (auto id = en.rbegin(); id != en.rend(); ++id)
            for (auto& m : all)
                if (m.id == *id && m.problem.empty() && m.code.empty() && !m.has_files)
                    for (auto& kv : m.settings) {
                        for (auto it = set.begin(); it != set.end(); )
                            it = _wcsicmp(it->first.c_str(), widen(kv.first).c_str()) == 0 ? set.erase(it) : std::next(it);
                        set[widen(kv.first)] = widen(kv.second);
                    }
    }
    std::wstring env;
    if (wchar_t* cur = GetEnvironmentStringsW()) {
        for (wchar_t* e = cur; *e; e += wcslen(e) + 1) {
            const wchar_t* eq = wcschr(e + 1, L'=');
            const std::wstring k = eq ? std::wstring(e, (size_t)(eq - e)) : std::wstring(e);
            bool ours = false;
            for (auto& kv : set) if (_wcsicmp(kv.first.c_str(), k.c_str()) == 0) ours = true;
            if (!ours) { env += e; env += L'\0'; }
        }
        FreeEnvironmentStringsW(cur);
    }
    for (auto& kv : set) { env += kv.first + L"=" + kv.second; env += L'\0'; }
    env += L'\0';

    std::wstring cl = L"\"" + exe.wstring() + L"\" \"" + eboot.wstring() + L"\"";
    // stdout + stderr into data\log.txt: that one handle, and nothing else of the launcher's, is inherited.
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof sa; sa.bInheritHandle = TRUE;
    HANDLE lh = CreateFileW(log().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof si;
    std::vector<unsigned char> attr;
    BOOL inherit = FALSE;
    if (lh != INVALID_HANDLE_VALUE) {
        SIZE_T need = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &need);
        attr.resize(need);
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)attr.data();
        if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &need) &&
            UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &lh, sizeof lh, nullptr, nullptr)) {
            si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            si.StartupInfo.hStdInput = nullptr; si.StartupInfo.hStdOutput = lh; si.StartupInfo.hStdError = lh;
            inherit = TRUE;
        } else si.lpAttributeList = nullptr;
    }
    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | (si.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0);
    const BOOL ok = CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, inherit, flags, env.data(), data().c_str(),
                                   (STARTUPINFOW*)&si, &pi);
    const DWORD err = ok ? 0 : GetLastError();
    if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
    if (lh != INVALID_HANDLE_VALUE) CloseHandle(lh);
    if (!ok) return "Could not start " + u8(exe) + " (error " + std::to_string(err) + ").";
    // 2026-12-11: the launcher minimizes itself right after this, before the game has a window, so the game was not the
    // foreground process when its window came up and DXGI refused exclusive full screen (0x887A0022, owner's ToD run:
    // borderless at 165 Hz, 55 fps). The game may now bring its window to the front itself.
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    *process = pi.hProcess;
    return {};
#endif
}

// Quest for Booty (qfb_<title id>.exe, rac-qfb). It runs in data\ as Tools of Destruction does (the same runtime:
// relative PS3 paths, crash reports in log\), with the same PS3 hard drive and save folders as the other games and
// its pipeline cache in data\cache (RSX_PSO_CACHE_DIR). Its settings file is this game's data\settings.txt
// (QFB_INI): the game loads it into its environment at start, and RACiT's Settings menu in the game (F1) writes it,
// the same NAME=value lines the launcher's Settings screen edits. The mods give their "settings" as for the other
// games (DualSense Plus RACACIT_DUALSENSE_PLUS, Photo Mode RACACIT_PHOTO_MODE). Output (stdout and stderr) is
// data\log.txt.
// The program Play starts from a Tools of Destruction or Quest for Booty build: this processor's, by itself (Game
// build in Settings is A Crack in Time's). Without AVX2 that is the _compat one beside the standard one.
static fs::path tod_qfb_program(const BuildInfo& b, const std::string& id, std::string* why)
{
    std::error_code ec;
    const bool compat = !cpu_has_avx2();
    const fs::path exe = b.dir / game_program(id, compat);
    if (!fs::exists(exe, ec))
        *why = compat ? "This PC's processor has no AVX2, and build v" + std::to_string(b.version) + " has no version for older "
                        "processors (" + narrow(game_program(id, true)) + "). Install a release that includes one."
                      : "Build v" + std::to_string(b.version) + " has no " + narrow(game_program(id)) + " (the program for " + id + ").";
    return exe;
}

std::string Store::launch_qfb(const GameInfo& g, const BuildInfo& b, void** process, bool prepare, bool benchmark)
{
#ifndef _WIN32
    (void)g; (void)b; (void)process; (void)prepare; (void)benchmark;
    return "Quest for Booty runs on Windows only.";
#else
    if (prepare) return "Quest for Booty builds its shaders as it plays, and keeps them (data\\cache).";
    if (benchmark) return "Quest for Booty has no benchmark mode.";
    std::error_code ec;
    std::string why;
    const fs::path exe = tod_qfb_program(b, g.title_id, &why);
    if (!why.empty()) return why;
    for (const fs::path& d : { hdd(), saves(), cache(), data() / L"log" }) fs::create_directories(d, ec);
    if (ini.get("backup_on_play", "1") != "0") {   // as for the other games: never keeps the game from starting
        const std::string r = backup_saves("play", nullptr);
        if (!r.empty()) {
            std::ofstream f(logs() / L"backup_failed.txt", std::ios::binary | std::ios::app);
            if (f) f << stamp_now() << "  backup on Play failed: " << r << "\r\n";
        }
    }
    rotate_log();
    launched_dir = b.dir;

    std::map<std::wstring, std::wstring> set;
    // The disc: the folder holding PS3_GAME. The PlayStation Store release (USA, NPUA80145): its own folder, with
    // PARAM.SFO and USRDIR at its top (game_dir_of); the game serves it as /dev_hdd0/game/NPUA80145 (rac-qfb qfb_main.cpp).
    set[L"PS3_VFS_ROOT"] = g.root.wstring();
    // Relative to data\ (the folder it runs in), as for Tools of Destruction: cellGame keeps host paths in
    // 128-byte buffers, which a deep launcher folder would overflow.
    set[L"PS3_HDD0_ROOT"] = L"dev_hdd0";                                  // = hdd()
    set[L"PS3_SAVEDATA_ROOT"] = L"dev_hdd0/home/00000001/savedata";       // = saves()
    set[L"QFB_INI"] = settings.path.wstring();
    set[L"RACACIT_SETTINGS_FILE"] = settings.path.wstring();
    set[L"RSX_PSO_CACHE_DIR"] = L"cache";
    set[L"RACACIT_LAUNCHER"] = L"1";
    set[L"RACACIT_DUALSENSE_PLUS"] = settings.get("RACACIT_DUALSENSE_PLUS") == "1" ? L"1" : L"0";
    {
        const auto all = mods(); const auto en = enabled_mods();
        for (auto id = en.rbegin(); id != en.rend(); ++id)
            for (auto& m : all)
                if (m.id == *id && m.problem.empty() && m.code.empty() && !m.has_files)
                    for (auto& kv : m.settings) {
                        for (auto it = set.begin(); it != set.end(); )
                            it = _wcsicmp(it->first.c_str(), widen(kv.first).c_str()) == 0 ? set.erase(it) : std::next(it);
                        set[widen(kv.first)] = widen(kv.second);
                    }
    }
    std::wstring env;
    if (wchar_t* cur = GetEnvironmentStringsW()) {
        for (wchar_t* e = cur; *e; e += wcslen(e) + 1) {
            const wchar_t* eq = wcschr(e + 1, L'=');
            const std::wstring k = eq ? std::wstring(e, (size_t)(eq - e)) : std::wstring(e);
            bool ours = false;
            for (auto& kv : set) if (_wcsicmp(kv.first.c_str(), k.c_str()) == 0) ours = true;
            if (!ours) { env += e; env += L'\0'; }
        }
        FreeEnvironmentStringsW(cur);
    }
    for (auto& kv : set) { env += kv.first + L"=" + kv.second; env += L'\0'; }
    env += L'\0';

    const fs::path eboot = g.dir / L"USRDIR" / L"EBOOT.elf";
    std::wstring cl = L"\"" + exe.wstring() + L"\" \"" + eboot.wstring() + L"\"";
    // stdout + stderr into data\log.txt: that one handle, and nothing else of the launcher's, is inherited.
    SECURITY_ATTRIBUTES sa{}; sa.nLength = sizeof sa; sa.bInheritHandle = TRUE;
    HANDLE lh = CreateFileW(log().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof si;
    std::vector<unsigned char> attr;
    BOOL inherit = FALSE;
    if (lh != INVALID_HANDLE_VALUE) {
        SIZE_T need = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &need);
        attr.resize(need);
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)attr.data();
        if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &need) &&
            UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &lh, sizeof lh, nullptr, nullptr)) {
            si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            si.StartupInfo.hStdInput = nullptr; si.StartupInfo.hStdOutput = lh; si.StartupInfo.hStdError = lh;
            inherit = TRUE;
        } else si.lpAttributeList = nullptr;
    }
    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | (si.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0);
    const BOOL ok = CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, inherit, flags, env.data(), data().c_str(),
                                   (STARTUPINFOW*)&si, &pi);
    const DWORD err = ok ? 0 : GetLastError();
    if (si.lpAttributeList) DeleteProcThreadAttributeList(si.lpAttributeList);
    if (lh != INVALID_HANDLE_VALUE) CloseHandle(lh);
    if (!ok) return "Could not start " + u8(exe) + " (error " + std::to_string(err) + ").";
    AllowSetForegroundWindow(pi.dwProcessId);   // full screen needs the game in front (see launch_tod)
    CloseHandle(pi.hThread);
    *process = pi.hProcess;
    return {};
#endif
}

#ifdef __APPLE__
// The macOS build reads no settings.txt of its own and writes its output to stdout: the
// same environment as on Windows, the game folder named outright (PS3_VFS_ROOT), the
// Vulkan loader and MoltenVK beside the build (builds/vNN/lib, unless settings.txt names
// others), and stdout + stderr into data/log.txt.
std::string Store::launch_mac(const BuildInfo& b, const fs::path& eboot, std::map<std::wstring, std::wstring>& set, void** process, bool benchmark)
{
    std::error_code ec;
    auto ours = [&](const wchar_t* k) { for (auto& kv : set) if (_wcsicmp(kv.first.c_str(), k) == 0) return true; return false; };
    const fs::path lib = b.dir / L"lib";
    if (!ours(L"PS3RECOMP_VULKAN_LIBRARY") && fs::exists(lib / L"libvulkan.1.dylib", ec))
        set[L"PS3RECOMP_VULKAN_LIBRARY"] = (lib / L"libvulkan.1.dylib").wstring();
    if (!ours(L"VK_DRIVER_FILES") && fs::exists(lib / L"MoltenVK_icd.json", ec))
        set[L"VK_DRIVER_FILES"] = (lib / L"MoltenVK_icd.json").wstring();

    std::vector<std::string> env;
    for (char** e = environ; e && *e; e++) {
        const char* eq = strchr(*e + 1, '=');
        const std::wstring k = widen(eq ? std::string(*e, (size_t)(eq - *e)) : std::string(*e));
        bool mine = false;
        for (auto& kv : set) if (_wcsicmp(kv.first.c_str(), k.c_str()) == 0) mine = true;
        if (!mine) env.push_back(*e);
    }
    for (auto& kv : set) env.push_back(narrow(kv.first) + "=" + narrow(kv.second));

    const fs::path exe = b.dir / RACIT_GAME_EXE;
    if (benchmark) {   // as on Windows (launch)
        if (!program_has(exe, "RACIT-FEATURE:benchmark-2"))
            return "Build v" + std::to_string(b.version) + " has no benchmark mode, and would play from your own saves. "
                   "Install the latest release to run the benchmark.";
        fs::remove(benchmark_result(), ec);
    }
    fs::remove(b.dir / L"log.txt", ec);
    launched_dir = b.dir;
    clear_quarantine(b.dir);
    std::string why;
    ChildProcess* c = child_start({ u8(exe), u8(eboot) }, &env, b.dir, log(), &why);
    if (!c) return "Could not start " + u8(exe) + " (" + why + ").";
    *process = c;
    return {};
}
#endif

void Store::collect_log()
{
    std::error_code ec;
    if (launched_dir.empty()) return;
    const fs::path old = launched_dir / L"log.txt";
    if (fs::exists(old, ec) && fs::file_size(old, ec) > 0) {
        fs::remove(log(), ec);
        fs::rename(old, log(), ec);
        if (ec) fs::copy_file(old, log(), fs::copy_options::overwrite_existing, ec);
    }
    launched_dir.clear();
}
