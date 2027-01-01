package com.racacit.recomp;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Shader;
import android.graphics.drawable.Icon;

/**
 * A home screen shortcut for each game ("Add shortcut" on its page). It opens the launcher with the game's name
 * (EXTRA_PLAY), which starts that game as Play does: the save backup and the settings, mods and driver chosen in the
 * launcher, read at every start; the shortcut holds none of its own. The launcher then closes, so leaving the game leads
 * back to the home screen.
 *
 * The icon is cut from the key art of the player's own copy of the game; nothing of the games comes with the app.
 */
public final class Shortcuts {
    private Shortcuts() {}

    /** On the launcher's intent: start this game now ("tod", "qfb", "acit", "nexus"). */
    public static final String EXTRA_PLAY = "play";
    /** On a game's intent: a shortcut started it (TodActivity.leave then does not open the launcher). */
    public static final String EXTRA_FROM_SHORTCUT = "from_shortcut";

    /** Asks the home screen to add it (UI thread); the home screen asks the player. Null, or why that cannot be done. */
    public static String add(Activity a, String key, String name, Bitmap icon) {
        ShortcutManager m = a.getSystemService(ShortcutManager.class);
        String manual = "This device's home screen does not take shortcuts from apps. Another home screen app may.";
        if (m == null || !m.isRequestPinShortcutSupported()) return manual;
        Intent i = new Intent(Intent.ACTION_MAIN).setClass(a, LauncherActivity.class).putExtra(EXTRA_PLAY, key);
        ShortcutInfo.Builder b = new ShortcutInfo.Builder(a, "play_" + key).setShortLabel(name).setLongLabel(name)
                .setActivity(new ComponentName(a, LauncherActivity.class)).setIntent(i);
        b.setIcon(icon != null ? Icon.createWithAdaptiveBitmap(icon) : Icon.createWithResource(a, R.mipmap.ic_launcher));
        try {
            ShortcutInfo s = b.build();
            /* one that is on the home screen already gets the new picture and name */
            for (ShortcutInfo p : m.getPinnedShortcuts())
                if (p.getId().equals(s.getId())) { m.updateShortcuts(java.util.Collections.singletonList(s)); break; }
            return m.requestPinShortcut(s, null) ? null : manual;
        } catch (IllegalArgumentException | IllegalStateException e) {
            return "Android did not make the shortcut: " + e.getMessage();
        }
    }

    /**
     * An adaptive icon's picture (108 dp square, of which the middle 72 dp show) from the key art: a square around the
     * heroes, as in the Windows launcher (launcher/src/app.cpp kIconCuts). Beyond the art's edges it is mirrored; that
     * part shows only while a home screen moves the icon.
     */
    public static Bitmap icon(String key, Bitmap art) {
        if (art == null) return null;
        final float cx, cy, side;   /* in fractions of the art's height */
        switch (key) {
            case "tod": cx = 1.17f; cy = 0.46f; side = 0.92f; break;
            case "qfb": cx = 1.36f; cy = 0.46f; side = 0.74f; break;
            case "acit": cx = 1.46f; cy = 0.56f; side = 0.76f; break;
            case "nexus": cx = 1.31f; cy = 0.62f; side = 0.72f; break;
            default: cx = 0.89f; cy = 0.5f; side = 0.9f; break;
        }
        final int n = 432;
        final float shown = n * 72f / 108f, h = art.getHeight(), scale = shown / (side * h);
        final float s = side * h, x = Math.max(s / 2, Math.min(cx * h, art.getWidth() - s / 2)), y = Math.max(s / 2, Math.min(cy * h, h - s / 2));
        Bitmap out = Bitmap.createBitmap(n, n, Bitmap.Config.ARGB_8888);
        BitmapShader sh = new BitmapShader(art, Shader.TileMode.MIRROR, Shader.TileMode.MIRROR);
        Matrix m = new Matrix();
        m.setScale(scale, scale);
        m.postTranslate(n / 2f - x * scale, n / 2f - y * scale);
        sh.setLocalMatrix(m);
        Paint p = new Paint(Paint.FILTER_BITMAP_FLAG);
        p.setShader(sh);
        new Canvas(out).drawRect(0, 0, n, n, p);
        return out;
    }

    /** The game's screen comes back if it runs already (Home, then the shortcut again); false: it has none. */
    public static boolean resume(Activity a, Class<?> game) {
        ActivityManager m = (ActivityManager) a.getSystemService(Context.ACTIVITY_SERVICE);
        if (m == null) return false;
        try {
            for (ActivityManager.AppTask t : m.getAppTasks()) {
                ComponentName c = t.getTaskInfo().baseActivity;
                if (c != null && c.getClassName().equals(game.getName())) { t.moveToFront(); return true; }
            }
        } catch (RuntimeException e) { android.util.Log.w("racit", "shortcut: " + e); }
        return false;
    }

    /** The launcher's own task goes, with every page in it: the game that a shortcut started stays alone. */
    public static void closeLauncher(Activity a) {
        ActivityManager m = (ActivityManager) a.getSystemService(Context.ACTIVITY_SERVICE);
        try {
            if (m != null) for (ActivityManager.AppTask t : m.getAppTasks())
                if (t.getTaskInfo().id == a.getTaskId()) { t.finishAndRemoveTask(); return; }
        } catch (RuntimeException e) { android.util.Log.w("racit", "shortcut: " + e); }
        a.finish();
    }
}
