/* libracit_gpu.so: custom Vulkan driver loading for the RACiT Android games (A Crack in Time, Tools of Destruction).
 * The renderer (rsx_vulkan_backend.c, vk_android_custom_driver) dlopens this library only when the launcher picked a
 * custom driver, and uses the returned handle in place of the system libvulkan. All the work is libadrenotools'
 * (BSD-2-Clause, (c) 2021 Billy Laws, gpu/libadrenotools): it opens the system libvulkan in its own linker namespace with
 * a hook that loads <driver_dir><driver_name> instead of the vendor driver.
 *   hook_dir     folder holding libhook_impl.so and libmain_hook.so (the launcher copies them out of the APK)
 *   driver_dir   the installed driver's folder in the app's files, ending in '/'
 *   driver_name  its main library, e.g. vulkan.ad07XX.so (meta.json "libraryName")
 * Returns the libvulkan handle, or NULL (the caller then uses the system driver). */
#include <dlfcn.h>
#include <android/log.h>
#include <adrenotools/driver.h>

__attribute__((visibility("default")))
void* racit_gpu_open_vulkan(const char* hook_dir, const char* driver_dir, const char* driver_name)
{
    void* h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, NULL, hook_dir, driver_dir, driver_name,
                                         NULL, NULL);
    __android_log_print(h ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, "racit_gpu", "custom driver %s%s via hooks in %s: %s",
                        driver_dir, driver_name, hook_dir, h ? "loaded" : "FAILED");
    return h;
}
