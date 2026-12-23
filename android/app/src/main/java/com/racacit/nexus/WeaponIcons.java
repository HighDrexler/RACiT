package com.racacit.nexus;

import android.graphics.Bitmap;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;

/**
 * The weapon wheel's own pictures, read from the player's copy of the game: 64x64, one texture pack in
 * global_cached.psarc, by the game's own table (weapon id -> row). Two kinds: DXT1, white on black (its
 * brightness is the shape), and A8R8G8B8 (its alpha is). Kept here as alpha masks, so a Paint's colour tints them.
 */
final class WeaponIcons {
    private WeaponIcons() {}

    private static final String PACK = "/built/tuids/340/34068c590791cf44/";
    /** Weapon id -> row of the pack's texture table (the game's item records, through its image table). */
    static final int[] ROWS = { 8, 21, 7, 6, 18, 19, 16, 9, 17, 13, 14, 10, 85, 12, 142, 11 };
    /** The US names of the game's own text. 1 is Clank's (no weapon of Ratchet's). */
    private static final String[] NAMES = { "OMNIWRENCH", "CLANK", "SWINGSHOT", "OMNIBLASTER", "WARMONGER", "NIGHTMARE BOX",
        "MR. ZURKON", "VORTEX GRENADE", "WINTERIZER", "NETHER BLADES", "PLASMA STRIKER", "TEMPORAL REPULSOR", "NETHERBEAST",
        "FUSION GRENADE", "RYNO VII", "GRAV TETHER" };

    static String name(int weapon) { return weapon >= 0 && weapon < NAMES.length ? NAMES[weapon] : ""; }

    /** The pictures, null where one could not be read: the shape as grey. No Android
     *  types: it also runs on a desktop JVM. */
    static GlyphCore.Image[] images(File gameRoot) throws IOException {
        byte[] header, texel;
        try (Psarc p = new Psarc(new File(gameRoot, GlyphCore.ARCHIVE))) {
            header = p.read(PACK + "header.dat"); texel = p.read(PACK + "texel.dat");
        }
        if (header == null || texel == null) throw new IOException("the game's icons were not found in global_cached");
        int[] rows = GlyphCore.section(header, 0x5200), pages = GlyphCore.section(texel, 0x5300);
        if (rows == null || pages == null) throw new IOException("unexpected icon layout");
        GlyphCore.Image[] out = new GlyphCore.Image[ROWS.length];
        for (int id = 0; id < ROWS.length; id++) {
            if (ROWS[id] >= rows[2]) continue;
            GlyphCore.Image im = GlyphCore.decodePage(header, rows[0] + ROWS[id] * 0x20, texel, pages[0]);
            if (im == null) continue;
            boolean clear = false;                     /* has it an alpha channel in use: then that is the shape */
            for (int c : im.argb) if (c >>> 24 < 128) { clear = true; break; }
            for (int i = 0; i < im.argb.length; i++) {
                int c = im.argb[i], v = clear ? c >>> 24 : Math.max(c >> 16 & 0xFF, Math.max(c >> 8 & 0xFF, c & 0xFF));
                im.argb[i] = 0xFF000000 | v << 16 | v << 8 | v;
            }
            out[id] = im;
        }
        return out;
    }

    /** One mask per weapon id, null where a picture could not be read. */
    static Bitmap[] load(File gameRoot) throws IOException {
        GlyphCore.Image[] im = images(gameRoot);
        Bitmap[] out = new Bitmap[im.length];
        for (int id = 0; id < im.length; id++) if (im[id] != null) out[id] = mask(im[id]);
        return out;
    }

    private static Bitmap mask(GlyphCore.Image im) {
        byte[] a = new byte[im.w * im.h];
        for (int i = 0; i < a.length; i++) a[i] = (byte) (im.argb[i] & 0xFF);
        Bitmap b = Bitmap.createBitmap(im.w, im.h, Bitmap.Config.ALPHA_8);
        b.copyPixelsFromBuffer(ByteBuffer.wrap(a));
        return b;
    }
}
