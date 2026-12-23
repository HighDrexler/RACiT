/* Shared publication path for Vulkan driver caches and recorded lists. */
#ifndef RSX_VK_CACHE_FILE_H
#define RSX_VK_CACHE_FILE_H

#include <SDL2/SDL_atomic.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static FILE* vk_open_cache_tmp(const char* path, char* tmp, size_t capacity)
{
    /* Isolate writers in other processes and threads in this process. */
    static SDL_atomic_t sequence;
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = (unsigned long)getpid();
#endif
    const unsigned serial = (unsigned)SDL_AtomicAdd(&sequence, 1);
    const int length = snprintf(tmp, capacity, "%s.tmp-%lu-%u", path, pid, serial);
    if (length < 0 || (size_t)length >= capacity) return NULL;
    return fopen(tmp, "wb");
}

/* Never unlink the destination: a failed write or replace leaves it usable. */
static int vk_finish_cache_write(FILE* f, int written, const char* tmp, const char* path)
{
    const int flushed = fflush(f) == 0;
    const int closed = fclose(f) == 0;
    if (written && flushed && closed) {
#ifdef _WIN32
        if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return 0;
#else
        if (rename(tmp, path) == 0) return 0;
#endif
    }
    remove(tmp);
    return -1;
}

#endif
