package com.racacit.recomp;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ActivityOptions;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Display;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import java.lang.ref.WeakReference;

/**
 * An empty dark screen under the companion's page on the second display. The page is a Presentation, a window only:
 * the app whose screen lies under it (on the AYN Thor a home screen such as Cocoon Shell) stays resumed and goes on
 * drawing unseen at 60 fps for the whole game. The owner's log of 2026-12-29: 2-5 ms of GPU a frame, ~40 % of a core,
 * and its GPU context hung four times, each hang freezing the game for 310-330 ms. An opaque activity there lets
 * Android stop that app. It runs in the game's process, so it is gone when the game exits or crashes.
 * The controller stays with the game. Android sends keys and sticks to the display whose app came to the front last,
 * which is this one's the moment it opens (or is tapped), even while its window takes no focus: then nothing takes
 * the input, and after 5 s the system calls the process hung and closes the game (the Thor, 0.6.1.12). So the window
 * does take focus, hands it back to the game at once (onTopResumedActivityChanged), and passes on what still arrives.
 * RACACIT_COMPANION_COVER=0 turns the cover off.
 */
public class CoverActivity extends Activity {
    /** One class a game process (AndroidManifest.xml). */
    public static final class Tod extends CoverActivity { }
    public static final class Qfb extends CoverActivity { }

    private static final Handler ui = new Handler(Looper.getMainLooper());
    private static WeakReference<CoverActivity> up = new WeakReference<>(null);
    private static WeakReference<Activity> game = new WeakReference<>(null);
    private static boolean wanted;
    private static int launches;
    private static long firstLaunch;
    private static int handBacks;
    private static long firstHandBack;
    private static final Runnable drop = () -> {
        CoverActivity a = up.get();
        if (!wanted && a != null) a.finishAndRemoveTask();
    };

    /** Cover display d (from the game's activity, while it is in front). */
    static void show(Activity c, Class<? extends CoverActivity> which, Display d) {
        wanted = true;
        game = new WeakReference<>(c);
        ui.removeCallbacks(drop);
        CoverActivity a = up.get();
        if (a != null && !a.isFinishing() && !a.isDestroyed()) return;
        /* Should some system hand it the focus after all, the game would lose it, take the companion down and
         * bring it back with the focus, for ever: after four launches in 20 s it stays off. */
        final long now = SystemClock.elapsedRealtime();
        if (now - firstLaunch > 20000) { firstLaunch = now; launches = 0; }
        if (++launches > 4) { if (launches == 5) Log.w("racacit", "companion cover: given up"); return; }
        try {
            c.startActivity(new Intent(c, which).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION
                            | Intent.FLAG_ACTIVITY_EXCLUDE_FROM_RECENTS | Intent.FLAG_ACTIVITY_NO_USER_ACTION),
                    ActivityOptions.makeBasic().setLaunchDisplayId(d.getDisplayId()).toBundle());
            Log.i("racacit", "companion cover: on display " + d.getDisplayId());
        } catch (RuntimeException e) {   /* a display that takes no activities: the page alone, as before */
            Log.w("racacit", "companion cover: " + e);
        }
    }

    /** The page went: the cover goes too, unless the page is back at once (a system dialog, the notification shade). */
    static void hide() {
        wanted = false;
        ui.removeCallbacks(drop);
        ui.postDelayed(drop, 700);
    }

    @Override protected void onCreate(Bundle b) {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        super.onCreate(b);
        up = new WeakReference<>(this);
        /* On the main screen (the second one is gone, or the system ignored the display): never over the game. */
        if (!wanted || getWindowManager().getDefaultDisplay().getDisplayId() == Display.DEFAULT_DISPLAY) { finishAndRemoveTask(); return; }
        View v = new View(this);
        v.setBackgroundColor(0xFF05080C);
        setContentView(v);
        overridePendingTransition(0, 0);
    }

    /** This display's app became the one that gets the keys (opened, or its display was tapped): the game's again. */
    @Override public void onTopResumedActivityChanged(boolean top) {
        super.onTopResumedActivityChanged(top);
        if (top) ui.post(this::handBack);
    }

    private void handBack() {
        final Activity g = game.get();
        if (!wanted || isFinishing() || g == null || g.isFinishing() || g.isDestroyed()) return;
        /* Were something to fight over it: 20 times in 10 s, then only pass the input on. */
        final long now = SystemClock.elapsedRealtime();
        if (now - firstHandBack > 10000) { firstHandBack = now; handBacks = 0; }
        if (++handBacks > 20) { if (handBacks == 21) Log.w("racacit", "companion cover: focus not handed back any more"); return; }
        try {
            for (ActivityManager.AppTask t : ((ActivityManager) getSystemService(ACTIVITY_SERVICE)).getAppTasks())
                if (t.getTaskInfo().taskId == g.getTaskId()) {
                    t.moveToFront();
                    Log.i("racacit", "companion cover: focus back to the game");
                    return;
                }
            Log.w("racacit", "companion cover: the game's task is not listed");
        } catch (RuntimeException e) {   /* the task went, or the system refuses: the input is passed on */
            Log.w("racacit", "companion cover: focus: " + e);
        }
    }

    /** The game's activity while it can take input, else null. */
    private static Activity receiver() {
        final Activity g = game.get();
        return g == null || g.isFinishing() || g.isDestroyed() ? null : g;
    }
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        final Activity g = receiver();
        return g != null ? g.dispatchKeyEvent(e) : super.dispatchKeyEvent(e);
    }
    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        final Activity g = receiver();
        return g != null ? g.dispatchGenericMotionEvent(e) : super.dispatchGenericMotionEvent(e);
    }

    @Override public void finishAndRemoveTask() {
        super.finishAndRemoveTask();
        overridePendingTransition(0, 0);
    }
}
