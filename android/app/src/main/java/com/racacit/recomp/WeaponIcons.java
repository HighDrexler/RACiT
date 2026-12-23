package com.racacit.recomp;

import android.graphics.Bitmap;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;

/**
 * The quick select's own icons, read from the player's copy of the game. The
 * menu asks for img://icon_<id>; those are 64x64 DXT1 pictures, white on black
 * for the game to tint, in one texture pack in global_cached.psarc. Kept here
 * as alpha masks, so a Paint's colour does the same job.
 */
final class WeaponIcons {
    private WeaponIcons() {}

    private static final String PACK = "/built/tuids/340/34068c590791cf44/";
    /** Weapon id -> row of the pack's texture table (the game's item records, +4, through its image table). */
    private static final int[] ROWS = { 26, 117, 45, 21, 23, 116, 22, 112, 118, 109, 111, 107, 119, 114, 24, 110,
                                        113, 108, 115, 25, 121, 120, 196 };
    /** The US names, at level 1. WPN_BOOPER's name is not known; it was not seen on a quick select. */
    private static final String[] NAMES = { "OMNIWRENCH", "TIME BOMB", "MR. ZURKON", "BUZZ BLADES", "NEGOTIATOR", "SONIC ERUPTOR",
        "MAG-NET LAUNCHER", "CRYOMINE GLOVE", "PLASMA STRIKER", "DYNAMO OF DOOM", "RIFT INDUCER 5000", "TESLA SPIKES",
        "GROOVITRON GLOVE", "CHIMP-O-MATIC", "RYNO V", "SPIRAL OF DEATH", "CONSTRUCTO PISTOL", "CONSTRUCTO BOMB",
        "CONSTRUCTO SHOTGUN", "SWINGSHOT", "OMNISOAKER", "HOVERBOOTS", "BOOPER" };

    static String name(int weapon) { return weapon >= 0 && weapon < NAMES.length ? NAMES[weapon] : ""; }

    /** One mask per weapon id, null where a picture could not be read. */
    static Bitmap[] load(File gameRoot) throws IOException {
        byte[] header, texel;
        try (Psarc p = new Psarc(new File(gameRoot, GlyphCore.ARCHIVE))) {
            header = p.read(PACK + "header.dat"); texel = p.read(PACK + "texel.dat");
        }
        if (header == null || texel == null) throw new IOException("the game's icons were not found in global_cached");
        int[] rows = GlyphCore.section(header, 0x5200), pages = GlyphCore.section(texel, 0x5300);
        if (rows == null || pages == null) throw new IOException("unexpected icon layout");
        Bitmap[] out = new Bitmap[ROWS.length];
        for (int id = 0; id < ROWS.length; id++) {
            if (ROWS[id] >= rows[2]) continue;
            out[id] = mask(GlyphCore.decodePage(header, rows[0] + ROWS[id] * 0x20, texel, pages[0]));
        }
        return out;
    }

    /* ---- Tools of Destruction: the same page, its own pictures -------------------------------------------------- */

    /** Weapon id (the Lua WPN_* order) -> record of the HUD's texture pack: the game's own table (the set-up code at
     *  0x2747E0, one call per weapon). -1: the game has no ring picture for it (Geo-Laser, Robo-Wings, Magcycle). */
    static final int[] TOD_ROWS = { 60, 83, 82, 54, 56, 24, 49, 19, 31, 48, 53, 44, 43, 42, 50, 52, 84, 27, 28, 37, 41, 34, 57,
                                    59, 39, 55, -1, 32, -1, -1, 40, 29 };

    /** Quest for Booty's, by its WPN_* id: the same HUD pack, the rows from its own set-up code (0x1A6A24, one call
     *  per weapon, as ToD's; checked 2026-12-20 by drawing all 15 from the US copy). */
    static final int[] QFB_ROWS = { 57, 19, 80, 79, 51, 53, 46, 31, 41, 40, 36, 52, 32, 37, 29 };

    /** ToD's pictures as they are in hud.tp (64x64 DXT5: white, shaded in grey, on a clear ground), null where one is
     *  missing. No Android types: it also runs on a desktop JVM. */
    static GlyphCore.Image[] todImages(File gameRoot) throws IOException {
        return hudImages(new File(gameRoot, GlyphCore.ARCHIVE), TOD_ROWS);
    }

    /** The pictures of hud.tp in the archive (global_cached.psarc), by the table's rows (-1: none). */
    static GlyphCore.Image[] hudImages(File archive, int[] table) throws IOException {
        byte[] header, texel;
        try (Psarc p = new Psarc(archive)) {
            header = p.read("/processed/texpacks/hud.tph"); texel = p.read("/processed/texpacks/hud.tp");
        }
        if (header == null || texel == null) throw new IOException("the game's HUD pictures were not found in global_cached");
        int[] rows = GlyphCore.section(header, 0x5200), pages = GlyphCore.section(texel, 0x5300);
        if (rows == null || pages == null) throw new IOException("unexpected HUD picture layout");
        GlyphCore.Image[] out = new GlyphCore.Image[table.length];
        for (int id = 0; id < out.length; id++)
            if (table[id] >= 0 && table[id] < rows[2]) out[id] = GlyphCore.decodePage(header, rows[0] + table[id] * 0x20, texel, pages[0]);
        return out;
    }

    /** One mask per weapon id for Tools of Destruction: the picture's shading times its own alpha. */
    static Bitmap[] loadTod(File gameRoot) throws IOException { return hudMasks(todImages(gameRoot)); }

    /** The same for Quest for Booty, from its global_cached.psarc (a Store copy keeps USRDIR at the top). */
    static Bitmap[] loadQfb(File archive) throws IOException { return hudMasks(hudImages(archive, QFB_ROWS)); }

    private static Bitmap[] hudMasks(GlyphCore.Image[] im) {
        Bitmap[] out = new Bitmap[im.length];
        for (int id = 0; id < im.length; id++) {
            if (im[id] == null) continue;
            int[] px = im[id].argb;
            for (int i = 0; i < px.length; i++) {
                int c = px[i], v = Math.max(c >> 16 & 0xFF, Math.max(c >> 8 & 0xFF, c & 0xFF)) * (c >>> 24) / 255;
                px[i] = v << 16 | v << 8 | v;
            }
            out[id] = mask(im[id]);
        }
        return out;
    }

    private static Bitmap mask(GlyphCore.Image im) {
        byte[] a = new byte[im.w * im.h];
        for (int i = 0; i < a.length; i++) {
            int c = im.argb[i];
            a[i] = (byte) Math.max(c >> 16 & 0xFF, Math.max(c >> 8 & 0xFF, c & 0xFF));
        }
        Bitmap b = Bitmap.createBitmap(im.w, im.h, Bitmap.Config.ALPHA_8);
        b.copyPixelsFromBuffer(ByteBuffer.wrap(a));
        return b;
    }
}
