/*
 * racacit: raw deflate, a whole Edge zlib segment at a time (first written for Android 0.5.3).
 *
 * The game unpacks ~440 MB per level load and streams on in play, in segments of at most 64 KB
 * whose whole input and whole output are in memory. zlib's inflate is a resumable state machine
 * that decodes one symbol per table look-up and copies matches byte by byte: over half of the file
 * threads' time on a phone (0.5 log). This one decodes from a 64-bit buffer, takes up to three literals per
 * refill, looks a length and its extra bits up as one, and copies 8 or 16 bytes at a time.
 *
 * It never decides what a bad stream means. ri_inflate returns -1 for whatever is not a plain,
 * complete stream that fits (damaged data, incomplete codes, too much output, missing input); the
 * caller then runs zlib on it from the start, as before. Output goes to the caller's own window,
 * not to guest memory, so nothing is seen of an attempt that fails.
 *
 * Room: `in` must be readable for RI_IN_SLACK bytes past in_len, `out` writable for RI_OUT_SLACK
 * bytes past out_max. Little-endian hosts. tests/test_inflate.c checks it against zlib.
 */
#ifndef RACACIT_INFLATE_H
#define RACACIT_INFLATE_H
#include <stdint.h>
#include <string.h>

enum { RI_IN_SLACK = 64, RI_OUT_SLACK = 320, RI_LBITS = 11, RI_DBITS = 8, RI_LSIZE = 2342, RI_DSIZE = 402 };
/* A table entry. Bits 0-7: bits to drop, the code's and the extra ones together; 8-11: the code's
 * alone (of a pointer: its subtable's index bits); 16-31: the literal, the base of the length or
 * distance, or the subtable's start. */
#define RI_LIT 0x8000u   /* a literal */
#define RI_EXC 0x4000u   /* look closer: a subtable (RI_SUB), the end of the block (RI_END), or no such code */
#define RI_SUB 0x2000u
#define RI_END 0x1000u

typedef struct ri_state {
    uint32_t lit[RI_LSIZE], dist[RI_DSIZE];
    int fixed;                      /* the tables hold the fixed codes */
} ri_state;

/* Canonical code -> table. sym[] holds each symbol's entry without its code length. Only complete
 * codes (every bit pattern means something): returns 0, else -1. */
static int ri_build(uint32_t* t, unsigned tbits, unsigned size, const uint8_t* lens, unsigned n, const uint32_t* sym)
{
    unsigned count[16] = { 0 }, offs[17];
    uint16_t sorted[288];
    for (unsigned i = 0; i < n; i++) count[lens[i]]++;
    int left = 1; unsigned maxlen = 0;
    for (unsigned l = 1; l < 16; l++) { left = left * 2 - (int)count[l]; if (left < 0) return -1; if (count[l]) maxlen = l; }
    if (left || !maxlen) return -1;
    offs[1] = 0; for (unsigned l = 1; l < 16; l++) offs[l + 1] = offs[l] + count[l];
    const unsigned used = offs[16];
    for (unsigned i = 0; i < n; i++) if (lens[i]) sorted[offs[lens[i]]++] = (uint16_t)i;

    unsigned code = 0, filled = 1, len = 1, k = 0, end = 1u << tbits;   /* code: bit-reversed, as it lies in the stream */
    t[0] = 0;
    for (; k < used; k++) {
        const unsigned s = sorted[k], l = lens[s];
        if (l > tbits) break;
        /* the part filled so far repeats with every further index bit */
        while (filled < (1u << l)) { memcpy(t + filled, t, filled * sizeof *t); filled <<= 1; }
        len = l;
        t[code] = sym[s] + (l << 8) + l;
        unsigned bit = 1u << (len - 1);
        while (code & bit) { code ^= bit; bit >>= 1; }
        code |= bit;
        if (k + 1 == used) break;
    }
    while (filled < (1u << tbits)) { memcpy(t + filled, t, filled * sizeof *t); filled <<= 1; }
    if (maxlen <= tbits) return 0;
    unsigned prefix = ~0u, start = 0, sbits = 0;
    for (; k < used; k++) {
        const unsigned s = sorted[k], l = lens[s];
        const unsigned p = code & ((1u << tbits) - 1);
        if (p != prefix) {   /* a new subtable, wide enough for the codes that share this prefix */
            prefix = p; start = end; sbits = l - tbits;
            int room = 1 << sbits; unsigned same = 0;
            for (unsigned q = k; q < used && lens[sorted[q]] == l; q++) same++;
            room -= (int)same;
            while (room > 0) { sbits++; room = room * 2 - (int)count[tbits + sbits]; }
            end = start + (1u << sbits);
            if (end > size) return -1;
            t[p] = (start << 16) | RI_EXC | RI_SUB | (sbits << 8) | tbits;
        }
        const unsigned sl = l - tbits;
        for (unsigned i = code >> tbits; i < (1u << sbits); i += 1u << sl) t[start + i] = sym[s] + (sl << 8) + sl;
        unsigned bit = 1u << (l - 1);
        while (code & bit) { code ^= bit; bit >>= 1; }
        code |= bit;
    }
    return 0;
}

static inline uint64_t ri_load64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static int ri_tables(ri_state* st, const uint8_t* lens, unsigned nlit, unsigned ndist)
{
    static const uint16_t lbase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const uint8_t lext[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const uint16_t dbase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const uint8_t dext[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    uint32_t ls[288], ds[32];
    for (unsigned i = 0; i < 256; i++) ls[i] = i << 16 | RI_LIT;
    ls[256] = RI_EXC | RI_END;
    for (unsigned i = 0; i < 29; i++) ls[257 + i] = (uint32_t)lbase[i] << 16 | lext[i];
    ls[286] = ls[287] = RI_EXC;
    for (unsigned i = 0; i < 30; i++) ds[i] = (uint32_t)dbase[i] << 16 | dext[i];
    ds[30] = ds[31] = RI_EXC;
    if (ri_build(st->lit, RI_LBITS, RI_LSIZE, lens, nlit, ls)) return -1;
    return ri_build(st->dist, RI_DBITS, RI_DSIZE, lens + nlit, ndist, ds);
}

/* The number of bytes unpacked (at most out_max), or -1: let zlib look at it. */
static int ri_inflate(ri_state* st, const uint8_t* in, uint32_t in_len, uint8_t* const out0, uint32_t out_max)
{
    const uint8_t* const in_end = in + in_len;
    uint8_t* out = out0; uint8_t* const out_end = out0 + out_max;
    uint64_t b = 0; unsigned nb = 0;   /* the bit buffer; its count of valid bits */
#define RI_REFILL() do { b |= ri_load64(in) << nb; in += (63 - nb) >> 3; nb |= 56; } while (0)
#define RI_DROP(n) do { b >>= (n); nb -= (n); } while (0)
#define RI_MASK(n) ((1ull << (n)) - 1)
    /* `in` runs ahead of the bits used by nb / 8 bytes, over the slack at most: checked before every refill
     * that could follow another. Bits past the end are whatever lies there; the check at the end counts. */
#define RI_IN_OK() (in <= in_end + 24)
    int last;
    do {
        if (!RI_IN_OK()) return -1;
        RI_REFILL();
        last = (int)(b & 1); const unsigned type = (unsigned)(b >> 1) & 3; RI_DROP(3);
        if (type == 0) {
            RI_DROP(nb & 7);
            in -= nb >> 3; b = 0; nb = 0;
            if (in + 4 > in_end) return -1;
            const uint32_t n = in[0] | (uint32_t)in[1] << 8, c = in[2] | (uint32_t)in[3] << 8;
            in += 4;
            if ((n ^ 0xFFFFu) != c || n > (uint32_t)(in_end - in) || n > (uint32_t)(out_end - out)) return -1;
            memcpy(out, in, n); in += n; out += n;
            continue;
        }
        if (type == 3) return -1;
        if (type == 1) {
            if (!st->fixed) {
                uint8_t lens[320];
                memset(lens, 8, 144); memset(lens + 144, 9, 112); memset(lens + 256, 7, 24); memset(lens + 280, 8, 8); memset(lens + 288, 5, 32);
                if (ri_tables(st, lens, 288, 32)) return -1;
                st->fixed = 1;
            }
        } else {
            static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
            uint8_t lens[320 + 140], cl[19] = { 0 };
            uint32_t pre[128], ps[19];
            const unsigned nlit = (unsigned)(b & 31) + 257, ndist = (unsigned)(b >> 5 & 31) + 1, ncl = (unsigned)(b >> 10 & 15) + 4;
            RI_DROP(14);
            st->fixed = 0;
            if (nlit > 286 || ndist > 30) return -1;
            for (unsigned i = 0; i < ncl; i++) {
                if (nb < 3) RI_REFILL();
                cl[order[i]] = (uint8_t)(b & 7); RI_DROP(3);
            }
            for (unsigned i = 0; i < 19; i++) ps[i] = i << 16;
            if (ri_build(pre, 7, 128, cl, 19, ps)) return -1;
            unsigned i = 0;
            while (i < nlit + ndist) {
                if (!RI_IN_OK()) return -1;
                RI_REFILL();
                const uint32_t e = pre[b & 127]; const unsigned s = e >> 16;
                RI_DROP(e & 0xFF);
                if (s < 16) { lens[i++] = (uint8_t)s; continue; }
                unsigned rep; uint8_t v = 0;
                if (s == 16) { if (!i) return -1; v = lens[i - 1]; rep = 3 + (unsigned)(b & 3); RI_DROP(2); }
                else if (s == 17) { rep = 3 + (unsigned)(b & 7); RI_DROP(3); }
                else { rep = 11 + (unsigned)(b & 127); RI_DROP(7); }
                memset(lens + i, v, rep); i += rep;
            }
            if (i != nlit + ndist || !lens[256] || ri_tables(st, lens, nlit, ndist)) return -1;
        }
        const uint32_t* const lt = st->lit; const uint32_t* const dt = st->dist;
        for (;;) {
            if (!RI_IN_OK() || out > out_end) return -1;
            RI_REFILL();                                         /* 56 bits or more */
            uint32_t e = lt[b & RI_MASK(RI_LBITS)];
            if (e & RI_LIT) {
                RI_DROP(e & 0xFF); *out++ = (uint8_t)(e >> 16);
                e = lt[b & RI_MASK(RI_LBITS)];
                if (e & RI_LIT) {
                    RI_DROP(e & 0xFF); *out++ = (uint8_t)(e >> 16);
                    e = lt[b & RI_MASK(RI_LBITS)];
                    if (e & RI_LIT) { RI_DROP(e & 0xFF); *out++ = (uint8_t)(e >> 16); continue; }
                }
                RI_REFILL();                                     /* e stays: its bits were there already */
            }
            if (e & RI_EXC) {
                if (e & RI_SUB) {
                    RI_DROP(RI_LBITS);
                    e = lt[(e >> 16) + (b & RI_MASK((e >> 8) & 15))];
                    if (e & RI_LIT) { RI_DROP(e & 0xFF); *out++ = (uint8_t)(e >> 16); continue; }
                }
                if (e & RI_EXC) {
                    if (!(e & RI_END)) return -1;
                    RI_DROP(e & 0xFF);
                    break;
                }
            }
            /* a length (15 + 5 bits at most) and a distance (15 + 13) */
            const uint32_t len = (e >> 16) + (uint32_t)((b & RI_MASK(e & 0xFF)) >> ((e >> 8) & 15));
            RI_DROP(e & 0xFF);
            uint32_t d = dt[b & RI_MASK(RI_DBITS)];
            if (d & RI_EXC) {
                if (!(d & RI_SUB)) return -1;
                RI_DROP(RI_DBITS);
                d = dt[(d >> 16) + (b & RI_MASK((d >> 8) & 15))];
                if (d & RI_EXC) return -1;
            }
            const uint32_t off = (d >> 16) + (uint32_t)((b & RI_MASK(d & 0xFF)) >> ((d >> 8) & 15));
            RI_DROP(d & 0xFF);
            if (off > (uint32_t)(out - out0)) return -1;
            const uint8_t* s = out - off; uint8_t* const stop = out + len;
            if (stop > out_end) return -1;
            if (off >= 16) {
                do { uint8_t v[16]; memcpy(v, s, 16); memcpy(out, v, 16); s += 16; out += 16; } while (out < stop);
            } else if (off >= 8) {
                do { const uint64_t v = ri_load64(s); memcpy(out, &v, 8); s += 8; out += 8; } while (out < stop);
            } else if (off == 1) {
                const uint64_t v = 0x0101010101010101ull * *s;
                do { memcpy(out, &v, 8); out += 8; } while (out < stop);
            } else {
                do { const uint64_t v = ri_load64(s); memcpy(out, &v, 8); s += off; out += off; } while (out < stop);   /* `off` good bytes a turn */
            }
            out = stop;
        }
    } while (!last);
    if (out > out_end || in - (nb >> 3) > in_end) return -1;
    return (int)(out - out0);
#undef RI_REFILL
#undef RI_DROP
#undef RI_MASK
#undef RI_IN_OK
}
#endif
