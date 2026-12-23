package com.racacit.recomp;

/**
 * Quest for Booty: libqfb.so (src/android/tod_android.cpp in rac-qfb-android, a copy of Tools of Destruction's)
 * loaded after libSDL2.so, in its own process (":qfb") and task. Quest for Booty runs on Tools of Destruction's
 * engine and its Android side is ToD's, so this is TodActivity with another library and the companion on Quest for
 * Booty's files: the native side calls the same statics (pick, leave), which JNI finds on this class through
 * TodActivity. Its native side never asks for a relaunch (no Restart in its menu yet).
 */
public class QfbActivity extends TodActivity {
    @Override protected String[] getLibraries() {
        return new String[] { "c++_shared", "SDL2", "qfb" };
    }

    @Override protected Companion makeCompanion() { return new Companion(this, false, TodStore.QFB); }
}
