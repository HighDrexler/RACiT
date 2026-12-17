/*
 * The firmware imports ps3recomp's runtime does not implement (tools/hle_coverage.py,
 * docs/TRIAGE.md): logged stubs that return CELL_OK, so the game can run past them
 * while each gets a real implementation if it turns out to matter.
 *
 * Registration convention (same as dod3-recomp/src/kernel/hle.cpp and
 * ps3recomp/runtime/ppu/ppu_fs.cpp): a context-aware handler
 *     void fn(ppu_context* ctx)       -- args in ctx->gpr[3..10], result in ctx->gpr[3]
 * registered with ps3_hle_register_ctx(ps3_compute_nid("<name>"), "<name>", fn).
 * main.cpp calls ps3_load_prx_modules() BEFORE ppu_hle_init(); ctx handlers are
 * dispatched ahead of the generated table (ppu_hle.cpp), and the first
 * registration of a NID is the one called. gen_hle_nids.py only scans
 * ps3recomp/libs/**.c, so this file is NOT picked up by it: it must register
 * explicitly, as below.
 *
 * Without these, ppu_hle.cpp's unresolved path also answers CELL_OK (reported
 * once per NID); the point of the stubs is a named, per-call log line.
 */

#include "ppu_recomp.h"
#include "ps3emu/nid.h"          /* ps3_compute_nid */

#include <stdint.h>
#include <stdio.h>

extern "C" {
typedef void (*hle_ctx_fn)(ppu_context*);
void ps3_hle_register_ctx(uint32_t nid, const char* name, hle_ctx_fn fn);
}

#define CELL_OK 0

/* One log line per call for the first few calls of each stub, then silence. */
#define TOD_STUB(NAME, NOTE)                                                              \
    static void stub_##NAME(ppu_context* ctx)                                             \
    {                                                                                     \
        static int n;                                                                     \
        if (n < 8) {                                                                      \
            n++;                                                                          \
            fprintf(stderr, "[hle-stub] " #NAME "(r3=0x%llX r4=0x%llX r5=0x%llX) -> CELL_OK  %s\n", \
                    (unsigned long long)ctx->gpr[3], (unsigned long long)ctx->gpr[4],     \
                    (unsigned long long)ctx->gpr[5], NOTE);                               \
        }                                                                                 \
        ctx->gpr[3] = CELL_OK;                                                            \
    }

TOD_STUB(_cellGcmFunc15, "")
TOD_STUB(cellSpursLFQueueDetachLv2EventQueue, "")
TOD_STUB(sys_game_process_exitspawn, "TODO: the game asked to exit/respawn; process keeps running")
TOD_STUB(cellPadInfoSensorMode, "(Sixaxis; stub is enough)")
TOD_STUB(cellPadSetSensorMode, "(Sixaxis; stub is enough)")
/* Quest for Booty imports libwebbrowser (not in ToD). No browser here: every call is logged and answers OK. */
/* The web browser (QfB: the digital manual, its main menu's MANUAL). No browser is shown, but the system
 * callback the game hands cellWebBrowserInitialize must still be called as the firmware would (from
 * cellSysutilCheckCallback, as RPCS3 does): after a new game's first save the game shuts the browser down
 * and spins in cellSysutilCheckCallback until SHUTDOWN_FINISHED clears its flag (func 0x281C60 waits on
 * +0x25, cleared by the callback 0x2818A8 for type 4; type 7 = closed page). */
extern "C" int cellSysutilQueueGuestCallback(uint32_t opd, uint64_t arg0, uint64_t arg1);   /* cellSysutil.c */
enum { WB_INITIALIZING_FINISHED = 1, WB_SHUTDOWN_FINISHED = 4, WB_LOADING_FINISHED = 5, WB_UNLOADING_FINISHED = 7 };
static uint32_t s_wb_cb;     /* system callback OPD from cellWebBrowserInitialize */
static int      s_wb_open;   /* a page "open" (Create2 without Destroy2) */

static void wb_log(const char* what, const ppu_context* ctx)
{
    static int n;
    if (n < 24) { n++; fprintf(stderr, "[webbrowser] %s(r3=0x%llX r4=0x%llX r5=0x%llX)\n", what,
                               (unsigned long long)ctx->gpr[3], (unsigned long long)ctx->gpr[4],
                               (unsigned long long)ctx->gpr[5]); }
}
static void stub_cellWebBrowserConfig2(ppu_context* ctx)          { wb_log("Config2", ctx); ctx->gpr[3] = CELL_OK; }
static void stub_cellWebBrowserConfigSetFunction2(ppu_context* ctx) { wb_log("ConfigSetFunction2", ctx); ctx->gpr[3] = CELL_OK; }
static void stub_cellWebBrowserEstimate2(ppu_context* ctx)        /* (config, u32* memSize) */
{
    wb_log("Estimate2", ctx);
    if ((uint32_t)ctx->gpr[4]) vm_write32((uint32_t)ctx->gpr[4], 1u << 20);   /* RPCS3: 1 MB */
    ctx->gpr[3] = CELL_OK;
}
static void stub_cellWebBrowserInitialize(ppu_context* ctx)       /* (system_cb, container) */
{
    wb_log("Initialize", ctx);
    s_wb_cb = (uint32_t)ctx->gpr[3];
    if (s_wb_cb) cellSysutilQueueGuestCallback(s_wb_cb, WB_INITIALIZING_FINISHED, 0);
    ctx->gpr[3] = CELL_OK;
}
static void stub_cellWebBrowserCreate2(ppu_context* ctx)          /* opens a page: shown as opened and closed at once */
{
    wb_log("Create2 (no browser: the page closes at once)", ctx);
    if (s_wb_cb) { cellSysutilQueueGuestCallback(s_wb_cb, WB_LOADING_FINISHED, 0);
                   cellSysutilQueueGuestCallback(s_wb_cb, WB_UNLOADING_FINISHED, 0); }
    s_wb_open = 0;
    ctx->gpr[3] = CELL_OK;
}
static void stub_cellWebBrowserDestroy2(ppu_context* ctx)
{
    wb_log("Destroy2", ctx);
    if (s_wb_open && s_wb_cb) cellSysutilQueueGuestCallback(s_wb_cb, WB_UNLOADING_FINISHED, 0);
    s_wb_open = 0;
    ctx->gpr[3] = CELL_OK;
}
static void stub_cellWebBrowserShutdown(ppu_context* ctx)
{
    wb_log("Shutdown", ctx);
    if (s_wb_cb) cellSysutilQueueGuestCallback(s_wb_cb, WB_SHUTDOWN_FINISHED, 0);
    ctx->gpr[3] = CELL_OK;
}
/* cellFsGetDirectoryEntries: ppu_fs.cpp has the real one (the setup step lists a folder with it); no stub here. */

#define TOD_REG(NAME) ps3_hle_register_ctx(ps3_compute_nid(#NAME), #NAME, stub_##NAME)

extern "C" void tod_register_edgezlib(void);   /* src/kernel/edgezlib_native.cpp */

extern "C" void ps3_load_prx_modules(void)
{
    tod_register_edgezlib();
    TOD_REG(_cellGcmFunc15);
    TOD_REG(cellSpursLFQueueDetachLv2EventQueue);
    /* cellSaveDataListAutoSave: implemented in ps3recomp (libs/system/cellSaveData.c). */
    TOD_REG(sys_game_process_exitspawn);
    TOD_REG(cellPadInfoSensorMode);
    TOD_REG(cellPadSetSensorMode);
    TOD_REG(cellWebBrowserEstimate2);
    TOD_REG(cellWebBrowserInitialize);
    TOD_REG(cellWebBrowserConfig2);
    TOD_REG(cellWebBrowserConfigSetFunction2);
    TOD_REG(cellWebBrowserCreate2);
    TOD_REG(cellWebBrowserDestroy2);
    TOD_REG(cellWebBrowserShutdown);
}
