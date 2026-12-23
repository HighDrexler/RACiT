package com.racacit.recomp;

import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;

import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/*
 * Tools of Destruction's first-start graphics defaults by GPU class (2026-12-19).
 *
 * The template (assets/tod.default.ini) is right for an Adreno 730 or newer: native 720p, 4x anisotropic filtering, a 60 fps
 * target. On the Thor (Adreno 740) the Metropolis start takes ~17 ms of GPU a frame, ~90 % of it a fixed cost per draw (pixels
 * ~1 %, vertices ~7 %: RACACIT_GPU_EXP 2 and 1 on 2026-12-19), so resolution is nearly free there. An older GPU (Adreno 6xx,
 * Mali before G715) has a fraction of that fill rate and texture rate: it starts at 540p and 2x filtering. Only the tod.ini
 * written on the very first start gets this; every later choice on the Graphics page is the player's.
 * The frame-rate target is never lowered: a slower device shows fewer frames, it is not capped.
 * A Crack in Time's first start uses the same classes (LauncherActivity.recommendedPreset): LOW starts on its Low preset.
 */
final class DeviceTier {
    private DeviceTier() { }

    static final int HIGH = 2, MID = 1, LOW = 0;

    /** GL_RENDERER of the system GPU ("Adreno (TM) 740", "Mali-G715", ...), "" if it cannot be read. */
    static String gpuRenderer() {
        EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (d == EGL14.EGL_NO_DISPLAY) return "";
        int[] ver = new int[2];
        if (!EGL14.eglInitialize(d, ver, 0, ver, 1)) return "";
        EGLContext ctx = EGL14.EGL_NO_CONTEXT;
        EGLSurface s = EGL14.EGL_NO_SURFACE;
        try {
            int[] attr = { EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE };
            EGLConfig[] cfg = new EGLConfig[1];
            int[] n = new int[1];
            if (!EGL14.eglChooseConfig(d, attr, 0, cfg, 0, 1, n, 0) || n[0] < 1) return "";
            ctx = EGL14.eglCreateContext(d, cfg[0], EGL14.EGL_NO_CONTEXT, new int[] { EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE }, 0);
            if (ctx == EGL14.EGL_NO_CONTEXT) return "";
            s = EGL14.eglCreatePbufferSurface(d, cfg[0], new int[] { EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE }, 0);
            if (s == EGL14.EGL_NO_SURFACE || !EGL14.eglMakeCurrent(d, s, s, ctx)) return "";
            String r = GLES20.glGetString(GLES20.GL_RENDERER);
            return r == null ? "" : r.trim();
        } catch (RuntimeException e) {
            return "";
        } finally {
            EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
            if (s != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(d, s);
            if (ctx != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(d, ctx);
            // no eglTerminate: the default display is the process's own, the launcher's UI renders through it too
        }
    }

    private static final Pattern ADRENO = Pattern.compile("adreno[^0-9]*([0-9]{3})");
    private static final Pattern MALI = Pattern.compile("(immortalis|mali)-g([0-9]{2,3})");
    private static final Pattern XCLIPSE = Pattern.compile("xclipse[^0-9]*([0-9]{3})");

    /** HIGH, MID or LOW for a GL_RENDERER string; unknown GPUs count as MID (the template stays). */
    static int tierOf(String renderer) {
        String r = renderer == null ? "" : renderer.toLowerCase(Locale.ROOT);
        Matcher m = ADRENO.matcher(r);
        if (m.find()) {
            int n = Integer.parseInt(m.group(1));
            if (n >= 730) return HIGH;          // 8 Gen 1 and newer (730, 735, 740, 750, 830)
            if (n >= 700) return MID;           // 710 / 720 / 725 (7-series Gen 2-3)
            return LOW;                         // 6xx and older (888 = 660, 865 = 650, 7 Gen 1 = 644)
        }
        m = MALI.matcher(r);
        if (m.find()) {
            boolean imm = m.group(1).equals("immortalis");
            int n = Integer.parseInt(m.group(2));
            if (imm || n >= 715) return n >= 900 || imm ? HIGH : MID;   // Immortalis G715 / G720 / G925, Mali G715 / G720
            return LOW;                                                 // G710, G610, G78 and older
        }
        m = XCLIPSE.matcher(r);
        if (m.find()) return Integer.parseInt(m.group(1)) >= 940 ? HIGH : MID;
        if (r.contains("powervr")) return LOW;
        return MID;
    }

    static String name(int tier) { return tier == HIGH ? "high" : tier == MID ? "mid" : "low"; }
}
