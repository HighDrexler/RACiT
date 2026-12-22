// game/game_data_check.cpp: damaged game-data archives are removed, good ones and ones the
// disc doesn't have are kept, global_cached.psarc is left to menu_archive.cpp, a mod's copy
// wins over the disc's.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

std::string racit_game_data_copy_problem(const fs::path& copy, const fs::path& disc);
int racit_game_data_check_folder(const fs::path& usrdir, const fs::path& vfs_root, const std::string& title);

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// A PSARC-looking file: header with a table length of 4096, then bytes from a seed.
static std::vector<char> archive(size_t size, unsigned seed)
{
    std::vector<char> d(size);
    uint32_t x = seed * 2654435761u + 1;
    for (auto& c : d) { x = x * 1664525u + 1013904223u; c = (char)(x >> 24); }
    const char head[16] = { 'P', 'S', 'A', 'R', 0, 1, 0, 4, 'z', 'l', 'i', 'b', 0, 0, 0x10, 0 };
    std::copy(head, head + 16, d.begin());
    return d;
}

static void put(const fs::path& p, const std::vector<char>& d)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(d.data(), (std::streamsize)d.size());
}

int main()
{
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / ("racit_gdc_test_" + std::to_string(std::rand()));
    fs::remove_all(root, ec);
    const fs::path disc = root / "disc" / "PS3_GAME" / "USRDIR";
    const fs::path gd = root / "hdd0" / "game" / "BCUS98124" / "USRDIR";
    const size_t size = 3 * 1024 * 1024 + 123;
    const auto a = archive(size, 1), b = archive(size, 2);

    // good: the same bytes
    put(disc / "packed/levels/good/level_cached.psarc", a);
    put(gd / "packed/levels/good/level_cached.psarc", a);
    // cut: shorter
    put(disc / "packed/levels/cut/level_cached.psarc", a);
    put(gd / "packed/levels/cut/level_cached.psarc", std::vector<char>(a.begin(), a.begin() + size / 2));
    // header: same size, header zeroed (the Vela case: failed header check)
    auto h = a; std::fill(h.begin(), h.begin() + 32, 0);
    put(disc / "packed/levels/space_sector_2/level_cached.psarc", a);
    put(gd / "packed/levels/space_sector_2/level_cached.psarc", h);
    // table: one byte inside the table
    auto t = a; t[2000] ^= 1;
    put(disc / "packed/levels/table/level_cached.psarc", a);
    put(gd / "packed/levels/table/level_cached.psarc", t);
    // tail: the last 64 KB zeroed (the last piece)
    auto z = a; std::fill(z.end() - 65536, z.end(), 0);
    put(disc / "packed/levels/tail/level_uncached.psarc", a);
    put(gd / "packed/levels/tail/level_uncached.psarc", z);
    // only in the game data: kept
    put(gd / "packed/levels/extra/level_cached.psarc", b);
    // global_cached.psarc: not this check's, kept even when different
    put(disc / "packed/game/global_cached.psarc", a);
    put(gd / "packed/game/global_cached.psarc", b);
    // a mod's copy wins: the game data matches the mod, not the disc -> kept
    put(disc / "packed/levels/modded/level_cached.psarc", a);
    put(root / "mod" / "PS3_GAME" / "USRDIR" / "packed/levels/modded/level_cached.psarc", b);
    put(gd / "packed/levels/modded/level_cached.psarc", b);
    // not an archive name: ignored
    put(disc / "packed/levels/good/notes.dat", a);
    put(gd / "packed/levels/good/notes.dat", b);

    CHECK(racit_game_data_copy_problem(gd / "packed/levels/good/level_cached.psarc",
                                       disc / "packed/levels/good/level_cached.psarc").empty());
    CHECK(racit_game_data_copy_problem(gd / "packed/levels/space_sector_2/level_cached.psarc",
                                       disc / "packed/levels/space_sector_2/level_cached.psarc") ==
          "a different archive header");

    const std::string mods = "RACACIT_MODS=" + (root / "mod").string();
#ifdef _WIN32
    _putenv(mods.c_str());
#else
    putenv(const_cast<char*>(mods.c_str()));
#endif
    const int removed = racit_game_data_check_folder(gd, root / "disc", "BCUS98124");
    CHECK(removed == 4);
    CHECK(fs::exists(gd / "packed/levels/good/level_cached.psarc"));
    CHECK(!fs::exists(gd / "packed/levels/cut/level_cached.psarc"));
    CHECK(!fs::exists(gd / "packed/levels/space_sector_2/level_cached.psarc"));
    CHECK(!fs::exists(gd / "packed/levels/table/level_cached.psarc"));
    CHECK(!fs::exists(gd / "packed/levels/tail/level_uncached.psarc"));
    CHECK(fs::exists(gd / "packed/levels/extra/level_cached.psarc"));
    CHECK(fs::exists(gd / "packed/game/global_cached.psarc"));
    CHECK(fs::exists(gd / "packed/levels/modded/level_cached.psarc"));
    CHECK(fs::exists(gd / "packed/levels/good/notes.dat"));
    CHECK(fs::exists(disc / "packed/levels/space_sector_2/level_cached.psarc"));   // the disc is never touched

    // a second start removes nothing
    CHECK(racit_game_data_check_folder(gd, root / "disc", "BCUS98124") == 0);

    // a dump without PS3_GAME (USRDIR at the root)
    const fs::path bare = root / "bare";
    put(bare / "USRDIR" / "packed/levels/x/level_cached.psarc", a);
    const fs::path gd2 = root / "hdd0b" / "game" / "BCUS98124" / "USRDIR";
    put(gd2 / "packed/levels/x/level_cached.psarc", h);
    CHECK(racit_game_data_check_folder(gd2, bare, "BCUS98124") == 1);

    fs::remove_all(root, ec);
    std::printf(failures ? "%d failure(s)\n" : "game_data_check: all passed\n", failures);
    return failures ? 1 : 0;
}
