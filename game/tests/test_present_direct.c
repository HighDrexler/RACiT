/* RACACIT_PRESENT_DIRECT (rsx_vulkan_backend.c, vk_eng_present to vkQueuePresentKHR): the same finished pictures shown the
 * old way and the new ones, on a real driver. The window is hidden and its images are the test's own (any size and format,
 * no display to wait for); what each present hands over is read back and compared.
 *   test_present_direct [seed [window]]  every case, for one of the five window sizes or all; exit 0 when all agree
 *   SPLIT=1: the frame's batch goes to the GPU before the image is acquired, as on Android
 *   BENCH=n: GPU + CPU time of n presents each way;  SHOW=dir: writes some of the pictures (PPM)
 * Build: t_pd/mk.sh */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static SDL_Window* test_CreateWindow(const char* t, int x, int y, int w, int h, Uint32 fl)
{
    fl = (fl & ~(Uint32)(SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN_DESKTOP)) | SDL_WINDOW_HIDDEN | SDL_WINDOW_BORDERLESS;
    return SDL_CreateWindow(t, x, y, w, h, fl);
}
#define SDL_CreateWindow test_CreateWindow
#ifndef BACKEND
#define BACKEND "rsx_vulkan_backend.c"
#endif
#include BACKEND
#undef SDL_CreateWindow

/* ---- the settings, the menu layer and photo mode, stood in for */
static rsx_host_options T; static int t_ui, t_photo;
void rsx_host_ui_load_options(void) {}
void rsx_host_ui_options(rsx_host_options* o) { *o = T; }
void rsx_host_ui_initial_window(int* w, int* h, unsigned* f) { (void)w; (void)h; *f = 0; }
int  rsx_host_ui_visible(void) { return t_ui; }
int  rsx_host_ui_capturing(void) { return 0; }
void rsx_host_ui_on_present(void) {}
int  rsx_host_ui_take_shot(char* out, int n) { (void)out; (void)n; return 0; }
int  rsx_photo_active(void) { return t_photo; }
int  rsx_host_ui_font_for(rsx_ui_font* f, int w, int h)
{
    (void)w; (void)h;
    if (f->pixels) return 0;
    f->atlas_w = 256; f->atlas_h = 64; f->pixels = malloc(256 * 64); f->gen = 1; f->px = 16;
    for (int i = 0; i < 256 * 64; i++) f->pixels[i] = (unsigned char)((i % 256) ^ (i / 256 * 4));
    return 1;
}
unsigned rsx_host_ui_sheet(unsigned char* out) { if (out) memset(out, 0x80, (size_t)RSX_UI_SHEET_W * RSX_UI_SHEET_H * 4); return 1; }
void rsx_host_ui_atlas_size(const rsx_ui_font* f, int* w, int* h) { *w = RSX_UI_SHEET_W; *h = f->atlas_h + RSX_UI_SHEET_H; }
int rsx_host_ui_build(const rsx_ui_font* f, int sw, int sh, rsx_ui_vtx* out, int cap)
{
    (void)f; (void)cap; int n = 0;
    for (int k = 0; k < 6; k++) {
        const float x0 = (float)(sw * k) / 7.0f + 3.0f, y0 = (float)(sh * k) / 8.0f + 5.0f, x1 = x0 + (float)sw / 5.0f, y1 = y0 + 40.0f;
        const float u0 = 0.0f, v0 = 0.0f, u1 = 256.0f / RSX_UI_SHEET_W, v1 = 64.0f / (64.0f + RSX_UI_SHEET_H); const uint32_t c = 0xC0FFA040u + (uint32_t)k * 0x1020u;
        const rsx_ui_vtx q[6] = { { x0, y0, u0, v0, c }, { x1, y0, u1, v0, c }, { x1, y1, u1, v1, c }, { x0, y0, u0, v0, c }, { x1, y1, u1, v1, c }, { x0, y1, u0, v1, c } };
        memcpy(out + n, q, sizeof q); n += 6;
    }
    return n;
}

/* ---- the window: its images can be read, and every present is */
static PFN_vkDestroySwapchainKHR r_destroy; static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR r_caps;
static PFN_vkGetPhysicalDeviceSurfaceFormatsKHR r_formats;
static VkFormat t_fmt = VK_FORMAT_R8G8B8A8_UNORM; static int t_split, t_timeout, t_grab = 1;
static u32 G_w, G_h, G_n; static u8* G_px;       /* the last picture handed to the window, RGBA */
static VkCommandPool t_pool; static VkCommandBuffer t_cb; static VkFence t_fence; static VkBuffer t_buf; static VkDeviceMemory t_mem; static void* t_ptr; static size_t t_cap;
static void grab_buffer(size_t bytes)       /* cached memory: the backend's own is for writing and slow to read */
{
    if (t_buf) { pvkDestroyBuffer(s_vk.device, t_buf, NULL); pvkFreeMemory(s_vk.device, t_mem, NULL); t_buf = VK_NULL_HANDLE; }
    if (!bytes) return;
    VkBufferCreateInfo bc = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements mr; VkPhysicalDeviceMemoryProperties mp; u32 t = 0;
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    pvkCreateBuffer(s_vk.device, &bc, NULL, &t_buf); pvkGetBufferMemoryRequirements(s_vk.device, t_buf, &mr); pvkGetPhysicalDeviceMemoryProperties(s_vk.phys, &mp);
    while (t < mp.memoryTypeCount && (!((mr.memoryTypeBits >> t) & 1u) || (mp.memoryTypes[t].propertyFlags & want) != want)) t++;
    VkMemoryAllocateInfo ma = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t };
    if (t == mp.memoryTypeCount || pvkAllocateMemory(s_vk.device, &ma, NULL, &t_mem) != VK_SUCCESS) { printf("no memory to read back into\n"); exit(2); }
    pvkBindBufferMemory(s_vk.device, t_buf, t_mem, 0); pvkMapMemory(s_vk.device, t_mem, 0, VK_WHOLE_SIZE, 0, &t_ptr);
}
static VkResult VKAPI_CALL my_formats(VkPhysicalDevice p, VkSurfaceKHR s, uint32_t* n, VkSurfaceFormatKHR* f)
{
    VkSurfaceFormatKHR all[64]; uint32_t m = 64; r_formats(p, s, &m, all);
    for (uint32_t i = 0; i < m; i++) if (all[i].format == t_fmt) { if (f) f[0] = all[i]; *n = 1; return VK_SUCCESS; }
    printf("the window has no format %d\n", (int)t_fmt); exit(2);
}
static u32 t_w = 960, t_h = 540; static vk_image t_img[3]; static u32 t_next;
static VkResult VKAPI_CALL my_caps(VkPhysicalDevice p, VkSurfaceKHR sf, VkSurfaceCapabilitiesKHR* c)
{ const VkResult r = r_caps(p, sf, c); c->currentExtent.width = t_w; c->currentExtent.height = t_h; c->minImageCount = 2; c->maxImageCount = 3; return r; }
static void drop_images(void) { for (int k = 0; k < 3; k++) { if (t_img[k].view) pvkDestroyImageView(s_vk.device, t_img[k].view, NULL); if (t_img[k].img) pvkDestroyImage(s_vk.device, t_img[k].img, NULL); if (t_img[k].mem) pvkFreeMemory(s_vk.device, t_img[k].mem, NULL); memset(&t_img[k], 0, sizeof t_img[k]); } }
static VkResult VKAPI_CALL my_create(VkDevice d, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* a, VkSwapchainKHR* sc)
{
    (void)a; pvkDeviceWaitIdle(d); drop_images();
    for (int k = 0; k < 3; k++) {
        VkImageCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = ci->imageFormat, .extent = { ci->imageExtent.width, ci->imageExtent.height, 1 },
            .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = ci->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
        if (pvkCreateImage(d, &ic, NULL, &t_img[k].img) != VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
        VkMemoryRequirements mr; pvkGetImageMemoryRequirements(d, t_img[k].img, &mr);
        VkPhysicalDeviceMemoryProperties mp; pvkGetPhysicalDeviceMemoryProperties(s_vk.phys, &mp); u32 t = 0;
        while (!((mr.memoryTypeBits >> t) & 1u) || !(mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) t++;
        VkMemoryAllocateInfo ma = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t };
        if (pvkAllocateMemory(d, &ma, NULL, &t_img[k].mem) != VK_SUCCESS || pvkBindImageMemory(d, t_img[k].img, t_img[k].mem, 0) != VK_SUCCESS) return VK_ERROR_INITIALIZATION_FAILED;
    }
    *sc = (VkSwapchainKHR)(uintptr_t)0x1234; return VK_SUCCESS;
}
static void VKAPI_CALL my_destroy(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks* a) { if (s != (VkSwapchainKHR)(uintptr_t)0x1234) r_destroy(d, s, a); }
static VkResult VKAPI_CALL my_images(VkDevice d, VkSwapchainKHR s, uint32_t* n, VkImage* im) { (void)d; (void)s; *n = 3; if (im) for (int k = 0; k < 3; k++) im[k] = t_img[k].img; return VK_SUCCESS; }
static VkResult VKAPI_CALL my_acquire(VkDevice d, VkSwapchainKHR s, uint64_t t, VkSemaphore se, VkFence f, uint32_t* i)
{
    (void)d; (void)s; (void)t;
    if (t_timeout) { t_timeout = 0; return VK_TIMEOUT; }
    if (t_split && s_bt.recording) vk_bt_submit(0, VK_NULL_HANDLE, VK_NULL_HANDLE);
    *i = t_next = (t_next + 1u) % 3u;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .signalSemaphoreCount = 1, .pSignalSemaphores = &se };
    return pvkQueueSubmit(s_vk.queue, 1, &si, f);
}
static VkResult VKAPI_CALL my_present(VkQueue q, const VkPresentInfoKHR* pi)
{
    if (!t_grab) { VkPipelineStageFlags w1 = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; VkSubmitInfo s1 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = pi->pWaitSemaphores, .pWaitDstStageMask = &w1 };
                   return pvkQueueSubmit(q, 1, &s1, VK_NULL_HANDLE); }
    const u32 idx = pi->pImageIndices[0]; const VkImage img = s_vk.sc_images[idx];
    const u32 w = s_vk.sc_extent.width, h = s_vk.sc_extent.height; const size_t bytes = (size_t)w * h * 4;
    if (!t_pool) {
        VkCommandPoolCreateInfo pc = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = s_vk.queue_family };
        pvkCreateCommandPool(s_vk.device, &pc, NULL, &t_pool);
        VkCommandBufferAllocateInfo ca = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = t_pool, .commandBufferCount = 1 };
        pvkAllocateCommandBuffers(s_vk.device, &ca, &t_cb);
        VkFenceCreateInfo fc = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; pvkCreateFence(s_vk.device, &fc, NULL, &t_fence);
    }
    if (t_cap < bytes) { grab_buffer(bytes); G_px = realloc(G_px, bytes); t_cap = bytes; }
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    pvkBeginCommandBuffer(t_cb, &bi);
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    pvkCmdPipelineBarrier(t_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy r = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    pvkCmdCopyImageToBuffer(t_cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t_buf, 1, &r);
    b.srcAccessMask = 0; b.dstAccessMask = 0; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    pvkCmdPipelineBarrier(t_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkMemoryBarrier hb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    pvkCmdPipelineBarrier(t_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
    pvkEndCommandBuffer(t_cb);
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = pi->pWaitSemaphores, .pWaitDstStageMask = &ws,
                        .commandBufferCount = 1, .pCommandBuffers = &t_cb };
    pvkResetFences(s_vk.device, 1, &t_fence);
    if (pvkQueueSubmit(q, 1, &si, t_fence) != VK_SUCCESS || pvkWaitForFences(s_vk.device, 1, &t_fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) { printf("read-back failed\n"); exit(2); }
    memcpy(G_px, t_ptr, bytes);
    if (s_vk.sc_images && t_fmt == VK_FORMAT_B8G8R8A8_UNORM) for (size_t k = 0; k < bytes; k += 4) { const u8 t = G_px[k]; G_px[k] = G_px[k + 2]; G_px[k + 2] = t; }
    G_w = w; G_h = h; G_n++;
    return VK_SUCCESS;
}

static u32 rng; static u32 rnd(u32 n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }
static u32 surf[3], odd;
static u32 make(u32 w, u32 h, u32 kind)
{
    u8* p = malloc((size_t)w * h * 4);
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) { u8* d = p + ((size_t)y * w + x) * 4;
        if (kind == 0) { d[0] = (u8)rnd(256); d[1] = (u8)rnd(256); d[2] = (u8)rnd(256); }
        else { d[0] = (u8)(x * 255 / w); d[1] = (u8)(y * 255 / h); d[2] = (u8)((x / 16 + y / 16) & 1 ? 200 : 40 * kind); }
        d[3] = (u8)rnd(256); }
    const u32 s = vk_eng_color_target_create(NULL, RSX_BE_FMT_R8G8B8A8, w, h, p, w * 4); free(p); return s;
}
static void ppm(const char* name)
{
    const char* dir = getenv("SHOW"); if (!dir) return;
    char path[512]; snprintf(path, sizeof path, "%s/%s.ppm", dir, name); FILE* f = fopen(path, "wb"); if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", G_w, G_h); for (size_t i = 0; i < (size_t)G_w * G_h; i++) fwrite(G_px + i * 4, 1, 3, f); fclose(f);
}
static void level(int l) { s_pd_level = l; vk_swapchain_lost(); }
static void show(u32 s) { G_n = 0; vk_eng_present(NULL, s); if (!G_n) { printf("nothing was presented\n"); exit(1); } }

int main(int argc, char** argv)
{
    rng = 2463534242u ^ (argc > 1 ? (u32)atoi(argv[1]) * 7919u : 0u);
    setvbuf(stdout, NULL, _IONBF, 0);
    extern void touch_controls_set_mode(int);
    memset(&T, 0, sizeof T); T.keep_aspect = 1; T.vsync = RSX_UI_VSYNC_IMMEDIATE; T.res_scale = 1.0f; T.trilinear = 1;
    t_split = getenv("SPLIT") != NULL;
    _putenv("PS3RECOMP_VK_WINDOW=1");
    const u32 W = getenv("BENCH") ? 1920 : 960, H = getenv("BENCH") ? 1080 : 540;
    if (getenv("BENCH")) { t_w = W; t_h = H; }
    if (rsx_vulkan_backend_init(W, H, "test")) { printf("no Vulkan\n"); return 2; }
    if (!s_vk.windowed || !s_vk.swapchain || !s_bt.ready) { printf("no window (%d) or no batches (%d)\n", s_vk.windowed, s_bt.ready); return 2; }
    r_destroy = pvkDestroySwapchainKHR; r_caps = pvkGetPhysicalDeviceSurfaceCapabilitiesKHR; r_formats = pvkGetPhysicalDeviceSurfaceFormatsKHR;
    pvkDestroySwapchainKHR = my_destroy; pvkGetPhysicalDeviceSurfaceCapabilitiesKHR = my_caps; pvkGetSwapchainImagesKHR = my_images;
    pvkCreateSwapchainKHR = my_create; pvkQueuePresentKHR = my_present; pvkAcquireNextImageKHR = my_acquire; pvkGetPhysicalDeviceSurfaceFormatsKHR = my_formats;
    for (u32 k = 0; k < 3; k++) surf[k] = make(W, H, k);
    odd = make(640, 352, 1);
    if (getenv("BENCH")) {
        const int n = atoi(getenv("BENCH")); t_grab = 0;
        for (int rep = 0; rep < 2; rep++) for (int c = 0; c < 3; c++) for (int l = 0; l < 3; l++) {
            touch_controls_set_mode(c == 1 ? 2 : 0); t_ui = c == 2; level(l);
            for (int i = 0; i < 20; i++) vk_eng_present(NULL, surf[i % 3]);
            pvkDeviceWaitIdle(s_vk.device);
            const unsigned long long t0 = ps3_qpc_us();
            for (int i = 0; i < n; i++) vk_eng_present(NULL, surf[i % 3]);
            pvkDeviceWaitIdle(s_vk.device);
            if (rep) printf("%-16s level %d: %.3f ms a present\n", c == 0 ? "picture only" : c == 1 ? "touch controls" : "counter or menu", l, (double)(ps3_qpc_us() - t0) / 1000.0 / n);
        }
        return 0;
    }
    static const u16 win[5][2] = { { 960, 540 }, { 2400, 1080 }, { 1600, 1200 }, { 640, 360 }, { 1440, 810 } };
    u32 cases = 0, bad = 0, soft = 0, direct = 0, blank = 0, alpha = 0; double worst = 0;
    for (int f = 0; f < 2; f++) for (int wi = argc > 2 ? atoi(argv[2]) : 0, we = argc > 2 ? wi + 1 : 5; wi < we; wi++) {
        t_fmt = f ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        t_w = win[wi][0]; t_h = win[wi][1];
        /* Every case at one level, then the next: a level goes with its own swapchain. */
        static u8* keep[2][64]; u32 at = 0;
        for (int l = 0; l < 5; l++) {              /* 0 1 2; 3: 2 without the touch pipeline; 4: 2 without drawable images */
            level(l > 2 ? 2 : l); at = 0;
            if (l == 4) s_vk.sc_draw = 0;
            if (s_vk.sc_extent.width != win[wi][0] || s_vk.sc_extent.height != win[wi][1]) { printf("window %ux%u, asked %ux%u\n", s_vk.sc_extent.width, s_vk.sc_extent.height, win[wi][0], win[wi][1]); return 2; }
            const VkPipeline had = s_ov.pipe_pp; if (l == 3) { s_ov.pipe_pp = VK_NULL_HANDLE; s_ov.failed_pp = 1; }
            for (int m = 0; m < 28; m++) {
                const int touch = m & 1; t_ui = (m >> 1) & 1; const int v = m >> 2;      /* v: 0 plain 1 sharp 2 nearest 3 brighter 4 stretched 5 other size 6 photo */
                T.upscale = v == 1 ? RSX_UI_UPSCALE_SHARP : v == 2 ? RSX_UI_UPSCALE_NEAREST : RSX_UI_UPSCALE_BILINEAR; T.sharpness = 5;
                T.brightness = v == 3 ? 2 : 0; T.keep_aspect = v != 4; t_photo = v == 6;
                touch_controls_set_mode(touch ? 2 : 0);
                const u32 s = v == 5 ? odd : surf[m % 3];
                if (m % 7 == 3) { t_timeout = 1; vk_eng_present(NULL, surf[(m + 1) % 3]); if (s_pd.img || s_pd.touch) { bad++; printf("something is left after a skipped present\n"); } }
                const unsigned long long p0 = s_pd.passes, f0 = s_pd.frames;
                show(s); cases++;
                direct += s_pd.frames != f0;
                const size_t bytes = (size_t)G_w * G_h * 4;
                u32 first; memcpy(&first, G_px + bytes / 2, 4); size_t same = 0; for (size_t k = 0; k < bytes; k += 4) same += !memcmp(G_px + k, &first, 4); if (same == bytes / 4) blank++;
                if (l < 3 && (s_pd.passes != p0) != (l == 2 && !f && v != 6 && (t_ui || v == 1 || v == 3 || (touch && v != 5)))) { bad++; printf("level %d case %d: the pass %s\n", l, m, s_pd.passes != p0 ? "ran" : "did not run"); }
                if ((s_pd.frames != f0) != (l > 0 && v < 5)) { bad++; printf("level %d case %d: direct %d\n", l, m, (int)(s_pd.frames != f0)); }
                if (wi < 2 && f == 0 && (m == 0 || m == 1 || m == 3)) { char nm[64]; snprintf(nm, sizeof nm, "w%d_l%d_m%d", wi, l, m); ppm(nm); }
                if (l == 0) { keep[0][at] = realloc(keep[0][at], bytes); memcpy(keep[0][at], G_px, bytes); }
                else {
                    /* With the touch controls over a scaled, sharpened or brightened picture they are now drawn at the window's own pixels and as they are: close, not equal. */
                    const int close1 = touch && (l == 1 || l == 2 || l == 4) && v < 5 && (wi != 0 || v == 1 || v == 3);
                    size_t d = 0; double sum = 0; int mx = 0;
                    for (size_t k = 0; k < bytes; k++) { if ((k & 3u) == 3u) { if (G_px[k] != keep[0][at][k] && G_px[k] != 255) alpha++; continue; } const int e = abs((int)G_px[k] - (int)keep[0][at][k]); if (e) { d++; sum += e; if (e > mx) mx = e; } }
                    if (close1) { const double a = sum / (double)(bytes / 4 * 3); soft++; if (a > worst) worst = a; if (a > 1.5) { bad++; printf("level %d window %d case %d: the touch controls are off by %.2f on average\n", l, wi, m, a); } }
                    else if (d) { bad++; if (bad < 20) printf("DIFFERS level %d format %d window %ux%u case %d (ui %d touch %d variant %d): %zu bytes, largest %d\n", l, f, G_w, G_h, m, t_ui, touch, v, d, mx); }
                }
                at++;
            }
            if (l == 3) { s_ov.pipe_pp = had; s_ov.failed_pp = 0; }
        }
    }
    printf("%u presents, %u without the copy in between, %u in one pass; %u wrong; %u with touch controls redrawn at the window's size (mean difference at most %.3f of 255); one-colour pictures %u; alpha neither the picture's nor opaque %u\n",
           cases, direct, (unsigned)s_pd.passes, bad, soft, worst, blank, alpha);
    pvkDeviceWaitIdle(s_vk.device);
    level(2); vk_destroy_swapchain(); drop_images();
    pvkDestroyFence(s_vk.device, t_fence, NULL); pvkDestroyCommandPool(s_vk.device, t_pool, NULL); grab_buffer(0);
    for (u32 k = 0; k < 3; k++) vk_eng_release(NULL, surf[k]); vk_eng_release(NULL, odd);
    rsx_vulkan_backend_shutdown();
    return bad || blank || alpha ? 1 : 0;
}
