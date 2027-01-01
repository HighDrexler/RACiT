package com.racacit.recomp;

import android.app.AlertDialog;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.widget.ListView;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Tools of Destruction: libtod.so (src/android/tod_android.cpp in rac-tod's android branch) loaded after
 * libSDL2.so, in its own process (":tod") and task, as A Crack in Time's RecompActivity runs libmain.so. It
 * keeps that activity's screen handling (the fastest refresh rate, sustained performance, the touch-edge
 * exclusions, the refresh rate reported to the game) and puts Tools of Destruction's own page on the lower
 * screen (Companion, tod mode).
 *
 * The native side calls two statics here (tod_android_ui.cpp):
 *   pick(...)   the save-slot picker and the game-style YES / NO boxes, as an Android dialog over the game that
 *               the controller drives (A picks, B cancels); the calling game thread waits for the answer
 *   leave(...)  QUIT to the launcher, or a restart on the title screen (relaunch: the launcher starts the game
 *               again once this process is gone); the native side then ends the process
 */
public class TodActivity extends RecompActivity {
    /** On the launcher's intent: start Tools of Destruction again once its process has ended. */
    static final String EXTRA_TOD_RELAUNCH = "tod_relaunch";

    private static volatile CountDownLatch pickPending;

    @Override protected String[] getLibraries() {
        return new String[] { "c++_shared", "SDL2", "tod" };
    }

    @Override protected Companion makeCompanion() { return new Companion(this, false, true); }

    @Override protected void onDestroy() {
        CountDownLatch p = pickPending;
        if (p != null) p.countDown();   /* a game thread waiting on a dialog that is gone: it gets -2 (no answer) */
        super.onDestroy();
    }

    /**
     * A list to pick from: the index picked, -1 cancelled (B / Back), -2 no dialog could be shown. Called on a
     * game thread; never on the UI thread (it would wait on itself).
     */
    public static int pick(String title, String sub, String[] names, String[] infos, int defIdx) {
        final RecompActivity a = (RecompActivity) mSingleton;
        if (a == null || names == null || names.length == 0) return -2;
        if (Looper.myLooper() == Looper.getMainLooper()) return -2;
        final CountDownLatch done = new CountDownLatch(1);
        final AtomicInteger result = new AtomicInteger(-2);
        pickPending = done;
        new Handler(Looper.getMainLooper()).post(() -> {
            try {
                if (a.isFinishing() || a.isDestroyed()) { done.countDown(); return; }
                CharSequence[] items = new CharSequence[names.length];
                for (int i = 0; i < names.length; i++) {
                    String n = names[i] == null ? "" : names[i];
                    String info = infos != null && i < infos.length && infos[i] != null ? infos[i].trim() : "";
                    items[i] = info.isEmpty() ? n : n + "\n" + info;
                }
                String t = title == null ? "" : title;
                if (sub != null && !sub.isEmpty()) t = t.isEmpty() ? sub : t + "  ·  " + sub;
                AlertDialog.Builder b = new AlertDialog.Builder(a, android.R.style.Theme_DeviceDefault_Dialog_Alert);
                if (!t.isEmpty()) b.setTitle(t);
                b.setItems(items, (d, which) -> result.set(which));
                b.setOnCancelListener(d -> result.set(-1));
                b.setOnDismissListener(d -> { a.ownDialog(false); done.countDown(); });
                AlertDialog dlg = b.create();
                dlg.setCanceledOnTouchOutside(false);
                /* A controller (2026-12-19): the list's own selection is gone once the screen was touched (Android's
                 * touch mode), so A found nothing to pick. The dialog keeps its own highlight: d-pad, left stick or
                 * hat up / down move it, A (or Enter / d-pad centre) picks it, B cancels. Touch still works as before. */
                final int[] sel = { defIdx >= 0 && defIdx < names.length ? defIdx : 0 };
                final int[] axis = { 0 };   /* the stick / hat's last direction: one step per push */
                final Runnable paint = () -> {
                    ListView lv = dlg.getListView();
                    if (lv == null) return;
                    for (int i = 0; i < lv.getChildCount(); i++) {
                        android.view.View v = lv.getChildAt(i);
                        v.setBackgroundColor(lv.getFirstVisiblePosition() + i == sel[0] ? 0x663D7BFF : 0);
                    }
                };
                final java.util.function.IntConsumer move = dir -> {
                    int n = names.length;
                    sel[0] = ((sel[0] + dir) % n + n) % n;
                    ListView lv = dlg.getListView();
                    if (lv != null) { lv.smoothScrollToPosition(sel[0]); lv.post(paint); }
                };
                final Runnable choose = () -> {
                    ListView lv = dlg.getListView();
                    if (lv == null) return;
                    int at = sel[0];
                    android.view.View v = lv.getChildAt(at - lv.getFirstVisiblePosition());
                    lv.performItemClick(v, at, lv.getItemIdAtPosition(at));
                };
                /* Only a press that began in this dialog counts (2026-12-30): the button that opened the list is still
                 * held when it appears, and its release picked the highlighted save at once. */
                final int[] held = { 0 };
                dlg.setOnKeyListener((d, code, ev) -> {
                    final int act = ev.getAction();
                    if (act == android.view.KeyEvent.ACTION_DOWN && ev.getRepeatCount() == 0) held[0] = code;
                    final boolean pressed = act == android.view.KeyEvent.ACTION_UP && !ev.isCanceled() && held[0] == code;
                    if (act == android.view.KeyEvent.ACTION_UP) held[0] = 0;
                    switch (code) {
                    case android.view.KeyEvent.KEYCODE_DPAD_UP:
                    case android.view.KeyEvent.KEYCODE_DPAD_DOWN:
                        if (act == android.view.KeyEvent.ACTION_DOWN) move.accept(code == android.view.KeyEvent.KEYCODE_DPAD_UP ? -1 : 1);
                        return true;
                    case android.view.KeyEvent.KEYCODE_BUTTON_A:
                    case android.view.KeyEvent.KEYCODE_DPAD_CENTER:
                    case android.view.KeyEvent.KEYCODE_ENTER:
                    case android.view.KeyEvent.KEYCODE_BUTTON_START:
                        if (pressed) choose.run();
                        return true;
                    case android.view.KeyEvent.KEYCODE_BUTTON_B:
                        if (pressed) d.cancel();
                        return true;
                    default:
                        return false;   /* Back cancels (the dialog's own handling) */
                    }
                });
                dlg.setOnShowListener(d -> {
                    ListView lv = dlg.getListView();
                    if (lv == null) return;
                    lv.setFocusableInTouchMode(true);
                    lv.requestFocus();
                    lv.setSelection(sel[0]);
                    lv.setOnGenericMotionListener((v, ev) -> {   /* left stick and hat (the Thor's d-pad can be a hat) */
                        if ((ev.getSource() & android.view.InputDevice.SOURCE_JOYSTICK) != android.view.InputDevice.SOURCE_JOYSTICK
                                || ev.getAction() != android.view.MotionEvent.ACTION_MOVE) return false;
                        float y = ev.getAxisValue(android.view.MotionEvent.AXIS_HAT_Y);
                        if (Math.abs(y) < 0.5f) y = ev.getAxisValue(android.view.MotionEvent.AXIS_Y);
                        int dir = y < -0.5f ? -1 : y > 0.5f ? 1 : 0;
                        if (dir != axis[0]) { axis[0] = dir; if (dir != 0) move.accept(dir); }
                        return true;
                    });
                    lv.setOnScrollListener(new android.widget.AbsListView.OnScrollListener() {
                        @Override public void onScrollStateChanged(android.widget.AbsListView view, int state) { }
                        @Override public void onScroll(android.widget.AbsListView view, int first, int count, int total) { view.post(paint); }
                    });
                    lv.post(paint);
                });
                a.ownDialog(true);
                dlg.show();
            } catch (RuntimeException e) {
                android.util.Log.w("racit-tod", "pick: " + e);
                a.ownDialog(false);
                result.set(-2);
                done.countDown();
            }
        });
        try { done.await(); }
        catch (InterruptedException e) { Thread.currentThread().interrupt(); return -2; }
        finally { if (pickPending == done) pickPending = null; }
        return result.get();
    }

    /**
     * Back to the launcher; relaunch: it starts the game again once this process has ended. The game's task
     * goes too (finishAndRemoveTask), so Recents never brings back a game whose process has exited. The native
     * side ends the process 250 ms after this returns.
     */
    public static void leave(boolean relaunch) {
        final RecompActivity a = (RecompActivity) mSingleton;
        if (a == null) return;
        /* a home screen shortcut started it: QUIT leads back there; a restart goes on without the launcher staying */
        final boolean shortcut = a.getIntent() != null && a.getIntent().getBooleanExtra(Shortcuts.EXTRA_FROM_SHORTCUT, false);
        final Intent i = new Intent(a, LauncherActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        if (relaunch) i.putExtra(EXTRA_TOD_RELAUNCH, true).putExtra(Shortcuts.EXTRA_FROM_SHORTCUT, shortcut);
        if (relaunch || !shortcut)
            try { a.startActivity(i); }
            catch (RuntimeException e) { android.util.Log.w("racit-tod", "leave: " + e); }
        a.runOnUiThread(() -> {
            try { a.finishAndRemoveTask(); } catch (RuntimeException e) { android.util.Log.w("racit-tod", "leave: " + e); }
        });
    }
}
