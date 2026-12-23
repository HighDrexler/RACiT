package com.racacit.recomp;

import android.content.Context;
import android.os.SystemClock;
import android.util.Log;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/** A view reads immutable snapshots; all native polling, proc/sys IO and logging stays on one worker. */
final class CompanionTelemetry {
    static final class Snapshot {
        final boolean bridge, hasFrameSample, hasPerfSample, guestReady, snapshotFresh;
        final float fps, frameMs, presentedFps, sampleLowFps10s, processPct, headroom;
        final long weapon, sampledAtMs, perfSampledAtMs, sampleWindowMs;
        final String clocks;
        final int gpuBusy, gpuMhz, thermal;
        final float cpuMaxC, cpuAvgC;   /* CpuTemp: the hottest CPU sensor and the average, NaN when not readable */
        final int flags, levelId, inputPhase, inputStatus, wheelPage, wheelSlot;
        final long generation, snapshotAgeUs, transactionFrames;
        final int[] quickSlots = new int[NativeBridge.QUICK_SLOT_COUNT];   /* weapon ids, -1 empty or unknown */
        /* the player (NativeBridge.HERO): found, x, y (up), z, and the facing's (A Crack in Time) or the world matrix row
         * 0's (Tools of Destruction) x and z */
        final boolean heroKnown;
        final float heroX, heroY, heroZ, heroAx, heroAz;
        final List<PerfProbe.Busy> top;
        private final FrameTelemetry.Snapshot frames;
        Snapshot(FrameTelemetry.Snapshot frames, PerfProbe.Snapshot facts, long now, boolean requested, long[] nativeState,
                 float cpuMaxC, float cpuAvgC) {
            this.frames = frames; bridge = frames.bridge; hasFrameSample = frames.hasFrameSample;
            this.cpuMaxC = cpuMaxC; this.cpuAvgC = cpuAvgC;
            fps = frames.fps; frameMs = frames.frameMs; presentedFps = frames.presentedFps; weapon = frames.weapon;
            sampleWindowMs = frames.sampleWindowMs; sampleLowFps10s = frames.sampleLowFps10s; sampledAtMs = now;
            hasPerfSample = requested && facts.sampledAtMs > 0; perfSampledAtMs = facts.sampledAtMs;
            processPct = facts.processPct; clocks = facts.clocks; gpuBusy = facts.gpuBusy; gpuMhz = facts.gpuMhz;
            thermal = facts.thermal; headroom = facts.headroom; top = facts.top;
            boolean complete = nativeState != null && nativeState.length >= 13;
            flags = complete ? (int) nativeState[4] : 0; levelId = complete ? (int) nativeState[5] : -1;
            inputPhase = complete ? (int) nativeState[6] : 0; inputStatus = complete ? (int) nativeState[7] : 0;
            generation = complete ? nativeState[8] : 0; snapshotAgeUs = complete ? nativeState[9] : -1;
            transactionFrames = complete ? nativeState[10] : 0;
            wheelPage = complete ? (int) nativeState[11] : -1; wheelSlot = complete ? (int) nativeState[12] : -1;
            guestReady = (flags & 64) != 0; snapshotFresh = (flags & 2) != 0;
            boolean slots = nativeState != null && nativeState.length >= NativeBridge.QUICK_SLOTS + quickSlots.length;
            for (int i = 0; i < quickSlots.length; i++) quickSlots[i] = slots ? (int) nativeState[NativeBridge.QUICK_SLOTS + i] : -1;
            boolean hero = nativeState != null && nativeState.length > NativeBridge.HERO + 5;
            heroKnown = hero && nativeState[NativeBridge.HERO] == 1;
            heroX = hero ? Float.intBitsToFloat((int) nativeState[NativeBridge.HERO + 1]) : 0;
            heroY = hero ? Float.intBitsToFloat((int) nativeState[NativeBridge.HERO + 2]) : 0;
            heroZ = hero ? Float.intBitsToFloat((int) nativeState[NativeBridge.HERO + 3]) : 0;
            heroAx = hero ? Float.intBitsToFloat((int) nativeState[NativeBridge.HERO + 4]) : 0;
            heroAz = hero ? Float.intBitsToFloat((int) nativeState[NativeBridge.HERO + 5]) : 0;
        }
        int historySize() { return frames.historySize(); }
        float historyAt(int index) { return frames.historyAt(index); }
        long historyAgeMs(int index) { return frames.historyAgeMs(index); }
        String thermalName() { return thermal >= 0 && thermal < PerfProbe.THERMAL.length ? PerfProbe.THERMAL[thermal] : "unavailable"; }
    }
    private static final Snapshot EMPTY = new Snapshot(new FrameTelemetry().snapshot(), PerfProbe.EMPTY, 0, false, null, Float.NaN, Float.NaN);

    /** 0.2.0.32: the CPU's temperature, from the kernel's thermal zones whose type names a CPU sensor (cpu-*, cpuss-*
     * on the AYN Thor: the cores and the CPU subsystem), in degrees: the hottest and the average. The companion's
     * strip used to show the battery's temperature (BatteryManager), which sits far below the CPU's under load --
     * 27 C against the system's 80 C. A zone that cannot be read is left out; NaN when none can be (the strip then
     * shows the battery's, labelled so). Values above 1000 are millidegrees. The game log says which it got. */
    static final class CpuTemp {
        private File[] zones;
        private boolean logged;
        float max = Float.NaN, avg = Float.NaN;
        void read() {
            if (zones == null) {
                List<File> found = new ArrayList<>();
                File[] all = new File("/sys/class/thermal").listFiles((dir, name) -> name.startsWith("thermal_zone"));
                if (all != null) for (File z : all) {
                    String type = line(new File(z, "type"));
                    if (type != null && type.trim().startsWith("cpu")) found.add(new File(z, "temp"));
                }
                zones = found.toArray(new File[0]);
            }
            float hottest = Float.NaN, sum = 0; int n = 0;
            for (File f : zones) {
                String s = line(f);
                if (s == null) continue;
                try {
                    long v = Long.parseLong(s.trim());
                    float c = (v > 1000 || v < -1000) ? v / 1000f : v;
                    if (c < -40 || c > 200) continue;
                    if (Float.isNaN(hottest) || c > hottest) hottest = c;
                    sum += c; n++;
                } catch (NumberFormatException ignored) { }
            }
            max = hottest; avg = n > 0 ? sum / n : Float.NaN;
            if (!logged) {
                logged = true;
                Log.i("RACiT", n > 0 ? "companion: CPU temperature from " + n + " of " + zones.length + " CPU thermal sensors"
                                     : "companion: CPU temperature not readable (" + zones.length + " CPU thermal sensors found); showing the battery's");
            }
        }
        private static String line(File f) {
            try (BufferedReader r = new BufferedReader(new FileReader(f))) { return r.readLine(); }
            catch (IOException | RuntimeException e) { return null; }
        }
    }
    private final BoundedSampler<Snapshot> sampler;
    private volatile boolean statusVisible;

    CompanionTelemetry(Context context, File filesDir, boolean preview, boolean loggingEnabled) {
        // A preview cannot construct a probe, invoke native code, create a worker session or touch logs.
        if (preview) { sampler = null; return; }
        Context application = context.getApplicationContext();
        sampler = new BoundedSampler<>(() -> new BoundedSampler.Session<Snapshot>() {
            final FrameTelemetry frames = new FrameTelemetry();
            PerfProbe probe;
            PerfProbe.Snapshot facts = PerfProbe.EMPTY;
            long lastFactsAt;
            boolean collecting;
            final CpuTemp cpu = new CpuTemp();
            long lastTempAt = -10000;
            @Override public Snapshot sample() {
                long now = SystemClock.elapsedRealtime();
                long[] nativeState = null;
                try { nativeState = NativeBridge.stats(); frames.accept(nativeState); }
                catch (UnsatisfiedLinkError unavailable) { frames.unavailable(); }
                FrameTelemetry.Snapshot frame = frames.snapshot();
                boolean needed = statusVisible || loggingEnabled;
                if (needed && (!collecting || now - lastFactsAt >= 1000)) {
                    if (probe == null) probe = new PerfProbe(application, filesDir);
                    facts = probe.sample(now, nativeState); lastFactsAt = now;
                    if (loggingEnabled) probe.log(frame, facts, now);
                } else if (!needed && collecting) {
                    if (probe != null) probe.pause();
                    facts = PerfProbe.EMPTY;
                }
                collecting = needed;
                if (now - lastTempAt >= 2000) { cpu.read(); lastTempAt = now; }   /* every 2 s, whatever tab is shown */
                return new Snapshot(frame, facts, now, needed, nativeState, cpu.max, cpu.avg);
            }
            @Override public void close() { if (probe != null) probe.close(); }
        }, EMPTY, 500);
    }
    void start() { if (sampler != null) sampler.start(); }
    void stop() { if (sampler != null) sampler.stop(); }
    void setStatusVisible(boolean visible) { statusVisible = visible; }
    Snapshot snapshot() { return sampler == null ? EMPTY : sampler.snapshot(); }
}
