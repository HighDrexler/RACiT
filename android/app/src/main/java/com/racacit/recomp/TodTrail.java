package com.racacit.recomp;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;

/**
 * Tools of Destruction's map page: the ground the player has walked in a level. This game keeps no navigation
 * polygons beside its levels (A Crack in Time's map, LevelMap, draws those), so the map grows as Ratchet goes: a disc
 * for every 2-unit cell he passed through, shaded by its height as LevelMap shades the ground, kept per level in
 * tod/data/companion_map/<level>.bin so it carries over between sessions.
 *
 * The picture covers what was walked plus a margin; a step inside it is drawn straight in (a few discs), a step past
 * it redraws the picture larger. 1024 pixels on the long side at most, as LevelMap.
 */
final class TodTrail {
    /** Level id (tod_companion.cpp kFolders + 1) -> the folder (the file's name) and the name shown. */
    private static final String[] FOLDERS = { "", "metropolis", "cobalia", "fastoon", "fastoon_return", "cragmite ruins",
        "apogee space station", "imperial fight fest", "iris", "kerchu city", "meridian city", "pirate base", "rykan v",
        "sargasso", "slags_fleet", "stratus city", "zordoom prison", "space combat i", "space combat ii", "space combat iii" };
    private static final String[] NAMES = { "", "METROPOLIS, KERWAN", "COBALIA", "FASTOON", "FASTOON", "CRAGMITE RUINS",
        "APOGEE SPACE STATION", "IMPERIAL FIGHT FESTIVAL", "IRIS SUPERCOMPUTER", "KERCHU CITY", "MERIDIAN CITY",
        "PIRATE BASE", "RYKAN V", "SARGASSO", "SLAG'S FLEET", "STRATUS CITY, KORTOG", "ZORDOOM PRISON", "SPACE COMBAT",
        "SPACE COMBAT", "SPACE COMBAT" };

    private static final float CELL = 2f;          /* world units a cell */
    private static final float DISC = 2.6f;        /* a cell's disc radius, world units: neighbours overlap */
    private static final float JUMP = 12f;         /* a step longer than this between samples is a warp: not drawn */
    private static final int MAX_SIDE = 1024, MAX_CELLS = 120000, MAGIC = 0x54545231;   /* "TTR1" */
    private static final int LOW = 0xFF2A3F78, HIGH = 0xFF8CC4EE;   /* LevelMap's colours */

    final int level;
    private final File file;
    private final HashMap<Long, Float> cells = new HashMap<>();   /* cell (x << 32 | z) -> the highest y seen there */
    private boolean unsaved;
    private float lastX = Float.NaN, lastZ, lastY;

    /* the picture: world x/z of its top left, pixels a unit, the height range it was shaded for */
    Bitmap image;
    float x0, z0, scale;
    private float lo, hi;              /* the shading's range (2nd to 98th percentile) */
    private float yMin, yMax;          /* the heights drawn: a cell outside them redraws the picture */
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG);

    private TodTrail(int level, File file) {
        this.level = level; this.file = file;
        edge.setColor(0xFF101A30);
    }

    static boolean known(int level) { return level > 0 && level < FOLDERS.length; }
    static String name(int level) { return known(level) ? NAMES[level] : ""; }
    /** The level's folder under packed/levels; null when the level is not known. */
    static String folder(int level) { return known(level) ? FOLDERS[level] : null; }

    /** The level's map as kept so far (empty when none was). Reads a file: not on the UI thread. */
    static TodTrail load(File dir, int level) { return load(dir, level, FOLDERS[level]); }
    /** The same, for a game with its own level folders (Quest for Booty): the file is named after folder. */
    static TodTrail load(File dir, int level, String folder) {
        TodTrail t = new TodTrail(level, new File(dir, folder.replace(' ', '_') + ".bin"));
        if (t.file.isFile()) {
            try (DataInputStream in = new DataInputStream(new BufferedInputStream(new FileInputStream(t.file)))) {
                if (in.readInt() == MAGIC) {
                    int n = Math.min(in.readInt(), MAX_CELLS);
                    for (int i = 0; i < n; i++) {
                        long key = in.readLong(); float y = in.readFloat();
                        if (Float.isFinite(y)) t.cells.put(key, y);
                    }
                }
            } catch (IOException | RuntimeException damaged) { t.cells.clear(); }
        }
        t.redraw();
        return t;
    }

    boolean empty() { return cells.isEmpty(); }

    /** The player at x, y (up), z: the cells along the step from the last sample. True when the picture changed. */
    boolean add(float x, float y, float z) {
        if (!Float.isFinite(x) || !Float.isFinite(y) || !Float.isFinite(z) || Math.abs(x) > 1e5f || Math.abs(z) > 1e5f) return false;
        boolean changed = false;
        float fx = x, fy = y, fz = z;
        if (!Float.isNaN(lastX)) { fx = lastX; fy = lastY; fz = lastZ; }
        float d = (float) Math.hypot(x - fx, z - fz);
        if (d > JUMP) { fx = x; fy = y; fz = z; d = 0; }
        int steps = Math.max(1, (int) Math.ceil(d / (CELL * 0.5f)));
        ArrayList<Long> fresh = new ArrayList<>();
        for (int s = 0; s <= steps && cells.size() < MAX_CELLS; s++) {
            float t = (float) s / steps, px = fx + (x - fx) * t, py = fy + (y - fy) * t, pz = fz + (z - fz) * t;
            long key = key(px, pz);
            Float was = cells.get(key);
            if (was == null || py > was + 0.5f) { cells.put(key, py); fresh.add(key); }
        }
        lastX = x; lastY = y; lastZ = z;
        if (fresh.isEmpty()) return false;
        unsaved = true;
        /* inside the picture and its shading: draw the new discs in; otherwise draw it all again */
        boolean fits = image != null;
        for (int i = 0; fits && i < fresh.size(); i++) {
            long k = fresh.get(i);
            float cx = cx(k), cz = cz(k), cy = cells.get(k);
            if (cx - DISC < x0 || cz - DISC < z0 || (cx + DISC - x0) * scale >= image.getWidth() ||
                (cz + DISC - z0) * scale >= image.getHeight() || cy < yMin - 4 || cy > yMax + 4) fits = false;
        }
        if (fits) {
            Canvas c = new Canvas(image);
            for (long k : fresh) disc(c, cx(k), cz(k), cells.get(k));
            changed = true;
        } else changed = redraw();
        return changed;
    }

    /** A copy of the cells to save (taken on the UI thread; written elsewhere with write()). Null when nothing is new. */
    Map<Long, Float> unsaved() {
        if (!unsaved) return null;
        unsaved = false;
        return new HashMap<>(cells);
    }

    /** Writes a copy from unsaved() (any thread): a temporary file, then a rename. */
    void write(Map<Long, Float> copy) {
        if (copy == null) return;
        File dir = file.getParentFile(), tmp = new File(dir, file.getName() + ".tmp");
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) return;
        try (DataOutputStream out = new DataOutputStream(new BufferedOutputStream(new FileOutputStream(tmp)))) {
            out.writeInt(MAGIC); out.writeInt(copy.size());
            for (Map.Entry<Long, Float> e : copy.entrySet()) { out.writeLong(e.getKey()); out.writeFloat(e.getValue()); }
        } catch (IOException failed) { tmp.delete(); return; }
        if (!tmp.renameTo(file)) tmp.delete();
    }

    private static long key(float x, float z) {
        return ((long) Math.round(x / CELL)) << 32 | (Math.round(z / CELL) & 0xFFFFFFFFL);
    }
    private static float cx(long key) { return (int) (key >> 32) * CELL; }
    private static float cz(long key) { return (int) key * CELL; }

    private void disc(Canvas c, float x, float z, float y) {
        float t = hi > lo ? Math.max(0, Math.min(1, (y - lo) / (hi - lo))) : 0.5f;
        fill.setColor(mix(LOW, HIGH, t));
        float px = (x - x0) * scale, pz = (z - z0) * scale, r = DISC * scale;
        c.drawCircle(px, pz, r + Math.max(1f, scale * 0.6f), edge);
        c.drawCircle(px, pz, r, fill);
    }

    /** Draws every cell again, with a margin around them. */
    private boolean redraw() {
        if (cells.isEmpty()) { image = null; return false; }
        float minX = Float.MAX_VALUE, maxX = -Float.MAX_VALUE, minZ = Float.MAX_VALUE, maxZ = -Float.MAX_VALUE;
        float[] ys = new float[cells.size()];
        int i = 0;
        for (Map.Entry<Long, Float> e : cells.entrySet()) {
            float x = cx(e.getKey()), z = cz(e.getKey());
            minX = Math.min(minX, x); maxX = Math.max(maxX, x); minZ = Math.min(minZ, z); maxZ = Math.max(maxZ, z);
            ys[i++] = e.getValue();
        }
        java.util.Arrays.sort(ys);
        yMin = ys[0]; yMax = ys[ys.length - 1];
        lo = ys[Math.min(ys.length - 1, ys.length / 50)]; hi = ys[Math.max(0, ys.length - 1 - ys.length / 50)];
        if (hi - lo < 8) { float mid = (hi + lo) / 2; lo = mid - 4; hi = mid + 4; }
        float margin = 40;   /* room to walk on before the next redraw */
        float w = maxX - minX + 2 * margin, h = maxZ - minZ + 2 * margin;
        scale = Math.min(4f, MAX_SIDE / Math.max(w, h));
        x0 = minX - margin; z0 = minZ - margin;
        Bitmap b;
        try { b = Bitmap.createBitmap(Math.max(1, Math.round(w * scale)), Math.max(1, Math.round(h * scale)), Bitmap.Config.ARGB_8888); }
        catch (OutOfMemoryError low) { return false; }
        Canvas c = new Canvas(b);
        /* lowest first, as LevelMap: higher ground covers lower */
        ArrayList<Map.Entry<Long, Float>> order = new ArrayList<>(cells.entrySet());
        order.sort((a, bb) -> Float.compare(a.getValue(), bb.getValue()));
        for (Map.Entry<Long, Float> e : order) disc(c, cx(e.getKey()), cz(e.getKey()), e.getValue());
        image = b;
        return true;
    }

    private static int mix(int a, int b, float t) {
        int r = Math.round((a >> 16 & 0xFF) + ((b >> 16 & 0xFF) - (a >> 16 & 0xFF)) * t);
        int g = Math.round((a >> 8 & 0xFF) + ((b >> 8 & 0xFF) - (a >> 8 & 0xFF)) * t);
        int bl = Math.round((a & 0xFF) + ((b & 0xFF) - (a & 0xFF)) * t);
        return 0xFF000000 | r << 16 | g << 8 | bl;
    }
}
