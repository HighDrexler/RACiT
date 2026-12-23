/*
 * Tools of Destruction on Android: what src/ui/tod_overlay.cpp (Direct3D 12 + ImGui, Windows only) does for the
 * rest of the port, without the overlay page itself.
 *
 *   - The save-slot picker and the game-style YES / NO boxes (tod_alert): Android dialogs over the game
 *     (TodActivity.pick), which the controller drives (A picks, B cancels) while the game keeps running.
 *   - The rows of the game's own Options page (src/ui/tod_settings_menu.cpp): environment, the renderer's globals,
 *     tod.ini -- applied on the walker thread at its window pump, as the Windows build applies them on the window
 *     thread (doing it on the guest thread froze the renderer there, menu107).
 *   - QUIT in the pause menu (back to the title screen) and on the main menu (back to the launcher).
 *   - The Windows-only extras answer "not here": no update check (the launcher updates the APK), no Discord, no
 *     photo mode, no logo capture (the launcher shows the title in its own lettering).
 */
#include <SDL2/SDL.h>
#include <jni.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "tod_android.h"
#include "settings.h"

extern "C" {
const char* tod_menu_text(int id);                         /* ui/tod_settings_menu.cpp */
int tod_no_level_yet(void);                                /* discord/discord_level.cpp */
void tod_fps_apply_live(const char* v);                    /* main.cpp (usr123) */
int rsx_vulkan_engine_pump_messages(void);                 /* rsx_vulkan_engine.c */
typedef int (*cellSaveData_pick_hook_t)(int is_save, int n, const char* const* names, const char* const* infos,
                                        int new_idx, int def_idx);
void cellSaveData_set_pick_hook(cellSaveData_pick_hook_t fn);   /* cellSaveData.c */
extern volatile int g_cellPad_input_block;                 /* cellPad.c: the guest reads an untouched pad */
extern volatile int g_rsx_aa_pending;                      /* rsx_draw_engine.c: taken at the window pump */
extern volatile int g_rsx_display_reload;                  /* rsx_draw_engine.c */
extern int g_rsx_aniso;                                    /* rsx_vulkan_engine.c (Android) */
}

/* ---- JNI: TodActivity's static methods ---- */

/* Modified UTF-8 for NewStringUTF: 4-byte sequences (outside the BMP) are dropped, everything else is kept. */
static jstring jstr(JNIEnv* env, const char* s)
{
    std::string o;
    for (const unsigned char* p = (const unsigned char*)(s ? s : ""); *p; ) {
        if (*p >= 0xF0) { p++; while ((*p & 0xC0) == 0x80) p++; continue; }
        o += (char)*p++;
    }
    return env->NewStringUTF(o.c_str());
}

/* TodActivity.pick(title, sub, names[], infos[], defIdx): blocks until the player answers. Index, -1 = cancel,
 * -2 = no dialog could be shown. */
static int java_pick(const char* title, const char* sub, int n, const char* const* names, const char* const* infos, int def_idx)
{
    JNIEnv* env = (JNIEnv*)SDL_AndroidGetJNIEnv();
    jobject act = env ? (jobject)SDL_AndroidGetActivity() : nullptr;
    if (!env || !act) return -2;
    int r = -2;
    jclass cls = env->GetObjectClass(act);
    jmethodID m = env->GetStaticMethodID(cls, "pick", "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[Ljava/lang/String;I)I");
    if (!m || env->ExceptionCheck()) env->ExceptionClear();
    else {
        jclass scls = env->FindClass("java/lang/String");
        jobjectArray jn = env->NewObjectArray(n, scls, nullptr), ji = env->NewObjectArray(n, scls, nullptr);
        for (int i = 0; i < n; i++) {
            jstring a = jstr(env, names[i]), b = jstr(env, infos ? infos[i] : "");
            env->SetObjectArrayElement(jn, i, a); env->SetObjectArrayElement(ji, i, b);
            env->DeleteLocalRef(a); env->DeleteLocalRef(b);
        }
        jstring jt = jstr(env, title), js = jstr(env, sub);
        r = env->CallStaticIntMethod(cls, m, jt, js, jn, ji, (jint)def_idx);
        if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); r = -2; }
        env->DeleteLocalRef(jt); env->DeleteLocalRef(js); env->DeleteLocalRef(jn); env->DeleteLocalRef(ji); env->DeleteLocalRef(scls);
    }
    env->DeleteLocalRef(cls);
    env->DeleteLocalRef(act);
    return r;
}

extern "C" void tod_android_leave(int relaunch)
{
    fprintf(stderr, "[android] %s\n", relaunch ? "restarting on the title screen" : "back to the launcher");
    JNIEnv* env = (JNIEnv*)SDL_AndroidGetJNIEnv();
    jobject act = env ? (jobject)SDL_AndroidGetActivity() : nullptr;
    if (env && act) {
        jclass cls = env->GetObjectClass(act);
        jmethodID m = env->GetStaticMethodID(cls, "leave", "(Z)V");
        if (m && !env->ExceptionCheck()) env->CallStaticVoidMethod(cls, m, (jboolean)(relaunch ? 1 : 0));
        if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
        env->DeleteLocalRef(cls);
        env->DeleteLocalRef(act);
    }
    tod_android_flush_log();
    usleep(250 * 1000);   /* the launcher's activity is on its way to the front */
    _exit(0);
}

/* ---- the save-slot picker and the YES / NO boxes ---- */

static std::atomic<int> s_dialog{0};

static int pick_hook(int is_save, int n, const char* const* names, const char* const* infos, int new_idx, int def_idx)
{
    /* The rows as the player reads them: when and what (the save's subtitle), the folder name under it. */
    std::vector<std::string> lines(n), subs(n);
    std::vector<const char*> pn(n), pi(n);
    for (int i = 0; i < n; i++) {
        if (i == new_idx) { lines[i] = "New save"; subs[i] = ""; }
        else { lines[i] = infos && infos[i] && infos[i][0] ? infos[i] : names[i]; subs[i] = names[i]; }
        pn[i] = lines[i].c_str(); pi[i] = subs[i].c_str();
    }
    const int prev = g_cellPad_input_block;
    g_cellPad_input_block = 1;
    s_dialog.fetch_add(1);
    const int r = java_pick(tod_menu_text(is_save ? 155 : 154), "", n, pn.data(), pi.data(), def_idx);
    s_dialog.fetch_sub(1);
    g_cellPad_input_block = prev;
    return r;
}

/* alert10: 1 YES, 0 NO / back, -2 when it could not be shown. Blocks the calling thread. */
extern "C" int tod_alert(const char* title, const char* sub)
{
    const char* names[2] = { tod_menu_text(152), tod_menu_text(153) };
    const char* infos[2] = { "", "" };
    fprintf(stderr, "[alert] %s\n", title ? title : "");
    const int prev = g_cellPad_input_block;
    g_cellPad_input_block = 1;
    s_dialog.fetch_add(1);
    const int r = java_pick(title ? title : "", sub ? sub : "", 2, names, infos, 0);
    s_dialog.fetch_sub(1);
    g_cellPad_input_block = prev;
    fprintf(stderr, "[alert] answer %s\n", r == 0 ? "yes" : r == -2 ? "not shown" : "no");
    return r == 0 ? 1 : r == -2 ? -2 : 0;
}

/* ---- QUIT ---- */

static std::string s_start_argv;   /* PS3_ARGV at start, for the restart */

/* As tod_overlay.cpp's quit_to_title: the title screen comes up (no -level, no -no_frontend, the logos skipped).
 * Android cannot start this process again from inside it: restart.env holds the new start's environment and the
 * launcher starts the game again once this process is gone (TodActivity.leave(true)). */
static void quit_to_title()
{
    std::string in = s_start_argv, out;
    std::vector<std::string> t; size_t pos = 0;
    while (pos <= in.size()) { size_t c = in.find(';', pos); if (c == std::string::npos) c = in.size(); t.push_back(in.substr(pos, c - pos)); pos = c + 1; }
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i].empty() || t[i] == "-no_frontend") continue;
        if (t[i] == "-level" || t[i] == "-capfps") { i++; continue; }
        out += (out.empty() ? "" : ";") + t[i];
    }
    if (out.find("-no_legal") == std::string::npos) out = out.empty() ? "-no_legal" : "-no_legal;" + out;
    const std::string path = std::string(tod_android_root()) + "/restart.env";
    if (FILE* f = fopen(path.c_str(), "w")) {
        fprintf(f, "PS3_ARGV=%s\nTOD_LUA_EXEC=\nTOD_WARP=\nTOD_OVERLAY_SCRIPT=\nTOD_OVERLAY_AUTO=\nTOD_QUIT_SCRIPT=\n", out.c_str());
        fclose(f);
    } else {
        fprintf(stderr, "[quit] could not write %s: the restart starts as the last one did\n", path.c_str());
    }
    fprintf(stderr, "[quit] back to the main menu: restarting (PS3_ARGV=%s)\n", out.c_str());
    tod_android_leave(1);
}

extern "C" void tod_restart_open(void)
{
    const bool in_level = !tod_no_level_yet();
    fprintf(stderr, "[restart] rows that need a restart were changed (%s)\n", in_level ? "in a level" : "main menu");
    if (tod_alert(tod_menu_text(151), in_level ? tod_menu_text(148) : NULL) == 1) quit_to_title();
}

extern "C" void tod_quit_open(void)
{
    fprintf(stderr, "[quit] QUIT picked in the pause menu: back-to-title box\n");
    if (tod_alert(tod_menu_text(149), tod_menu_text(148)) == 1) quit_to_title();
}

extern "C" void tod_exit_open(void)
{
    fprintf(stderr, "[quit] QUIT picked on the main menu\n");
    if (tod_alert(tod_menu_text(144), NULL) == 1) tod_android_leave(0);
}

/* ---- the Options page's rows ---- */

/* tod.ini: KEY = VALUE on the key's line (uncommenting "# KEY = ..."), or appended; a NULL value comments it out;
 * a value starting with '#' writes "# KEY = value" (the default). tod_overlay.cpp's write_ini. */
static void write_ini(const char* key_c, const char* value)
{
    const char* path = tod_settings_path();
    const std::string key = key_c;
    std::vector<std::string> lines;
    bool crlf = false;
    if (FILE* f = fopen(path, "rb")) {
        char buf[1024];
        while (fgets(buf, sizeof buf, f)) {
            std::string l(buf);
            if (l.size() >= 2 && l[l.size() - 2] == '\r') crlf = true;
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            lines.push_back(l);
        }
        fclose(f);
    }
    int hit = -1, commented = -1;
    for (size_t i = 0; i < lines.size(); i++) {
        const char* s = lines[i].c_str();
        while (*s == ' ' || *s == '\t') s++;
        const bool c = *s == '#';
        if (c) { s++; while (*s == ' ' || *s == '\t') s++; }
        if (strncmp(s, key.c_str(), key.size())) continue;
        const char* e = s + key.size();
        while (*e == ' ' || *e == '\t') e++;
        if (*e != '=') continue;
        if (!c) { hit = (int)i; break; }
        if (commented < 0) commented = (int)i;
    }
    const bool as_comment = value && value[0] == '#';
    const std::string line = !value ? "# " + key + " = " : as_comment ? "# " + key + " = " + (value + 1) : key + " = " + value;
    if (hit >= 0) {
        if (value) lines[hit] = line;
        else lines[hit] = "# " + lines[hit];
    } else if (value) {
        if (commented >= 0) lines[commented] = line;
        else if (!as_comment) lines.push_back(line);
    }
    if (FILE* f = fopen(path, "wb")) {
        for (const std::string& l : lines) fprintf(f, "%s%s", l.c_str(), crlf ? "\r\n" : "\n");
        fclose(f);
        fprintf(stderr, "[menu] saved %s\n", path);
    } else {
        fprintf(stderr, "[menu] could not write %s\n", path);
    }
}

extern "C" void tod_menu_apply_key_win(const char* key, const char* v)
{
    if (v && *v) setenv(key, v, 1); else unsetenv(key);
    bool display = false;
    if (!strcmp(key, "RSX_AA")) {
        g_rsx_aa_pending = !v ? 0 : !strcmp(v, "fxaa") ? 1 : !strcmp(v, "msaa2") ? 2 : !strcmp(v, "msaa4") ? 4 : !strcmp(v, "msaa8") ? 8 : 0;
        display = true;
    }
    if (!strcmp(key, "RSX_DISPLAY") || !strcmp(key, "RSX_VSYNC") || !strcmp(key, "RSX_SCALE") || !strcmp(key, "RSX_WINDOW")) display = true;
    if (!strcmp(key, "RSX_ANISO")) g_rsx_aniso = v ? atoi(v) : 16;
    if (!strcmp(key, "TOD_FPS")) tod_fps_apply_live(v);
    if (display) g_rsx_display_reload = 1;
    write_ini(key, v);
    fprintf(stderr, "[menu] %s = %s applied\n", key, v ? v : "(default)");
}

/* The guest thread posts; the walker applies at its pump (tod_android_pump). key and v are static strings (the
 * host's row table), as on Windows. */
static std::mutex s_keys_lock;
static std::vector<std::pair<const char*, const char*>> s_keys;

extern "C" void tod_menu_set_key(const char* key, const char* v)
{
    std::lock_guard<std::mutex> g(s_keys_lock);
    s_keys.emplace_back(key, v);
    fprintf(stderr, "[menu] %s = %s request posted to the walker\n", key, v ? v : "(default)");
}

extern "C" int tod_android_pump(void)
{
    std::vector<std::pair<const char*, const char*>> todo;
    { std::lock_guard<std::mutex> g(s_keys_lock); todo.swap(s_keys); }
    for (auto& kv : todo) tod_menu_apply_key_win(kv.first, kv.second);
    return rsx_vulkan_engine_pump_messages();
}

/* ---- the overlay's other entry points ---- */

extern "C" void tod_overlay_init(void)
{
    { const char* av = getenv("PS3_ARGV"); s_start_argv = av ? av : ""; }
    const char* sp = getenv("TOD_SAVE_PICKER");
    if (!(sp && sp[0] == '0')) cellSaveData_set_pick_hook(pick_hook);
    fprintf(stderr, "[android] save picker and QUIT boxes: Android dialogs\n");
}

/* The game's input is held while a dialog is up (host_input.cpp asks). */
extern "C" int tod_overlay_open(void) { return s_dialog.load() > 0 ? 1 : 0; }
extern "C" void tod_overlay_pad_feed(uint32_t real_buttons) { (void)real_buttons; }
/* QUIT's width at 720p in the game's font: 0 = not known (tod_settings_menu.cpp then measures nothing). */
extern "C" float tod_esci_w720(void) { return 0.0f; }

/* update/update_check.h: the launcher updates the APK. */
extern "C" void tod_update_check_start(void) {}
extern "C" int tod_update_state(void) { return 0; }
extern "C" const char* tod_update_latest(void) { return ""; }
extern "C" void tod_update_open_page(void) {}
/* discord_rpc.cpp */
extern "C" void tod_discord_start(void) {}
/* ui/tod_logo.cpp is built on Android too (0.3.35): the launcher's title logo, cut out of the logo movie
 * through the Vulkan present's frame grab; main.cpp calls tod_logo_install there (no tod_overlay.cpp). */

/* ui/tod_photo.cpp: photo mode is a Windows feature for now. */
extern "C" {
int  tod_photo_enabled(void) { return 0; }
int  tod_photo_active(void) { return 0; }
void tod_photo_open(int open, const char* src) { (void)open; (void)src; }
void tod_photo_install(void) {}
int  tod_photo_looking(void) { return 0; }
void tod_photo_pad(uint32_t buttons, const uint8_t an[6], int connected) { (void)buttons; (void)an; (void)connected; }
int  tod_photo_visible(void) { return 0; }
void tod_photo_draw(float w, float h, float k) { (void)w; (void)h; (void)k; }
void tod_photo_title_allow(int allowed, const char* why_not) { (void)allowed; (void)why_not; }
int  tod_photo_title_scene(int* time_mode, int* hide_hero) { (void)time_mode; (void)hide_hero; return 0; }
int  tod_photo_view(float right[3], float up[3], float fwd[3], float pos[3], float hd) { (void)right; (void)up; (void)fwd; (void)pos; (void)hd; return 0; }
int  tod_photo_fov(float* fov) { (void)fov; return 0; }
/* tod_photo_hooked and tod_photo_tick are photo_cam.cpp's (built here too): the tick returns at once while photo
 * mode is off */
}
