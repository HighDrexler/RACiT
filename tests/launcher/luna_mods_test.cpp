/* The launcher's handling of LunaSDK mods (launcher/src/store.cpp), without a window or a game.
 *   zig c++ -target x86_64-windows-gnu -std=c++17 -DUNICODE -D_UNICODE -Ilauncher/src tests/launcher/luna_mods_test.cpp
 *     launcher/src/store.cpp launcher/src/util.cpp launcher/src/iso.cpp <build.sh's -l flags> -o luna_mods_test.exe
 *   luna_mods_test.exe <an empty folder> <a mod's .zip laid out as USRDIR/mods/zip.mod/>
 */
#include <cstdio>
#include <fstream>
#include "store.h"
#include "util.h"
const char* g_launcher_version = "test";
static int bad;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static fs::path root;
static void mod(const std::string& id, const std::string& json, const char* file)
{
    const fs::path d = root / "mods" / id;
    fs::create_directories(d);
    std::ofstream(d / "mod.json", std::ios::binary) << json;
    if (file) std::ofstream(d / file, std::ios::binary) << "x";
}
static ModInfo get(const Store& s, const std::string& id) { for (auto& m : s.mods()) if (m.id == id) return m; return {}; }
static std::string order(const Store& s, bool ps3) { std::string o; for (auto& m : s.code_mods_to_load(ps3)) o += m.id + " "; return o; }
int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    root = argv[1];
    Store s(root);
    mod("me.mymod", "{ // a comment\n \"name\": \"My mod\", \"guid\": \"me.mymod\", \"version\": \"1.0.0\", \"api\": 3, /* two */\n"
                    " \"games\": [\"NPUA80966:[01.00,)\",], \"dependencies\": [\"me.lib:[1.0.0,2.0.0)\",],\n}", "me.mymod.sprx");
    mod("libfolder", "{\"name\": \"Lib\", \"guid\": \"me.lib\"}", "me.lib.sprx");
    mod("lonely", "{\"name\": \"Lonely\", \"guid\": \"lonely\", \"dependencies\": [\"not.here\"]}", "lonely.sprx");
    mod("menus", "{\"name\": \"Menus\", \"guid\": \"menus\", \"ui\": {\"version\": 1}}", nullptr);
    mod("both", "{\"name\": \"Both\", \"guid\": \"both\", \"module\": \"both.sprx\", \"ui\": {\"version\": 1}}", "both.sprx");
    mod("raw", "{\"name\": \"Raw\", \"guid\": \"raw\", \"unsafe\": true, \"eboot_sha1\": \"00\"}", "raw.sprx");
    mod("gone", "{\"name\": \"Gone\", \"guid\": \"gone\"}", nullptr);
    mod("out", "{\"name\": \"Out\", \"guid\": \"out\", \"module\": \"../both/both.sprx\"}", nullptr);
    mod("win", "{\"name\": \"Win\", \"guid\": \"win\"}", "win.dll");
    mod("plain", "{\"name\": \"Plain\", \"code\": \"p.dll\"}", "p.dll");
    mod("ring1", "{\"guid\": \"ring1\", \"dependencies\": [\"ring2\"]}", "ring1.sprx");
    mod("ring2", "{\"guid\": \"ring2\", \"dependencies\": [\"ring1\"]}", "ring2.sprx");
    mod("broken", "{\"guid\": ", nullptr);

    ModInfo m = get(s, "me.mymod");
    CHECK(m.problem.empty() && m.ps3 && m.name == "My mod" && m.needs == std::vector<std::string>{ "me.lib" });
    CHECK(get(s, "libfolder").problem.empty() && get(s, "libfolder").ps3);
    CHECK(get(s, "lonely").problem.find("not.here") != std::string::npos);
    CHECK(get(s, "menus").problem.find("menus") != std::string::npos);
    CHECK(get(s, "both").problem.empty() && !get(s, "both").note.empty());
    CHECK(get(s, "raw").problem.find("fixed addresses") != std::string::npos && get(s, "raw").code.empty());
    CHECK(get(s, "gone").problem.find("gone.sprx") != std::string::npos);
    CHECK(get(s, "out").problem.find("inside the mod") != std::string::npos);
    CHECK(get(s, "win").problem.empty() && !get(s, "win").ps3 && get(s, "plain").problem.empty() && !get(s, "plain").ps3);
    CHECK(get(s, "broken").problem.find("not valid JSON") != std::string::npos);

    /* On: what it needs comes with it. The list is loaded from its end. */
    s.set_mod_enabled("me.mymod", true);
    CHECK((s.enabled_mods() == std::vector<std::string>{ "me.mymod", "libfolder" }));
    s.set_mod_enabled("plain", true);
    CHECK(order(s, true) == "plain me.mymod libfolder ");
    CHECK(order(s, false) == "plain ");
    s.move_mod("libfolder", -1); s.move_mod("libfolder", -1);   /* the needed one on top: still loaded first */
    CHECK(s.enabled_mods()[0] == "libfolder" && order(s, true).find("me.mymod") < order(s, true).find("libfolder"));
    s.set_mod_enabled("libfolder", false);
    CHECK(order(s, true) == "plain ");
    s.set_mod_enabled("ring1", true);
    CHECK(s.enabled_mods().size() == 4 && order(s, true) == "plain ");
    CHECK(!s.runs_ps3_mods());   /* no game here */

    std::string id;
    const std::string r = s.install_mod_zip(argv[2], &id);
    CHECK(r.empty() && id == "zip.mod" && get(s, id).ps3 && get(s, id).problem.empty());
    if (!r.empty()) std::printf("%s\n", r.c_str());
    std::printf(bad ? "%d failure(s)\n" : "luna_mods: all checks passed\n", bad);
    return bad != 0;
}
