/* Damaged level archives in the game data: removed at each start, before the game runs.
 *
 * The game's game data install copies disc archives into /dev_hdd0/game/<title>/USRDIR/packed
 * (level_cached.psarc, level_uncached.psarc of each level, ...) and reads every later start
 * from there. It looks for the game data copy first and opens the disc's when there is none
 * (traced 2026-12-18: stat ENOENT on dev_hdd0, then open on dev_bdvd), so a copy that is
 * missing costs nothing. A damaged copy stays for good: a new dump doesn't touch it, the
 * launcher's "import from an older launcher" copies it along, and the 1.3 repair
 * (menu_archive.cpp) only looks at global_cached.psarc. A player stuck before the Vela Sector
 * (2026-12-18, three dumps tried) had a game-data space_sector_2/level_cached.psarc that
 * failed the game's header check ("fios open archive ... failed header check: err = -139"),
 * then the level loader read empty data during the arrival movie and the game froze.
 *
 * So each game-data .psarc under USRDIR/packed that the disc also has (the file the game would
 * see in its place: an enabled mod's copy, else the disc folder's) is compared with it: size,
 * the PSARC header and table, and 32 evenly spaced 64 KB pieces (about 2 MB a file; the whole
 * files would be several GB at every start). A copy that differs is deleted and the game
 * reads the disc's. Only in the disc title's own game data, and not with the 1.20 update,
 * whose files rightly differ from the disc's; global_cached.psarc is menu_archive.cpp's.
 * RACACIT_GAME_DATA_CHECK=0 turns it off.
 *
 * Android: games sit on SD cards too, where some 2,600 scattered reads at every start would be
 * felt. A copy found sound is noted (<hdd0>/racit_game_data_checked.txt: both files' size and
 * time), and only a new or changed one is read again. */
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// The game would see `rel` (relative to USRDIR) here: an enabled mod's copy first
// (RACACIT_MODS, first = highest priority), else the disc folder's PS3_GAME/USRDIR, or
// USRDIR in a dump without a PS3_GAME folder (ppu_fs.cpp host_path). Empty when none has it.
fs::path disc_file(const fs::path& vfs_root, const fs::path& rel)
{
    std::error_code ec;
    fs::path usrdir = vfs_root / "PS3_GAME" / "USRDIR";
    if (!fs::is_directory(usrdir, ec) && fs::is_directory(vfs_root / "USRDIR", ec)) usrdir = vfs_root / "USRDIR";
    const char* mods = std::getenv("RACACIT_MODS");
    for (int used = 0; mods && *mods && used < 16; ) {
        const char* sep = std::strchr(mods, ';');
        const std::string dir(mods, sep ? (size_t)(sep - mods) : std::strlen(mods));
        if (!dir.empty() && dir.size() < 512) {
            ++used;
            for (const fs::path& c : { fs::path(dir) / "PS3_GAME" / "USRDIR" / rel, fs::path(dir) / "USRDIR" / rel })
                if (fs::is_regular_file(c, ec)) return c;
        }
        if (!sep) break;
        mods = sep + 1;
    }
    const fs::path d = usrdir / rel;
    return fs::is_regular_file(d, ec) ? d : fs::path();
}

bool read_at(std::ifstream& f, uint64_t at, char* out, size_t n)
{
    f.clear();
    f.seekg((std::streamoff)at);
    f.read(out, (std::streamsize)n);
    return f.gcount() == (std::streamsize)n;
}

// One line a sound copy: "<rel>|<size> <time> <disc size> <disc time>".
std::string stamp_of(const fs::path& copy, const fs::path& disc)
{
    std::error_code ec;
    std::string s;
    for (const fs::path* p : { &copy, &disc }) {
        const uint64_t size = fs::file_size(*p, ec);
        if (ec) return std::string();
        const auto t = fs::last_write_time(*p, ec);
        if (ec) return std::string();
        s += std::to_string(size) + " " + std::to_string((long long)t.time_since_epoch().count()) + " ";
    }
    return s;
}
std::map<std::string, std::string> read_stamps(const fs::path& file)
{
    std::map<std::string, std::string> m;
    std::ifstream f(file);
    for (std::string line; std::getline(f, line); ) {
        const size_t bar = line.find('|');
        if (bar != std::string::npos) m[line.substr(0, bar)] = line.substr(bar + 1);
    }
    return m;
}

} // namespace

/* Why `copy` is not the same file as `disc`, or empty when it is as far as the check sees
 * (see the top of the file). Exposed for tests/game_data_check_test.cpp. */
std::string racit_game_data_copy_problem(const fs::path& copy, const fs::path& disc)
{
    std::error_code ec;
    const uint64_t size = fs::file_size(disc, ec);
    if (ec) return std::string();   // nothing to compare with: leave the copy alone
    const uint64_t have = fs::file_size(copy, ec);
    if (ec) return std::string();
    if (have != size)
        return std::to_string(have) + " bytes, the disc's " + std::to_string(size);
    std::ifstream a(disc, std::ios::binary), b(copy, std::ios::binary);
    if (!a) return std::string();
    if (!b) return "unreadable";
    // Header and table: 32 bytes, then the table length at byte 12 (big-endian), capped.
    char h[32];
    if (size < sizeof h || !read_at(a, 0, h, sizeof h)) return std::string();   // the disc's is no PSARC
    uint64_t table = ((uint64_t)(unsigned char)h[12] << 24) | ((uint64_t)(unsigned char)h[13] << 16) |
                     ((uint64_t)(unsigned char)h[14] << 8) | (uint64_t)(unsigned char)h[15];
    table = std::min<uint64_t>(std::max<uint64_t>(table, sizeof h), std::min<uint64_t>(size, 16u << 20));
    std::vector<char> p(1 << 20), q(1 << 20);
    for (uint64_t done = 0; done < table; ) {
        const size_t n = (size_t)std::min<uint64_t>(p.size(), table - done);
        if (!read_at(a, done, p.data(), n)) return std::string();
        if (!read_at(b, done, q.data(), n)) return "cut short";
        if (std::memcmp(p.data(), q.data(), n))
            return done == 0 && std::memcmp(p.data(), q.data(), std::min<size_t>(n, sizeof h))
                       ? "a different archive header" : "a different archive table";
        done += n;
    }
    // Evenly spaced pieces, the last one ending at the end of the file.
    const size_t piece = 64 * 1024;
    if (size > table) {
        const int pieces = 32;
        for (int i = 0; i < pieces; ++i) {
            const uint64_t span = size - table;
            const size_t n = (size_t)std::min<uint64_t>(piece, span);
            const uint64_t at = table + (span - n) * (uint64_t)i / (pieces - 1);
            if (!read_at(a, at, p.data(), n)) return std::string();
            if (!read_at(b, at, q.data(), n)) return "cut short";
            if (std::memcmp(p.data(), q.data(), n)) {
                char where[64];
                std::snprintf(where, sizeof where, "different bytes at 0x%llX", (unsigned long long)at);
                return where;
            }
        }
    }
    return std::string();
}

/* The check itself, for one title's game data folder (<hdd0>/game/<title>/USRDIR). Returns
 * how many copies it removed. */
int racit_game_data_check_folder(const fs::path& usrdir, const fs::path& vfs_root, const std::string& title,
                                 const fs::path& stamps = fs::path())
{
    std::error_code ec;
    const fs::path packed = usrdir / "packed";
    if (!fs::is_directory(packed, ec)) return 0;
    int removed = 0, checked = 0, known = 0;
    std::map<std::string, std::string> seen;
    if (!stamps.empty()) seen = read_stamps(stamps);
    bool new_stamps = false;
    for (auto it = fs::recursive_directory_iterator(packed, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe)) continue;
        const fs::path copy = it->path();
        std::string ext = copy.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (ext != ".psarc") continue;
        const fs::path rel = copy.lexically_relative(usrdir);
        if (rel.generic_string() == "packed/game/global_cached.psarc") continue;   // menu_archive.cpp's
        const fs::path disc = disc_file(vfs_root, rel);
        if (disc.empty()) continue;
        const std::string key = title + "/" + rel.generic_string();
        const std::string stamp = stamps.empty() ? std::string() : stamp_of(copy, disc);
        if (!stamp.empty()) {
            const auto s = seen.find(key);
            if (s != seen.end() && s->second == stamp) { ++known; continue; }
        }
        ++checked;
        const std::string why = racit_game_data_copy_problem(copy, disc);
        if (why.empty()) {
            if (!stamp.empty()) { seen[key] = stamp; new_stamps = true; }
            continue;
        }
        fs::remove(copy, fe);
        if (fe)
            std::printf("[game-data] %s game data: %s is damaged (%s) but couldn't be removed (%s); "
                        "delete it by hand: %s\n", title.c_str(), rel.generic_string().c_str(), why.c_str(),
                        fe.message().c_str(), copy.string().c_str());
        else {
            ++removed;
            std::printf("[game-data] %s game data: %s was damaged (%s); removed, the game reads the disc's\n",
                        title.c_str(), rel.generic_string().c_str(), why.c_str());
        }
    }
    if (new_stamps) {
        std::ofstream f(stamps, std::ios::trunc);
        for (const auto& s : seen) f << s.first << '|' << s.second << '\n';
    }
    if (checked)
        std::printf("[game-data] %s game data: %d archive%s checked against the disc (%d known), %d removed\n",
                    title.c_str(), checked, checked == 1 ? "" : "s", known, removed);
    return removed;
}

/* main.cpp, at each start, after the title id and before the game runs. */
void racit_game_data_check(const char* vfs_root, const char* title_id)
{
    const char* off = std::getenv("RACACIT_GAME_DATA_CHECK");
    if (off && !std::strcmp(off, "0")) return;
    const char* update = std::getenv("PS3_UPDATE_PARAM_SFO");
    if (update && *update) return;   // the 1.20 update's files differ from the disc's
    const char* hdd0 = std::getenv("PS3_HDD0_ROOT");
    if (!vfs_root || !*vfs_root || !hdd0 || !*hdd0 || !title_id || !*title_id) return;
    const fs::path usrdir = fs::path(hdd0) / "game" / title_id / "USRDIR";
    // The 1.20 update unpacked there by hand (its EBOOT.BIN; the game data install writes none):
    // its archives differ from the disc's, and are not ours to delete.
    std::error_code ec;
    if (fs::exists(usrdir / "EBOOT.BIN", ec)) return;
    racit_game_data_check_folder(usrdir, fs::path(vfs_root), title_id, fs::path(hdd0) / "racit_game_data_checked.txt");
}
