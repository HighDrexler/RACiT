package com.racacit.recomp;

import android.content.Context;
import android.os.Build;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipInputStream;
import org.json.JSONObject;

/**
 * Custom Vulkan drivers (Turnip and other Adreno drivers) for both games, in the .zip format the Android emulators
 * use (libadrenotools' ADPKG: meta.json with "libraryName" + the driver's .so files).
 *
 *   files/gpu_drivers/&lt;id&gt;/          one installed driver (meta.json + its libraries)
 *   files/gpu_drivers/selected.txt      the id in use; missing or empty = the system driver
 *   files/gpu_drivers/.hooks/           libadrenotools' hook libraries, copied out of this APK
 *
 * Each game start gets RACIT_GPU_DRIVER (the driver library) and RACIT_GPU_HOOKS in its launch.env; the renderer
 * (rsx_vulkan_backend.c) then loads the driver through libracit_gpu.so and falls back to the system one if it fails.
 */
final class GpuDrivers {
    private static File base;
    private static String apk;
    private static long apkStamp;

    static final class Driver {
        final String id, name, vendor, version, author, description, library; final int minApi;
        Driver(String id, JSONObject m) {
            this.id = id;
            name = m.optString("name", id); vendor = m.optString("vendor", ""); version = m.optString("driverVersion", "");
            author = m.optString("author", ""); description = m.optString("description", "");
            library = m.optString("libraryName", ""); minApi = m.optInt("minApi", 0);
        }
        String line() {
            StringBuilder s = new StringBuilder();
            if (!vendor.isEmpty()) s.append(vendor);
            if (!version.isEmpty()) s.append(s.length() > 0 ? " " : "").append(version);
            if (!author.isEmpty()) s.append(s.length() > 0 ? "  ·  " : "").append("by ").append(author);
            return s.toString();
        }
    }

    static void init(Context c) {
        base = new File(c.getFilesDir(), "gpu_drivers");
        apk = c.getApplicationInfo().sourceDir;
        try { apkStamp = c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime; } catch (Exception e) { apkStamp = 0; }
    }

    static boolean supported() { return Build.SUPPORTED_ABIS.length > 0 && Build.SUPPORTED_ABIS[0].equals("arm64-v8a"); }

    static List<Driver> list() {
        List<Driver> out = new ArrayList<>();
        File[] dirs = base == null ? null : base.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (dirs == null) return out;
        Arrays.sort(dirs);
        for (File d : dirs) {
            Driver drv = read(d);
            if (drv != null) out.add(drv);
        }
        return out;
    }

    private static Driver read(File dir) {
        try {
            JSONObject m = new JSONObject(new String(Store.readAll(new File(dir, "meta.json"), 1 << 16), StandardCharsets.UTF_8));
            Driver d = new Driver(dir.getName(), m);
            return d.library.isEmpty() || !new File(dir, d.library).isFile() ? null : d;
        } catch (Exception e) { return null; }
    }

    /** The driver in use, or null for the system driver. */
    static Driver selected() {
        if (base == null) return null;
        try {
            String id = new String(Store.readAll(new File(base, "selected.txt"), 4096), StandardCharsets.UTF_8).trim();
            if (id.isEmpty() || id.contains("/") || id.startsWith(".")) return null;
            return read(new File(base, id));
        } catch (IOException e) { return null; }
    }

    static void select(String id) throws IOException {
        if (!base.isDirectory() && !base.mkdirs()) throw new IOException("could not create " + base);
        Store.writeText(new File(base, "selected.txt"), id == null ? "" : id);
    }

    static void remove(String id) throws IOException {
        if (id == null || id.isEmpty() || id.contains("/") || id.startsWith(".")) return;
        Driver cur = selected();
        if (cur != null && cur.id.equals(id)) select(null);
        deleteTree(new File(base, id));
    }

    /** Installs a driver .zip (meta.json at its top or in one folder). Returns the driver's name. */
    static String install(InputStream zipIn) throws IOException {
        if (!base.isDirectory() && !base.mkdirs()) throw new IOException("could not create " + base);
        File stage = new File(base, ".stage");
        deleteTree(stage);
        if (!stage.mkdirs()) throw new IOException("could not create " + stage);
        try {
            long total = 0;
            try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(zipIn))) {
                for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                    String n = e.getName().replace('\\', '/');
                    if (n.startsWith("/") || n.contains("../") || n.equals("..")) throw new IOException("unsafe path in the zip: " + n);
                    File f = new File(stage, n);
                    if (e.isDirectory()) { f.mkdirs(); continue; }
                    File p = f.getParentFile();
                    if (p != null && !p.isDirectory() && !p.mkdirs()) throw new IOException("could not create " + p);
                    try (OutputStream o = new FileOutputStream(f)) { total += Store.copy(z, o); }
                    if (total > 512L << 20) throw new IOException("the zip unpacks to more than 512 MB");
                }
            }
            File root = stage;
            if (!new File(root, "meta.json").isFile()) {
                File[] sub = stage.listFiles(File::isDirectory);
                if (sub != null && sub.length == 1 && new File(sub[0], "meta.json").isFile()) root = sub[0];
                else throw new IOException("no meta.json: this is not a driver package (Turnip / Adreno driver .zip)");
            }
            JSONObject m;
            try { m = new JSONObject(new String(Store.readAll(new File(root, "meta.json"), 1 << 16), StandardCharsets.UTF_8)); }
            catch (Exception e) { throw new IOException("meta.json could not be read: " + e.getMessage()); }
            Driver d = new Driver("x", m);
            if (d.library.isEmpty()) throw new IOException("meta.json names no libraryName");
            if (d.library.contains("/") || !new File(root, d.library).isFile()) throw new IOException("the package has no " + d.library);
            if (d.minApi > Build.VERSION.SDK_INT) throw new IOException("the driver needs Android API " + d.minApi + ", this device has " + Build.VERSION.SDK_INT);
            String id = (d.name + (d.version.isEmpty() ? "" : "-" + d.version)).toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9._-]+", "_");
            if (id.isEmpty() || id.startsWith(".")) id = "driver_" + System.currentTimeMillis();
            File dest = new File(base, id);
            deleteTree(dest);
            if (!root.renameTo(dest)) throw new IOException("could not move the driver into place");
            return d.name + (d.version.isEmpty() ? "" : " " + d.version);
        } finally {
            deleteTree(stage);
        }
    }

    /** launch.env lines for the selected driver ("" = the system driver). Copies the hook libraries out of the APK
     *  when this app version has not done it yet. */
    static String envLines() {
        Driver d = selected();
        if (d == null || !supported()) return "";
        try {
            File hooks = hooks();
            return "RACIT_GPU_DRIVER=" + new File(new File(base, d.id), d.library).getAbsolutePath() + "\n"
                    + "RACIT_GPU_HOOKS=" + hooks.getAbsolutePath() + "\n";
        } catch (IOException e) {
            return "";   /* no hooks: the game uses the system driver */
        }
    }

    private static File hooks() throws IOException {
        File dir = new File(base, ".hooks");
        File stamp = new File(dir, "stamp.txt");
        String want = Long.toString(apkStamp);
        try {
            if (stamp.isFile() && want.equals(new String(Store.readAll(stamp, 64), StandardCharsets.UTF_8).trim())) return dir;
        } catch (IOException ignored) { }
        deleteTree(dir);
        if (!dir.mkdirs()) throw new IOException("could not create " + dir);
        try (ZipFile z = new ZipFile(apk)) {
            for (String n : new String[] { "libhook_impl.so", "libmain_hook.so" }) {
                ZipEntry e = z.getEntry("lib/arm64-v8a/" + n);
                if (e == null) throw new IOException("this app has no " + n);
                try (InputStream in = z.getInputStream(e); OutputStream o = new FileOutputStream(new File(dir, n))) { Store.copy(in, o); }
            }
        }
        Store.writeText(stamp, want);
        return dir;
    }

    private static void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        File[] k = f.isDirectory() ? f.listFiles() : null;
        if (k != null) for (File c : k) deleteTree(c);
        f.delete();
    }
}
