/* rsx_be_proxy.c, geometry: blocks this side writes itself (RACACIT_GEO_DIRECT) and queued ones, mixed, with refusals,
 * releases and handles used again, between the calling thread and the worker. The stand-in backend checks, draw by
 * draw and in order, that the block it is told to draw holds what the caller put there.   test_geom_queue [draws] [seed] */
#ifndef PROXY
#define PROXY "../../tools/ps3recomp/libs/video/rsx_be_proxy.c"
#endif
#include PROXY

static uint64_t t_seed;
static u32 rnd(void) { t_seed ^= t_seed << 13; t_seed ^= t_seed >> 7; t_seed ^= t_seed << 17; return (u32)(t_seed >> 16); }
static u32 rn(u32 n) { return rnd() % n; }
static atomic_long s_bad;
#define BAD(...) do { if (atomic_fetch_add(&s_bad, 1) < 10) { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* the stand-in heap: 4,096 blocks, a handle is VALID | generation | slot */
#define SLOTS 4096u
typedef struct { atomic_uint live; u32 gen, vbytes, ibytes, stride; u8 v[256]; u32 i[64]; } block;
static block s_b[SLOTS];
static atomic_int s_lk_heap; static u32 s_fr[SLOTS], s_nfr;
static atomic_uint s_nseed;
static u32 take(const void* v, u32 vb, const u32* idx, u32 ib, u32 stride)
{
    while (atomic_exchange(&s_lk_heap, 1)) YieldProcessor();
    u32 slot = s_nfr ? s_fr[--s_nfr] : ~0u;
    atomic_store(&s_lk_heap, 0);
    if (slot == ~0u) return 0;
    block* b = &s_b[slot]; b->gen = (b->gen + 1) & 0xFFFF; b->vbytes = vb; b->ibytes = ib; b->stride = stride; memcpy(b->v, v, vb); if (ib) memcpy(b->i, idx, ib);
    atomic_store(&b->live, 1);
    return 1u << 29 | b->gen << 12 | slot;
}
static block* blk(u32 h) { block* b = &s_b[h & (SLOTS - 1)]; return (h >> 29) == 1 && (h >> 12 & 0xFFFF) == b->gen && atomic_load(&b->live) ? b : NULL; }
static long n_mt, n_mt_no, n_q, n_q_no, n_rel, n_plain;
static u32 b_up_mt(void* u, const void* v, u32 vb, const u32* i, u32 ib, u32 st) { if (atomic_fetch_add(&s_nseed, 1) % 5 == 0) { n_mt_no++; return 0; } const u32 h = take(v, vb, i, ib, st); if (h) n_mt++; else n_mt_no++; return h; }
static u32 b_up(void* u, const void* v, u32 vb, const u32* i, u32 ib, u32 st) { static u32 k; if (++k % 4 == 0) { n_q_no++; return 0; } const u32 h = take(v, vb, i, ib, st); if (h) n_q++; else n_q_no++; return h; }
static void b_rel(void* u, u32 h)
{
    block* b = blk(h); if (!b) { BAD("release of a block that is not there: %08X", h); return; }
    atomic_store(&b->live, 0); memset(b->v, 0xEE, sizeof b->v); n_rel++;
    while (atomic_exchange(&s_lk_heap, 1)) YieldProcessor(); s_fr[s_nfr++] = h & (SLOTS - 1); atomic_store(&s_lk_heap, 0);
}
/* what the caller drew, in order */
typedef struct { u32 id, vcount, stride, n, own; u32 i0, i1; } want;
#define WANTS (1u << 16)
static want s_w_[WANTS]; static atomic_ulong s_nw, s_nseen;
static void fill(u8* v, u32 id, u32 n) { for (u32 i = 0; i < n; i++) v[i] = (u8)(id * 31u + i * 7u + (id >> 8)); }
static void seen(const u8* v, u32 vcount, u32 stride, u32 n, u32 own, u32 i0, u32 i1)
{
    const unsigned long at = atomic_load(&s_nseen); const want* w = &s_w_[at % WANTS]; u8 e[256];
    if (vcount != w->vcount || stride != w->stride || n != w->n || own != w->own || i0 != w->i0 || i1 != w->i1) BAD("draw %lu: arguments differ (%u %u %u %u %u %u)", at, vcount, stride, n, own, i0, i1);
    fill(e, w->id, vcount * stride); if (memcmp(v, e, vcount * stride)) BAD("draw %lu: another block's vertices", at);
    atomic_store(&s_nseen, at + 1);
}
static void b_cached(void* u, rsx_topology t, u32 h, u32 vc, u32 st, u32 n)
{ block* b = blk(h); if (!b) { BAD("draw of a block that is not there: %08X", h); atomic_fetch_add(&s_nseen, 1); return; } if (b->stride != st || b->ibytes != n * 4) BAD("the block's vertex size or index count was lost"); seen(b->v, vc, st, n, 0, n ? b->i[0] : 0, n ? b->i[n - 1] : 0); }
static void b_vi(void* u, rsx_topology t, u32 h, u32 vc, u32 st, const u32* i, u32 n, int vofs)
{ block* b = blk(h); if (!b) { BAD("draw of a block that is not there: %08X", h); atomic_fetch_add(&s_nseen, 1); return; } seen(b->v, vc, st, n, 1, i[0] + vofs, i[n - 1] + vofs); }
static void b_vi16(void* u, rsx_topology t, u32 h, u32 vc, u32 st, const u16* i, u32 n)
{ block* b = blk(h); if (!b) { BAD("draw of a block that is not there: %08X", h); atomic_fetch_add(&s_nseen, 1); return; } seen(b->v, vc, st, n, 1, i[0], i[n - 1]); }
static int s_own_next;
static void b_draw(void* u, rsx_topology t, const void* v, u32 vc, u32 st, const u32* i, u32 n)
{ n_plain++; const want* w = &s_w_[atomic_load(&s_nseen) % WANTS]; seen((const u8*)v, vc, st, n, w->own, n ? i[0] : 0, n ? i[n - 1] : 0); }

int main(int argc, char** argv)
{
    const long draws = argc > 1 ? atol(argv[1]) : 500000;
    t_seed = 0x9E3779B97F4A7C15ull ^ (argc > 2 ? strtoull(argv[2], 0, 0) * 0x2545F4914F6CDD1Dull : 0);
    for (u32 i = 0; i < SLOTS; i++) s_fr[s_nfr++] = i;
    static rsx_draw_backend B; B.geom_upload = b_up; B.geom_upload_mt = b_up_mt; B.geom_release = b_rel; B.draw_cached = b_cached; B.draw_cached_vi = b_vi; B.draw_cached_vi16 = b_vi16; B.draw = b_draw;
    const rsx_draw_backend* P = rsx_be_proxy_wrap(&B); if (P == &B) return 2;
    /* (p_init's part that starts the worker, without a real backend's init) */
    CreateThread(NULL, 0, px_worker, NULL, 0, NULL);
    static struct { u32 h, id, vc, st, n; u32 ix[64]; } G[3000]; u32 id = 0; long none = 0;
    for (long d = 0; d < draws; d++) {
        u32 k = rn(3000);
        if (G[k].h && !rn(6)) { P->geom_release(P->user, G[k].h); G[k].h = 0; }
        if (!G[k].h) {
            u8 v[256]; G[k].id = ++id; G[k].st = 4 * (1 + rn(8)); G[k].vc = 1 + rn(256 / G[k].st); G[k].n = rn(2) ? 1 + rn(64) : 0;
            fill(v, id, G[k].vc * G[k].st); for (u32 i = 0; i < G[k].n; i++) G[k].ix[i] = rn(G[k].vc);
            G[k].h = P->geom_upload(P->user, v, G[k].vc * G[k].st, G[k].n ? G[k].ix : NULL, G[k].n * 4, G[k].st); memset(v, 0x55, sizeof v);
            if (!G[k].h) { none++; continue; }
        }
        while (atomic_load(&s_nw) - atomic_load(&s_nseen) >= WANTS - 2) { px_publish(); YieldProcessor(); }
        want* w = &s_w_[atomic_load(&s_nw) % WANTS]; const int own = rn(2);
        if (!own) {
            *w = (want){ G[k].id, G[k].vc, G[k].st, G[k].n, 0, G[k].n ? G[k].ix[0] : 0, G[k].n ? G[k].ix[G[k].n - 1] : 0 }; atomic_fetch_add(&s_nw, 1);
            P->draw_cached(P->user, RSX_TOPOLOGY_TRIANGLES, G[k].h, G[k].vc, G[k].st, G[k].n);
        } else {
            u32 ix[40]; const u32 n = 1 + rn(40), lo = rn(9000); for (u32 i = 0; i < n; i++) ix[i] = lo + rn(G[k].vc);
            *w = (want){ G[k].id, G[k].vc, G[k].st, n, 1, ix[0] - lo, ix[n - 1] - lo }; atomic_fetch_add(&s_nw, 1);
            P->draw_cached_vi(P->user, RSX_TOPOLOGY_TRIANGLES, G[k].h, G[k].vc, G[k].st, ix, n, -(int)lo);
        }
        if (!rn(5000)) px_sync();
    }
    px_sync();
    printf("RACACIT_GEO_DIRECT %s: %lu draws queued, %lu seen, %ld bad; blocks written here %ld (refused %ld), by the worker %ld (refused %ld, %ld draws without one), released %ld\n",
           getenv("RACACIT_GEO_DIRECT") ? getenv("RACACIT_GEO_DIRECT") : "1", atomic_load(&s_nw), atomic_load(&s_nseen), atomic_load(&s_bad), n_mt, n_mt_no, n_q, n_q_no, n_plain, n_rel);
    return atomic_load(&s_bad) || atomic_load(&s_nw) != atomic_load(&s_nseen) || none;
}
