/* Appends to a file from a thread of its own.
 *
 * racacit: the shader cache, the program list and the pipeline list each grow by one small
 * record when the game shows a program it has not seen, and each was written and flushed on
 * the drawing path. Such a write is a copy into the OS cache, microseconds -- until the disk
 * is busy: on a hard disk with other work, 100-byte appends took up to 328 ms (2026-12-24).
 * Order is kept: one thread, first in, first out.
 *
 * Static on purpose (C and C++, no build change): each file that includes it has its own
 * thread, started by its first append. */
#ifndef RSX_FILE_ASYNC_H
#define RSX_FILE_ASYNC_H

#include <stdio.h>
#include <stdlib.h>
#include <SDL2/SDL.h>

typedef void (*rfa_done_fn)(void* user, int ok);   /* on the writing thread */

typedef struct rfa_job {
    struct rfa_job* next;
    FILE* f;
    void* block;          /* malloc'd: freed after the write */
    size_t n;
    rfa_done_fn done;
    void* user;
} rfa_job;

static struct {
    SDL_mutex* mu; SDL_cond* more; SDL_cond* idle;
    rfa_job* head; rfa_job* tail;
    int busy;             /* a job is being written */
    SDL_Thread* th;
} s_rfa;

static int rfa_write(const rfa_job* j) { return fwrite(j->block, 1, j->n, j->f) == j->n && fflush(j->f) == 0; }

static int SDLCALL rfa_thread(void* arg)
{
    (void)arg;
    SDL_LockMutex(s_rfa.mu);
    for (;;) {
        rfa_job* j;
        int ok;
        while (!s_rfa.head) { SDL_CondBroadcast(s_rfa.idle); SDL_CondWait(s_rfa.more, s_rfa.mu); }
        j = s_rfa.head;
        s_rfa.head = j->next;
        if (!s_rfa.head) s_rfa.tail = NULL;
        s_rfa.busy = 1;
        SDL_UnlockMutex(s_rfa.mu);
        ok = rfa_write(j);
        if (j->done) j->done(j->user, ok);
        free(j->block);
        free(j);
        SDL_LockMutex(s_rfa.mu);
        s_rfa.busy = 0;
    }
    return 0;
}

/* Appends `block` (malloc'd; taken over) to f and flushes it. Callers of one file start
 * their first append one after the other (the lists: the render thread; the cache: under its
 * lock). Without a thread it is written here. */
static void rfa_append(FILE* f, void* block, size_t n, rfa_done_fn done, void* user)
{
    rfa_job* j = (rfa_job*)malloc(sizeof *j);
    if (!s_rfa.th && !s_rfa.mu) {
        s_rfa.mu = SDL_CreateMutex(); s_rfa.more = SDL_CreateCond(); s_rfa.idle = SDL_CreateCond();
        if (s_rfa.mu && s_rfa.more && s_rfa.idle) s_rfa.th = SDL_CreateThread(rfa_thread, "file-append", NULL);
        if (s_rfa.th) SDL_DetachThread(s_rfa.th);
    }
    if (!j || !s_rfa.th) {
        rfa_job now;
        now.next = NULL; now.f = f; now.block = block; now.n = n; now.done = done; now.user = user;
        { const int ok = rfa_write(&now); if (done) done(user, ok); }
        free(block); free(j);
        return;
    }
    j->next = NULL; j->f = f; j->block = block; j->n = n; j->done = done; j->user = user;
    SDL_LockMutex(s_rfa.mu);
    if (s_rfa.tail) s_rfa.tail->next = j; else s_rfa.head = j;
    s_rfa.tail = j;
    SDL_CondSignal(s_rfa.more);
    SDL_UnlockMutex(s_rfa.mu);
}

/* Returns once everything handed over so far is in the files: before a file is closed or
 * read back whole. Not from a done function, nor holding a lock one of them takes. */
static void rfa_drain(void)
{
    if (!s_rfa.th) return;
    SDL_LockMutex(s_rfa.mu);
    while (s_rfa.head || s_rfa.busy) SDL_CondWait(s_rfa.idle, s_rfa.mu);
    SDL_UnlockMutex(s_rfa.mu);
}

#endif
