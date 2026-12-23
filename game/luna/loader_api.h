/* Copied unchanged from LunaSDK sdk/include/luna/loader_api.h (API 3, commit c657f59)
 * (https://github.com/VELD-Dev/LunaSDK, MIT: game/luna/LICENSE). It is the C ABI
 * between LunaSDK mods and their loader; game/luna_compat.cpp implements it. */
/*
 * The loader's API for mods, C ABI (docs/hooks.md).
 *
 * The loader calls each mod's module_start(argc, argp) with argp pointing to
 * a LunaStart. Phase 6 builds the C++ API (LUNA_HOOK, ...) on top of this;
 * until then, test mods use it directly.
 *
 * Hooks
 *   A hook adds a prefix and/or a postfix to a game function:
 *     - prefixes run first, in priority order (lower first, then load order);
 *       they may change the arguments (ctx->gpr, ctx->fpr), set
 *       ctx->skip_original, and set the result (ctx->ret, ctx->fret);
 *     - a prefix may also call call_original(ctx): that runs the rest of
 *       the chain at once (the later prefixes, then the original) with
 *       ctx's arguments, and returns with its result in ctx. This is how a
 *       hook wraps the call (LUNA_HOOK's original()). The rest of the chain
 *       runs once: after a prefix that ran it, the walk stops;
 *     - the original runs at the end of the prefixes, unless a prefix set
 *       skip_original (the later prefixes still run);
 *     - postfixes run last, same order; they may change the result.
 *   Two kinds of target:
 *     - hook_function(name): a code hook, every call of the function. In
 *       RPCS3 the function needs a stub in the Luna patch: declare it with
 *       LUNA_CODE_HOOK_TARGET(name) and run `luna sync` after installing
 *       the mod; otherwise LUNA_E_NO_STUB;
 *     - hook_vtable(class, slot): a table hook, the virtual calls that go
 *       through that class's vtable slot. No stub needed.
 *   Supported signatures: up to 8 integer/pointer and 13 float arguments in
 *   registers, an integer/pointer or float result. Not supported: arguments
 *   on the stack, vector arguments, variadic functions.
 */
#ifndef LUNA_LOADER_API_H
#define LUNA_LOADER_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LUNA_START_MAGIC 0x4C554E41u /* "LUNA" */

/* Errors (negative int32_t). */
#define LUNA_OK              0
#define LUNA_E_ARGS         -1  /* invalid argument */
#define LUNA_E_NO_SYMBOL    -2  /* no verified or named function of that name in this game version */
#define LUNA_E_NO_STUB      -3  /* the function has no hook stub: run `luna sync` */
#define LUNA_E_NO_VTABLE    -4  /* no vtable for that class, or slot out of range */
#define LUNA_E_FULL         -5  /* too many hooks */
#define LUNA_E_UNSAFE       -6  /* only for mods whose manifest says "unsafe": true */
#define LUNA_E_PATH         -7  /* invalid path: names of [A-Za-z0-9_.-] joined by '/', no "..", not absolute */
#define LUNA_E_IO           -8  /* the file or folder cannot be opened, read or written */
#define LUNA_E_TOO_LARGE    -9  /* the file is larger than the buffer, or the JSON has too many nodes */
#define LUNA_E_JSON        -10  /* invalid JSON (see LunaJsonError) */

typedef struct LunaHookContext {
    uint64_t gpr[8];        /* 0x00 r3..r10: integer and pointer arguments */
    double fpr[13];         /* 0x40 f1..f13: float arguments */
    uint64_t ret;           /* 0xA8 r3 on return */
    double fret;            /* 0xB0 f1 on return */
    uint32_t skip_original; /* 0xB8 set by a prefix: do not run the original */
    uint32_t _ran_from;     /* 0xBC loader: deepest position the rest of the chain ran from */
    uint32_t _site;         /* 0xC0 loader */
    uint32_t _orig_code;    /* 0xC4 loader */
    uint32_t _orig_toc;     /* 0xC8 loader */
    uint32_t _pos;          /* 0xCC loader: position of the running prefix in the chain */
} LunaHookContext;

typedef void (*LunaHookFn)(LunaHookContext* ctx, void* user);
typedef struct LunaMod LunaMod;    /* the calling mod, opaque */
typedef struct LunaHook LunaHook;  /* an installed hook, opaque */

/* The running game, as the loader detected it. */
typedef struct LunaGameInfo {
    const char* game;        /* decls/<game>: "acit" */
    const char* title;       /* "Ratchet & Clank Future: A Crack in Time" */
    const char* title_id;    /* "NPUA80966" */
    const char* app_ver;     /* "01.20" */
    const char* eboot_sha1;  /* of the decrypted EBOOT, 40 lowercase hex digits */
    uint32_t toc;            /* the game's r2 */
} LunaGameInfo;

/* Roots of the file functions' paths. */
#define LUNA_ROOT_MOD     0  /* USRDIR/mods/<the mod's folder>/ */
#define LUNA_ROOT_CONFIG  1  /* USRDIR/modconfigs/ (created when written) */

/* An entry of file_list: its name, and whether it is a folder. */
typedef void (*LunaDirFn)(const char* name, int32_t is_folder, void* user);

/* A JSON value (json_parse). Strings are decoded in place in the parsed
   text, which they point into; they are not NUL-terminated. */
#define LUNA_JSON_NULL    0
#define LUNA_JSON_BOOL    1
#define LUNA_JSON_INT     2  /* integer: `integer`, and `number` */
#define LUNA_JSON_STRING  3
#define LUNA_JSON_ARRAY   4
#define LUNA_JSON_OBJECT  5
#define LUNA_JSON_FLOAT   6  /* with a fraction or an exponent: `number` */
typedef struct LunaJsonNode {
    uint8_t type;            /* LUNA_JSON_* */
    uint8_t boolean;
    uint8_t _pad[6];
    int64_t integer;
    double number;
    const char* text;        /* string value */
    uint64_t text_size;
    const char* key;         /* in an object: the member's key */
    uint64_t key_size;
    int32_t first;           /* array or object: index of the first child, -1 if none */
    int32_t next;            /* index of the next sibling, -1 if none */
    int32_t count;           /* array or object: number of children */
    int32_t _pad2;
} LunaJsonNode;

typedef struct LunaJsonError {
    uint32_t line, column;
    const char* message;     /* static string */
} LunaJsonError;

/* ---- API 3: the mod list (UI patches, the in-game Mods screen) ---- */

#define LUNA_UI_MAX_INJECTS   4
#define LUNA_UI_MAX_OVERRIDES 4

#define LUNA_MOD_PENDING 0   /* not started yet (later in the load order) */
#define LUNA_MOD_LOADED  1   /* started (or a UI-only mod) */
#define LUNA_MOD_FAILED  2   /* skipped or failed: see reason */

typedef struct LunaUiInject {
    const char* screen;      /* a movie of the game's UI file list: "MainMenu" */
    const char* movie;       /* path in the mod's folder: "ui/x.swf" */
} LunaUiInject;

typedef struct LunaUiOverride {
    const char* game_file;   /* as the game opens it: "/scaleform/mainmenu.swf" */
    const char* path;        /* path in the mod's folder */
} LunaUiOverride;

/* One mod, from its mod.json. Strings are "" when absent; they stay valid
   while the game runs. */
typedef struct LunaModInfo {
    const char* guid;
    const char* name;
    const char* author;
    const char* description;
    const char* version;
    const char* folder;      /* USRDIR/mods/<folder> */
    const char* module;      /* "" for a UI-only mod */
    const char* icon;        /* manifest "icon" (PNG path in the folder) */
    const char* reason;      /* why it failed or was skipped */
    uint8_t state;           /* LUNA_MOD_* */
    uint8_t unsafe;
    uint8_t has_ui;          /* a "ui" block */
    uint8_t has_icon_movie;  /* `luna install` made .luna/icon.swf in the folder */
    uint32_t inject_count;
    LunaUiInject injects[LUNA_UI_MAX_INJECTS];
    uint32_t override_count;
    LunaUiOverride overrides[LUNA_UI_MAX_OVERRIDES];
    const char* lang;        /* folder of <code>.json string files, "" if none */
} LunaModInfo;

typedef struct LunaApi {
    uint32_t size;          /* sizeof(LunaApi) of the loader */
    uint32_t api_version;   /* LUNA_API_VERSION of the loader */

    /* Writes "[<mod guid>] <text>" to the TTY and luna.log. */
    void (*log)(LunaMod* mod, const char* text);

    int32_t (*hook_function)(LunaMod* mod, const char* name, LunaHookFn prefix, LunaHookFn postfix,
                             void* user, int32_t priority, LunaHook** out);
    int32_t (*hook_vtable)(LunaMod* mod, uint32_t class_id, uint32_t slot, LunaHookFn prefix,
                           LunaHookFn postfix, void* user, int32_t priority, LunaHook** out);
    /* Removes the hook; the function behaves as before once no hook is left. */
    int32_t (*unhook)(LunaHook* hook);

    /* From a prefix: run the rest of the chain now (the later prefixes, then
       the original unless skipped), with ctx's arguments; the result is in
       ctx->ret / ctx->fret on return. Once per prefix call. */
    void (*call_original)(LunaHookContext* ctx);

    /* Address of the lv2 descriptor {u32 code, u32 toc} of the verified or
       named game function `name`, or 0 (unknown name, or no descriptor). */
    uint32_t (*resolve)(LunaMod* mod, const char* name);

    /* ---- API 2 (phase 6). Check `size` before using these. ---- */

    const LunaGameInfo* game;

    /* The mod's guid (mod.json). */
    const char* (*mod_guid)(LunaMod* mod);

    /* Address of the verified or named game global `name`, or 0. */
    uint32_t (*resolve_global)(LunaMod* mod, const char* name);

    /* Files, relative to a root (LUNA_ROOT_*). Reads the whole file into
       buffer; *size is its size. LUNA_E_TOO_LARGE if it does not fit. */
    int32_t (*file_read)(LunaMod* mod, int32_t root, const char* path, void* buffer, uint32_t capacity,
                         uint32_t* size);
    /* Creates or replaces the file, and the folders on its path. */
    int32_t (*file_write)(LunaMod* mod, int32_t root, const char* path, const void* data, uint32_t size);
    /* Calls fn for each entry of the folder ("" = the root), "." and ".." excepted. */
    int32_t (*file_list)(LunaMod* mod, int32_t root, const char* path, LunaDirFn fn, void* user);

    /* Parses text in place (it is modified) into nodes[0..capacity);
       nodes[0] is the root. Comments and trailing commas are accepted.
       Returns the number of nodes, or LUNA_E_JSON (error filled) or
       LUNA_E_TOO_LARGE. */
    int32_t (*json_parse)(char* text, uint32_t size, LunaJsonNode* nodes, uint32_t capacity,
                          LunaJsonError* error);

    /* Unsafe mods only (LUNA_E_UNSAFE otherwise). A code hook on the
       function whose code starts at `code`; it needs a stub, as for
       hook_function. */
    int32_t (*hook_address)(LunaMod* mod, uint32_t code, LunaHookFn prefix, LunaHookFn postfix, void* user,
                            int32_t priority, LunaHook** out);
    /* Unsafe mods only. Writes size bytes to the game's memory at address. */
    int32_t (*write_memory)(LunaMod* mod, uint32_t address, const void* data, uint32_t size);

    /* ---- API 3 (phase 7b). Check `size` before using these. ---- */

    /* Number of mod folders the loader found (loaded or not). */
    uint32_t (*mod_count)(void);
    /* Mod `index` (0..mod_count), in load order, then the ones that do not
       load. LUNA_E_ARGS if index is out of range. */
    int32_t (*mod_info)(uint32_t index, LunaModInfo* out);
    /* A table hook on entry `slot` of a vtable that decls/ declares as a
       global named "<Something>_Vtable" (engine objects outside the class
       table). LUNA_E_NO_VTABLE if unknown or the slot is empty. */
    int32_t (*hook_table)(LunaMod* mod, const char* vtable_global, uint32_t slot, LunaHookFn prefix,
                          LunaHookFn postfix, void* user, int32_t priority, LunaHook** out);
    /* Reads a file of mod `index` (as in mod_info): read-only, path in that
       mod's folder. Same rules and results as file_read. */
    int32_t (*mod_file_read)(uint32_t index, const char* path, void* buffer, uint32_t capacity,
                             uint32_t* size);
} LunaApi;

typedef struct LunaStart {
    uint32_t magic;         /* LUNA_START_MAGIC */
    uint32_t size;          /* sizeof(LunaStart) of the loader */
    const LunaApi* api;
    LunaMod* mod;
} LunaStart;

/* Declares a code hook target: `luna sync` gives it a stub in the RPCS3
   patch. Use at file scope or in a function; repeats are fine. */
#define LUNA_CODE_HOOK_TARGET(name) \
    __asm__(".pushsection .luna.hooks,\"\",@progbits\n.asciz \"" #name "\"\n.popsection")

#ifdef __cplusplus
}
#endif

#endif /* LUNA_LOADER_API_H */
