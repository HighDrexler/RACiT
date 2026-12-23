package com.racacit.nexus;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;

/**
 * The map page: the level's own collision mesh, seen from above. The level_cached.psarc of a level holds one
 * built/levels/[folder]/[region]/collision.dat per region (all of them are drawn: the regions share one space). Its
 * layout (read from the files, 2026-12-22; checked on every region of every level: each face's indices in range, each
 * object's box matching its decoded mesh):
 *   file    an IGHW section file; section 0x2900 is the collision: offsets below are from its start
 *   header  u32 the rows' offset, the row count, the meshes' base, their size
 *   rows    0x80 bytes each: the box (+0x00, +0x10), the mesh's offset from the base at +0x20, its size in the high 16
 *           bits of +0x24, its object at +0x28 (0: none), three axis rows at +0x30 (x, y, z, 0: local to world, with the scale), the position at +0x60,
 *           a sphere at +0x70
 *   mesh    u16 vertex count, vertex offset, 1, face count, face offset; at the vertex offset an origin (3 x s32), then
 *           the vertices in groups of 8 (x[8], y[8], z[8] as u16, the group's vertices 0-7 in slots 0 2 4 6 1 3 5 7:
 *           found by the order in which every box's faces close): local = (q + origin) / 1024; the faces are u32 words,
 *           three 9-bit vertex indices (bits 26-18, 17-9, 8-0) under a 5-bit surface kind
 * Kept: the faces that are not walls (|normal y| at least 0.3), in 1/8 units, with a grid over them. The page draws
 * the whole level once (full) or the ground around the player below his head (render with a cut): per pixel the highest
 * surface, shaded by its height and lit from the upper left, ledges outlined. No Android types: it also runs on a
 * desktop JVM.
 */
final class CollisionMap {
    /* Level id (game/nexus_state.cpp, the order of discord_rpc.cpp's nexus_level_index) -> the folder under
     * packed/levels and the name shown (the game's own places). 0: starting up; 1: the main menu, no map. */
    private static final String[] FOLDERS = { null, null, "prison_transport", "meridian_city", "haunted_city", "swamp_wasteland",
        "battle_arena", "vendra_homeworld", null };   /* 8, Clank's puzzles: a side view, its mesh holds no ground */
    private static final String[] NAMES = { "", "", "THE PRISON TRANSPORT", "MERIDIAN CITY, IGLIAK", "WEEBLESNOG CITY, SILOX",
        "HAGROW SWAMPLAND, THRAM", "DESTRUCTAPALOOZA, KRAGG", "PLANET YEREK", "THE NETHERVERSE" };

    /** The level's folder under packed/levels; null: none. */
    static String folder(int level) { return level > 0 && level < FOLDERS.length ? FOLDERS[level] : null; }
    static String name(int level) { return level > 0 && level < NAMES.length ? NAMES[level] : ""; }

    private static final float Q = 8f;               /* stored units a world unit */
    private static final int CELL = 256;             /* the grid's cell: 32 world units, in stored units */
    private static final float FLOOR = -300f;        /* a face lower than this is a catch plane under the level, not ground */
    private static final float WALL = 0.3f;          /* |normal y| below this: a wall, not kept */
    private static final float LEDGE = 1.2f;         /* a drop this high (world units) to a neighbour pixel is outlined */
    private static final int EDGE = 0xFF101A30, LOW = 0xFF2A3F78, HIGH = 0xFF8CC4EE;   /* deep navy to pale blue */

    final int level;
    private final short[] t;                         /* 9 a face: x0 y0 z0 x1 y1 z1 x2 y2 z2 */
    private final int n;
    private final int gx0, gz0, gw, gh;              /* the grid: first cell, cells across */
    private final int[] start, items;                /* the faces over each cell */
    private final int[] seen;                        /* render: the pass a face was last drawn in */
    private int pass;
    /** Most of the level (its faces' middles, 1st to 99th percentile, plus a margin) and the heights it spans. */
    final float x0, z0, x1, z1, lo, hi;

    /** The level's map from the player's copy of the game. Reads and decodes a few MB: not on the UI thread. */
    static CollisionMap load(File archive, String folder, int level) throws IOException {
        Faces out = new Faces();
        String head = "/built/levels/" + folder + "/", bad = null;
        try (Psarc p = new Psarc(archive)) {
            for (String name : p.names) {
                String at = name.startsWith("/") ? name : "/" + name;
                if (!at.startsWith(head) || !at.endsWith("/collision.dat")) continue;
                byte[] d = p.read(name);
                if (d == null) continue;
                try { parse(d, at.substring(head.length()), out); }
                catch (IOException odd) { bad = odd.getMessage(); }   /* one region the page cannot draw: the others still show */
            }
        }
        if (out.n == 0) throw new IOException(bad != null ? bad : folder + " has no collision.dat");
        return new CollisionMap(level, Arrays.copyOf(out.t, out.n * 9), out.n);
    }

    /** The faces of the regions read so far. */
    static final class Faces { short[] t = new short[9 * 65536]; int n; }

    /** Adds one region's floors to out. */
    static void parse(byte[] file, String what, Faces to) throws IOException {
        int[] at = file.length < 0x20 ? null : GlyphCore.section(file, 0x2900);
        if (at == null) throw new IOException(what + ": no collision section");
        final int z = at[0];                           /* the section's start */
        final byte[] d = file;
        if (z < 0 || (long) z + 0x80 > d.length) throw new IOException(what + ": the collision section is too short");
        int rows = be32(d, z), count = be32(d, z + 4), base = be32(d, z + 8);
        if (count == 0) return;
        if (rows < 0x10 || count < 0 || count > 400000 || (long) z + rows + (long) count * 0x80 > d.length || base <= 0 || (long) z + base >= d.length)
            throw new IOException(what + ": unexpected collision layout");
        short[] out = to.t;
        float[] wx = new float[512], wy = new float[512], wz = new float[512];
        int nf = to.n;
        for (int r = 0; r < count; r++) {
            int e = z + rows + r * 0x80, o = e + 0x30;
            float a0 = f(d, o), a1 = f(d, o + 4), a2 = f(d, o + 8), b0 = f(d, o + 16), b1 = f(d, o + 20), b2 = f(d, o + 24);
            float c0 = f(d, o + 32), c1 = f(d, o + 36), c2 = f(d, o + 40), px = f(d, o + 48), py = f(d, o + 52), pz = f(d, o + 56);
            long m = (long) z + base + (be32(d, e + 0x20) & 0xFFFFFFFFL);
            int size = be32(d, e + 0x24) >>> 16;
            if (size < 16 || m + size > d.length) continue;
            /* a flat sheet with no object behind it (+0x28 = 0): the swamp's flight ceilings, catch planes */
            if (be32(d, e + 0x28) == 0 && f(d, e + 0x14) - f(d, e + 4) < 1) continue;
            int mi = (int) m;
            int nv = be16(d, mi), vo = be16(d, mi + 2), fc = be16(d, mi + 6), fo = be16(d, mi + 8);
            if (nv == 0 || nv > 512 || fc == 0 || vo + 16 + ((nv + 7) >> 3) * 0x30 > size || fo + fc * 4 > size) continue;
            int ox = be32(d, mi + vo), oy = be32(d, mi + vo + 4), oz = be32(d, mi + vo + 8);
            for (int i = 0; i < nv; i++) {
                int b = mi + vo + 16 + (i >> 3) * 0x30 + ((i << 1 | i >> 2 & 1) & 7) * 2;   /* even slots, then odd */
                float lx = (be16(d, b) + ox) / 1024f, ly = (be16(d, b + 16) + oy) / 1024f, lz = (be16(d, b + 32) + oz) / 1024f;
                wx[i] = px + lx * a0 + ly * b0 + lz * c0;
                wy[i] = py + lx * a1 + ly * b1 + lz * c1;
                wz[i] = pz + lx * a2 + ly * b2 + lz * c2;
            }
            for (int k = 0; k < fc; k++) {
                int w = be32(d, mi + fo + 4 * k), ia = w >>> 18 & 0x1FF, ib = w >>> 9 & 0x1FF, ic = w & 0x1FF;
                if (ia >= nv || ib >= nv || ic >= nv) continue;
                float ux = wx[ib] - wx[ia], uy = wy[ib] - wy[ia], uz = wz[ib] - wz[ia];
                float vx = wx[ic] - wx[ia], vy = wy[ic] - wy[ia], vz = wz[ic] - wz[ia];
                float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                float len = (float) Math.sqrt(nx * nx + ny * ny + nz * nz);
                if (!(len > 1e-6f) || Math.abs(ny) < WALL * len) continue;
                if (!fits(wx[ia], wy[ia], wz[ia]) || !fits(wx[ib], wy[ib], wz[ib]) || !fits(wx[ic], wy[ic], wz[ic])) continue;
                if (Math.max(wy[ia], Math.max(wy[ib], wy[ic])) < FLOOR) continue;
                if (nf * 9 + 9 > out.length) out = Arrays.copyOf(out, out.length * 2);
                int q = nf * 9;
                out[q] = s(wx[ia]); out[q + 1] = s(wy[ia]); out[q + 2] = s(wz[ia]);
                out[q + 3] = s(wx[ib]); out[q + 4] = s(wy[ib]); out[q + 5] = s(wz[ib]);
                out[q + 6] = s(wx[ic]); out[q + 7] = s(wy[ic]); out[q + 8] = s(wz[ic]);
                nf++;
            }
        }
        to.t = out; to.n = nf;
    }

    private CollisionMap(int level, short[] t, int n) {
        this.level = level; this.t = t; this.n = n;
        int minX = Integer.MAX_VALUE, maxX = Integer.MIN_VALUE, minZ = Integer.MAX_VALUE, maxZ = Integer.MIN_VALUE;
        for (int i = 0; i < n * 9; i += 3) {
            minX = Math.min(minX, t[i]); maxX = Math.max(maxX, t[i]); minZ = Math.min(minZ, t[i + 2]); maxZ = Math.max(maxZ, t[i + 2]);
        }
        gx0 = Math.floorDiv(minX, CELL); gz0 = Math.floorDiv(minZ, CELL);
        gw = Math.floorDiv(maxX, CELL) - gx0 + 1; gh = Math.floorDiv(maxZ, CELL) - gz0 + 1;
        /* the faces over each cell: counted, then placed (a face is in every cell its box covers) */
        start = new int[gw * gh + 1];
        int[] dst = null, fill = null;
        for (int pass2 = 0; pass2 < 2; pass2++) {
            if (pass2 == 1) { fill = Arrays.copyOf(start, start.length); dst = new int[start[gw * gh]]; }
            for (int f = 0; f < n; f++) {
                int o = f * 9;
                int cx0 = Math.floorDiv(min3(t[o], t[o + 3], t[o + 6]), CELL) - gx0, cx1 = Math.floorDiv(max3(t[o], t[o + 3], t[o + 6]), CELL) - gx0;
                int cz0 = Math.floorDiv(min3(t[o + 2], t[o + 5], t[o + 8]), CELL) - gz0, cz1 = Math.floorDiv(max3(t[o + 2], t[o + 5], t[o + 8]), CELL) - gz0;
                for (int cz = cz0; cz <= cz1; cz++)
                    for (int cx = cx0; cx <= cx1; cx++) {
                        if (pass2 == 0) start[cz * gw + cx + 1]++; else dst[fill[cz * gw + cx]++] = f;
                    }
            }
            if (pass2 == 0) for (int i = 1; i < start.length; i++) start[i] += start[i - 1];
        }
        items = dst;
        seen = new int[n];
        /* the view of the whole level and the shading's heights: from up to 40000 faces' middles */
        int step = Math.max(1, n / 40000), k = 0, m = (n + step - 1) / step;
        float[] xs = new float[m], zs = new float[m], ys = new float[m];
        for (int f = 0; f < n && k < m; f += step, k++) {
            int o = f * 9;
            xs[k] = (t[o] + t[o + 3] + t[o + 6]) / (3 * Q); ys[k] = (t[o + 1] + t[o + 4] + t[o + 7]) / (3 * Q); zs[k] = (t[o + 2] + t[o + 5] + t[o + 8]) / (3 * Q);
        }
        Arrays.sort(xs, 0, k); Arrays.sort(zs, 0, k); Arrays.sort(ys, 0, k);
        float margin = 12;
        x0 = xs[k / 100] - margin; x1 = xs[k - 1 - k / 100] + margin; z0 = zs[k / 100] - margin; z1 = zs[k - 1 - k / 100] + margin;
        float l = ys[k / 50], h = ys[k - 1 - k / 50];
        if (h - l < 8) { float mid = (h + l) / 2; l = mid - 4; h = mid + 4; }
        lo = l; hi = h;
    }

    /** The whole level, at most maxSide pixels on its long side: the pixels (ARGB, 0 where there is nothing); geo gets
     *  the picture's world x and z at its top left, its pixels a unit, its width and height. */
    int[] full(int maxSide, float[] geo) {
        float w = x1 - x0, h = z1 - z0, s = maxSide / Math.max(w, h);
        int pw = Math.max(1, Math.round(w * s)), ph = Math.max(1, Math.round(h * s));
        int[] px = new int[pw * ph];
        render(px, new float[pw * ph], pw, ph, x0, z0, s, Float.POSITIVE_INFINITY, Float.NaN);
        geo[0] = x0; geo[1] = z0; geo[2] = s; geo[3] = pw; geo[4] = ph;
        return px;
    }

    /** Draws the world box from (wx0, wz0), scale pixels a unit, w x h pixels, into px (ARGB, 0 where there is nothing):
     *  per pixel the highest surface whose middle is at most cut high. refY NaN: shaded by the level's heights (lo..hi);
     *  else by the height against refY (the player's: his floor mid-light, lower ground darker). hb: w x h scratch. */
    synchronized void render(int[] px, float[] hb, int w, int h, float wx0, float wz0, float scale, float cut, float refY) {
        Arrays.fill(hb, 0, w * h, Float.NEGATIVE_INFINITY);
        int qx0 = (int) Math.floor(wx0 * Q), qz0 = (int) Math.floor(wz0 * Q);
        int cx0 = Math.max(0, Math.floorDiv(qx0, CELL) - gx0), cx1 = Math.min(gw - 1, Math.floorDiv((int) Math.floor((wx0 + w / scale) * Q), CELL) - gx0);
        int cz0 = Math.max(0, Math.floorDiv(qz0, CELL) - gz0), cz1 = Math.min(gh - 1, Math.floorDiv((int) Math.floor((wz0 + h / scale) * Q), CELL) - gz0);
        if (++pass == 0) { Arrays.fill(seen, 0); pass = 1; }
        float k = scale / Q, cutQ = cut * Q * 3;
        for (int cz = cz0; cz <= cz1; cz++)
            for (int cx = cx0; cx <= cx1; cx++) {
                int c = cz * gw + cx;
                for (int it = start[c]; it < start[c + 1]; it++) {
                    int f = items[it];
                    if (seen[f] == pass) continue;
                    seen[f] = pass;
                    int o = f * 9;
                    if (t[o + 1] + t[o + 4] + t[o + 7] > cutQ) continue;
                    raster(hb, w, h, t[o] * k - wx0 * scale, t[o + 2] * k - wz0 * scale, t[o + 1] / Q,
                           t[o + 3] * k - wx0 * scale, t[o + 5] * k - wz0 * scale, t[o + 4] / Q,
                           t[o + 6] * k - wx0 * scale, t[o + 8] * k - wz0 * scale, t[o + 7] / Q);
                }
            }
        shade(px, hb, w, h, scale, refY);
    }

    /** One face into the height buffer: the highest height per pixel (its centre inside the face); a face smaller than a
     *  pixel marks the pixel under its middle. */
    private static void raster(float[] hb, int w, int h, float ax, float az, float ay, float bx, float bz, float by,
                               float cx, float cz, float cy) {
        float minx = Math.min(ax, Math.min(bx, cx)), maxx = Math.max(ax, Math.max(bx, cx));
        float minz = Math.min(az, Math.min(bz, cz)), maxz = Math.max(az, Math.max(bz, cz));
        if (maxx < 0 || maxz < 0 || minx >= w || minz >= h) return;
        float area = (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
        if (Math.abs(area) < 1f || (maxx - minx < 1f && maxz - minz < 1f)) {
            int i = (int) Math.floor((ax + bx + cx) / 3), j = (int) Math.floor((az + bz + cz) / 3);
            if (i >= 0 && i < w && j >= 0 && j < h) { float y = (ay + by + cy) / 3; int q = j * w + i; if (y > hb[q]) hb[q] = y; }
            return;
        }
        int i0 = Math.max(0, (int) Math.floor(minx)), i1 = Math.min(w - 1, (int) Math.floor(maxx));
        int j0 = Math.max(0, (int) Math.floor(minz)), j1 = Math.min(h - 1, (int) Math.floor(maxz));
        float ia = 1f / area, e = -0.02f;
        for (int j = j0; j <= j1; j++) {
            float pz = j + 0.5f;
            int row = j * w;
            for (int i = i0; i <= i1; i++) {
                float pxx = i + 0.5f;
                float wa = ((bx - pxx) * (cz - pz) - (bz - pz) * (cx - pxx)) * ia;
                if (wa < e) continue;
                float wb = ((cx - pxx) * (az - pz) - (cz - pz) * (ax - pxx)) * ia;
                if (wb < e || 1 - wa - wb < e) continue;
                float y = wa * ay + wb * by + (1 - wa - wb) * cy;
                if (y > hb[row + i]) hb[row + i] = y;
            }
        }
    }

    /** Heights to colours: navy to pale blue by height, lit from the upper left, ledges and borders outlined. */
    private void shade(int[] px, float[] hb, int w, int h, float scale, float refY) {
        final float ninf = Float.NEGATIVE_INFINITY, span = hi - lo;
        final boolean rel = !Float.isNaN(refY);
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) {
                int q = j * w + i;
                float y = hb[q];
                if (y == ninf) { px[q] = 0; continue; }
                float l = i > 0 ? hb[q - 1] : ninf, r = i < w - 1 ? hb[q + 1] : ninf;
                float u = j > 0 ? hb[q - w] : ninf, dn = j < h - 1 ? hb[q + w] : ninf;
                if (y - l > LEDGE || y - r > LEDGE || y - u > LEDGE || y - dn > LEDGE) { px[q] = EDGE; continue; }
                float tt = rel ? 0.6f + (y - refY) / 24f : (y - lo) / span;
                tt = Math.max(0, Math.min(1, tt));
                float ul = i > 0 && j > 0 ? hb[q - w - 1] : y, dr = i < w - 1 && j < h - 1 ? hb[q + w + 1] : y;
                if (ul == ninf) ul = y;
                if (dr == ninf) dr = y;
                float light = Math.max(0.6f, Math.min(1.3f, 1f + 0.45f * (ul - dr) * scale / 2.83f));
                px[q] = lit(mix(LOW, HIGH, tt), light);
            }
    }

    private static boolean fits(float x, float y, float z) {
        return Math.abs(x) < 4080f && Math.abs(y) < 4080f && Math.abs(z) < 4080f;
    }
    private static short s(float v) { return (short) Math.round(v * Q); }
    private static int min3(int a, int b, int c) { return Math.min(a, Math.min(b, c)); }
    private static int max3(int a, int b, int c) { return Math.max(a, Math.max(b, c)); }
    private static float f(byte[] d, int o) { return Float.intBitsToFloat(be32(d, o)); }
    private static int be32(byte[] d, int o) {
        return (d[o] & 0xFF) << 24 | (d[o + 1] & 0xFF) << 16 | (d[o + 2] & 0xFF) << 8 | (d[o + 3] & 0xFF);
    }
    private static int be16(byte[] d, int o) { return (d[o] & 0xFF) << 8 | (d[o + 1] & 0xFF); }

    private static int mix(int a, int b, float t) {
        int r = Math.round((a >> 16 & 0xFF) + ((b >> 16 & 0xFF) - (a >> 16 & 0xFF)) * t);
        int g = Math.round((a >> 8 & 0xFF) + ((b >> 8 & 0xFF) - (a >> 8 & 0xFF)) * t);
        int bl = Math.round((a & 0xFF) + ((b & 0xFF) - (a & 0xFF)) * t);
        return 0xFF000000 | r << 16 | g << 8 | bl;
    }
    private static int lit(int c, float k) {
        int r = Math.min(255, Math.round((c >> 16 & 0xFF) * k)), g = Math.min(255, Math.round((c >> 8 & 0xFF) * k));
        int b = Math.min(255, Math.round((c & 0xFF) * k));
        return 0xFF000000 | r << 16 | g << 8 | b;
    }
}
