package com.racacit.recomp;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;

import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipOutputStream;

/**
 * Tools of Destruction's and Quest for Booty's files, beside A Crack in Time's (Store), under <files>/tod/ and
 * <files>/qfb/ -- the layout libtod.so's and libqfb.so's tod_android.cpp expects, and the Windows launcher's tod\
 * and qfb\ folders. One class for both: Quest for Booty is Tools of Destruction's engine (rac-qfb was made from
 * rac-tod), so its files, settings file and saves follow the same rules. Spec says which game:
 *
 *   tod/game/PS3_GAME/      the player's game (copied in, or unpacked from a .iso); Quest for Booty's USA Store
 *                           folder (PARAM.SFO + USRDIR, no PS3_GAME) is copied in as PS3_GAME too
 *   tod/program/EBOOT.elf   the decrypted program, kept apart so a new copy of the game leaves it alone
 *   tod/data/               the game's working folder: tod.ini, dev_hdd0 (saves), cache, mods, log.txt
 *   tod/backups/            save backups, one zip per Play (the newest 8)
 *   tod/art/                PIC1 / ICON0 from the game, for the launcher and the companion
 *   tod/launcher.txt        the launcher's own choices for it (GAME= a folder used where it is)
 *   tod/launch.env          written before each start; the game reads it once (KEY=VALUE)
 *
 * Logging is the app's switch (<files>/debug, Store.debugFlag): with it, the game writes tod/data/log.txt.
 */
final class TodStore {
    /** One of the two games this class keeps (the Windows launcher's GameProfile, store.cpp). */
    static final class Spec {
        final String key;        /* "tod" / "qfb": the folder under <files>, the process (":tod"), the launcher's choice */
        final String titleId;    /* the release the .so was lifted from; save folders start with it */
        final String name, fullName;
        final String release;    /* "USA disc" / "USA PlayStation Store" */
        final String elfSha256;  /* its decrypted EBOOT.elf */
        final boolean psn;       /* a Store release: no .iso to import, PARAM.SFO + USRDIR at the top of its folder */
        /* The other program of a disc sold with two (Tools of Destruction, public issue 218), or null: its EBOOT.elf, the
         * version its PARAM.SFO names, and the file in assets/ that makes elfSha256's program out of it (ElfPatch). */
        String otherSha256, otherVersion, otherPatch;
        final String ini, template;   /* data/<key>.ini, assets/<key>.default.ini */
        Spec(String key, String titleId, String name, String fullName, String release, String elfSha256, boolean psn) {
            this.key = key; this.titleId = titleId; this.name = name; this.fullName = fullName; this.release = release;
            this.elfSha256 = elfSha256; this.psn = psn; ini = key + ".ini"; template = key + ".default.ini";
        }
        Spec other(String version, String sha256, String patch) { otherVersion = version; otherSha256 = sha256; otherPatch = patch; return this; }
        String process() { return ":" + key; }
        /** An EBOOT.elf this app can start the game with. */
        boolean plays(String sha256) { return elfSha256.equals(sha256) || otherSha256 != null && otherSha256.equals(sha256); }
    }

    /** The USA disc's EBOOT.elf (its version 02.00), decrypted: the program libtod.so was lifted from (rac-tod, store.cpp
     *  kTodProfile). The first USA disc (01.00) has another one: libtod.so converts that disc's data (menu_archive.cpp). */
    static final Spec TOD = new Spec("tod", "BCUS98127", "Tools of Destruction", "Ratchet & Clank Future: Tools of Destruction",
            "USA disc", "0ee9a8414c8fc182bc19fa2a523e6d050d0be76138b3733ae515798d77d2468c", false)
            .other("01.00", "b04e0fb3f50311461316b1609bcf08ae889551a94d4262922fe1b57f3386a23b", "EBOOT_0100.patch");
    /** The USA PlayStation Store release's EBOOT.elf, decrypted: the program libqfb.so was lifted from (store.cpp kQfbProfile). */
    static final Spec QFB = new Spec("qfb", "NPUA80145", "Quest for Booty", "Ratchet & Clank Future: Quest for Booty",
            "USA PlayStation Store", "046f83ed462a6e9fb65cc5a40be10f57a596870b36ad63fab87c7b718fde7bde", true);

    static Spec spec(String key) { return QFB.key.equals(key) ? QFB : TOD; }

    final Store app;
    final Spec spec;
    final File base;

    TodStore(Context c) { this(new Store(c)); }
    TodStore(Store app) { this(app, TOD); }
    TodStore(Store app, Spec spec) { this.app = app; this.spec = spec; base = new File(app.base, spec.key); }

    File gameDir()      { return new File(base, "game"); }
    File gameRoot()     { String g = launcherSetting("GAME"); return g != null && !g.isEmpty() ? new File(g) : gameDir(); }
    /** The folder with PARAM.SFO, USRDIR and the art: PS3_GAME, or (a Store folder used where it is) the game folder itself. */
    File sfoDir() {
        File root = gameRoot(), pg = new File(root, "PS3_GAME");
        if (!new File(pg, "PARAM.SFO").isFile() && new File(root, "PARAM.SFO").isFile()) return root;
        return pg;
    }
    File programEboot() { return new File(base, "program/EBOOT.elf"); }
    File eboot() {
        if (programEboot().isFile()) return programEboot();
        File u = new File(sfoDir(), "USRDIR"), e = new File(u, "EBOOT.elf");
        return e.exists() ? e : new File(u, "EBOOT.ELF");
    }
    /** The program to start: eboot() itself, or, for the disc's other program, the one made from it (kept in data/cache). */
    File playableEboot(Context c) throws IOException {
        File e = eboot();
        if (spec.otherSha256 == null || !spec.otherSha256.equals(sha256(e))) return e;
        File out = new File(data(), "cache/EBOOT_0200.elf");
        if (out.isFile() && spec.elfSha256.equals(sha256(out))) return out;
        String what = "The version " + spec.otherVersion + " EBOOT.elf could not be converted: ";
        byte[] made;
        try (InputStream in = c.getAssets().open(spec.otherPatch)) {
            ElfPatch p = new ElfPatch(Store.readAll(in, 16 << 20));
            if (!p.from.equals(spec.otherSha256) || !p.to.equals(spec.elfSha256)) throw new IOException("it is for another program");
            made = p.apply(Files.readAllBytes(e.toPath()));
        } catch (IOException x) { throw new IOException(what + "this app's " + spec.otherPatch + ": " + x.getMessage(), x); }
        File dir = out.getParentFile(), tmp = new File(dir, ".EBOOT_0200.tmp");
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("could not create " + dir);
        try {
            try (FileOutputStream o = new FileOutputStream(tmp)) { o.write(made); o.getFD().sync(); }
            if (!spec.elfSha256.equals(sha256(tmp))) throw new IOException(what + "the result is not the expected program.");
            Files.move(tmp.toPath(), out.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally { tmp.delete(); }
        return out;
    }

    private static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            java.security.MessageDigest d = java.security.MessageDigest.getInstance("SHA-256");
            byte[] b = new byte[1 << 16];
            for (int n; (n = in.read(b)) > 0; ) d.update(b, 0, n);
            byte[] h = d.digest();
            return ElfPatch.hex(h, 0, h.length);
        } catch (java.security.NoSuchAlgorithmException x) { throw new IOException(x); }
    }

    /** The first start with the disc's other version: the game copies and converts some of its files into data/mods. */
    boolean convertsFirst() {
        return spec.otherVersion != null && spec.otherVersion.equals(Store.sfoText(new File(sfoDir(), "PARAM.SFO"), "VERSION"))
                && !new File(data(), "mods/level_cached.sargasso.0100.stamp").isFile();
    }

    File data()         { return new File(base, "data"); }
    File ini()          { return new File(data(), spec.ini); }
    File hdd()          { return new File(data(), "dev_hdd0"); }
    File saves()        { return new File(data(), "dev_hdd0/home/00000001/savedata"); }
    File backups()      { return new File(base, "backups"); }
    File log()          { return new File(data(), "log.txt"); }
    File launchEnv()    { return new File(base, "launch.env"); }
    File artDir()       { return new File(base, "art"); }
    File lastPlay()     { return new File(base, ".last_play"); }
    private File launcherFile() { return new File(base, "launcher.txt"); }

    /* ---- the launcher's own choices (launcher.txt) ------------------------------------------------ */

    String launcherSetting(String key) { return Store.keyValues(launcherFile()).get(key); }
    synchronized void putLauncherSetting(String key, String value) throws IOException {
        Map<String, String> m = new LinkedHashMap<>(Store.keyValues(launcherFile()));
        if (value == null || value.isEmpty()) m.remove(key); else m.put(key, value);
        StringBuilder s = new StringBuilder("# " + spec.name + ": the launcher's choices (the game's settings are in data/" + spec.ini + ").\n");
        for (Map.Entry<String, String> e : m.entrySet()) s.append(e.getKey()).append('=').append(e.getValue()).append('\n');
        Store.writeText(launcherFile(), s.toString());
    }

    /* ---- the game ------------------------------------------------------------------------------- */

    /** "ok", or what is wrong with the game folder. */
    String gameDataStatus() {
        try { GameIsoImport.recover(gameDir()); Importer.recover(gameDir()); } catch (IOException e) { return e.getMessage(); }
        File dir = sfoDir();
        File sfo = new File(dir, "PARAM.SFO");
        if (!sfo.exists()) return "No game set up yet.";
        String id = Store.titleId(sfo);
        if (id != null && !id.equals(spec.titleId)) return "This is " + id + ", not " + spec.name + " (" + spec.release + ", " + spec.titleId + ").";
        if (!new File(dir, "USRDIR/packed").isDirectory()) return (dir.getName().equals("PS3_GAME") ? "PS3_GAME/" : "") + "USRDIR/packed is missing (an incomplete copy?).";
        return "ok";
    }

    String gameStatus() {
        String d = gameDataStatus();
        if (!d.equals("ok")) return d;
        File e = eboot();
        if (!e.exists()) return "EBOOT.elf is missing: Set up > Add EBOOT.elf, your decrypted program.";
        try { EbootFile.validate(e); } catch (IOException problem) { return "EBOOT.elf: " + problem.getMessage(); }
        return "ok";
    }

    /* ---- tod.ini (qfb.ini), by the game's own rules (tod_overlay.cpp write_ini, src/settings.cpp) -------------
     * The first "KEY = value" line that is not a comment counts. A change goes on that line, or uncomments
     * "# KEY = ...", or is appended; the default ("") comments the line out. The game reads the file at start,
     * and the environment (launch.env) wins over it. */

    /** tod.ini from the APK's Android template (assets/tod.default.ini, qfb.default.ini) before the game ever ran. */
    synchronized void ensureIni(Context c) {
        if (ini().isFile()) return;
        try (InputStream in = c.getAssets().open(spec.template)) {
            byte[] b = Store.readAll(in, 1 << 20);
            File d = data();
            if (!d.isDirectory() && !d.mkdirs()) return;
            File tmp = new File(d, "." + spec.ini + ".tmp");
            try (FileOutputStream o = new FileOutputStream(tmp)) { o.write(b); o.getFD().sync(); }
            if (!tmp.renameTo(ini())) { tmp.delete(); return; }
            applyDeviceTier(c);
        } catch (IOException ignored) { /* no template: the game's own defaults */ }
    }

    /** The first tod.ini only: an older GPU starts at 540p with 2x filtering (DeviceTier). */
    private void applyDeviceTier(Context c) {
        String gpu = DeviceTier.gpuRenderer();
        int tier = DeviceTier.tierOf(gpu);
        try {
            if (tier == DeviceTier.LOW) { iniPut(c, "RSX_SCALE", "0.75"); iniPut(c, "RSX_ANISO", "2"); }
            String t = new String(Store.readAll(ini(), 1 << 20), StandardCharsets.UTF_8);
            String nl = t.contains("\r\n") ? "\r\n" : "\n";
            Store.writeText(ini(), t + "# First start: GPU \"" + gpu.replace('\n', ' ') + "\", graphics tier " + DeviceTier.name(tier)
                    + (tier == DeviceTier.LOW ? " (540p, 2x filtering)" : "") + nl);
        } catch (IOException ignored) { }
    }

    private static final class IniLine { final boolean comment; final String value; IniLine(boolean c, String v) { comment = c; value = v; } }

    /** This line sets key (or is "# key = ..."), or null. */
    private static IniLine parse(String l, String key) {
        int i = 0, n = l.length();
        while (i < n && (l.charAt(i) == ' ' || l.charAt(i) == '\t')) i++;
        boolean c = false;
        if (i < n && (l.charAt(i) == '#' || l.charAt(i) == ';')) {
            c = true; i++;
            while (i < n && (l.charAt(i) == ' ' || l.charAt(i) == '\t')) i++;
        }
        if (!l.regionMatches(true, i, key, 0, key.length())) return null;
        int j = i + key.length();
        while (j < n && (l.charAt(j) == ' ' || l.charAt(j) == '\t')) j++;
        if (j >= n || l.charAt(j) != '=') return null;
        String v = l.substring(j + 1);
        int cut = v.length();
        for (int k = 0; k < v.length(); k++) { char ch = v.charAt(k); if (ch == '#' || ch == ';') { cut = k; break; } }
        return new IniLine(c, v.substring(0, cut).trim());
    }

    private List<String> iniLines() {
        try {
            String t = new String(Store.readAll(ini(), 1 << 20), StandardCharsets.UTF_8);
            List<String> out = new ArrayList<>(Arrays.asList(t.split("\r?\n", -1)));
            if (!out.isEmpty() && out.get(out.size() - 1).isEmpty()) out.remove(out.size() - 1);
            return out;
        } catch (IOException e) { return new ArrayList<>(); }
    }

    /** The value tod.ini sets for key; "" when it sets none (the game's default). */
    synchronized String iniGet(String key) {
        for (String l : iniLines()) {
            IniLine p = parse(l, key);
            if (p != null && !p.comment && !p.value.isEmpty()) return p.value;
        }
        return "";
    }

    /** The value the APK's Android template sets for key ("" none): what Reset in the launcher puts back. */
    String templateGet(Context c, String key) {
        try (InputStream in = c.getAssets().open(spec.template)) {
            for (String l : new String(Store.readAll(in, 1 << 20), StandardCharsets.UTF_8).split("\r?\n")) {
                IniLine p = parse(l, key);
                if (p != null && !p.comment && !p.value.isEmpty()) return p.value;
            }
        } catch (IOException ignored) { }
        return "";
    }

    synchronized void iniPut(Context c, String key, String value) throws IOException {
        ensureIni(c);
        List<String> lines = iniLines();
        boolean crlf = false;
        try { crlf = new String(Store.readAll(ini(), 4096), StandardCharsets.UTF_8).contains("\r\n"); } catch (IOException ignored) { }
        String set = key + " = " + value;
        int live = -1, commented = -1;
        for (int i = 0; i < lines.size(); i++) {
            IniLine p = parse(lines.get(i), key);
            if (p == null) continue;
            if (!p.comment) { live = i; break; }
            if (commented < 0) commented = i;
        }
        if (value == null || value.isEmpty()) {
            if (live < 0) return;                       /* already the default */
            lines.set(live, "# " + key + " = " + parse(lines.get(live), key).value);
        } else if (live >= 0) lines.set(live, set);
        else if (commented >= 0) lines.set(commented, set);
        else lines.add(set);
        String nl = crlf ? "\r\n" : "\n";
        StringBuilder s = new StringBuilder();
        for (String l : lines) s.append(l).append(nl);
        Store.writeText(ini(), s.toString());
    }

    /* ---- saves ---------------------------------------------------------------------------------- */

    List<File> saveSlots() {
        List<File> out = new ArrayList<>();
        File[] d = saves().listFiles();
        if (d == null) return out;
        Arrays.sort(d);
        for (File f : d) if (f.isDirectory() && f.getName().startsWith(spec.titleId)) out.add(f);
        return out;
    }

    /** The newest file in any slot (the time of the last save), 0 without saves. */
    long lastSaved() {
        long t = 0;
        for (File s : saveSlots()) { File[] k = s.listFiles(); if (k != null) for (File f : k) t = Math.max(t, f.lastModified()); }
        return t;
    }

    void exportSaves(OutputStream raw) throws IOException {
        try (ZipOutputStream z = new ZipOutputStream(new BufferedOutputStream(raw))) { Store.zipTree(z, saves(), "savedata/"); }
    }

    /** Backs the current saves up, then puts the zip's slots of this game in (others are left out). */
    synchronized void importSaves(InputStream in) throws IOException {
        recoverSaves();
        File parent = saves().getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("could not create the save folder");
        File tmp = Files.createTempDirectory(parent.toPath(), ".save-import-").toFile();
        File stage = null;
        try {
            Store.unzip(in, tmp, 512L << 20, 10000);
            File src = new File(tmp, "savedata").isDirectory() ? new File(tmp, "savedata") : tmp;
            File[] k = src.listFiles();
            List<File> slots = new ArrayList<>();
            if (k != null) for (File f : k)
                if (f.isDirectory() && f.getName().matches(spec.titleId + "[A-Za-z0-9_-]*") && new File(f, "PARAM.SFO").isFile()) slots.add(f);
            if (slots.isEmpty()) throw new IOException("no " + spec.name + " save (" + spec.titleId + ".../PARAM.SFO) in that zip; nothing was changed");
            stage = Files.createTempDirectory(parent.toPath(), ".save-stage-").toFile();
            if (saves().exists()) Store.copyTree(saves(), stage);
            for (File f : slots) { File dst = new File(stage, f.getName()); Store.deleteTree(dst); Store.copyTree(f, dst); }
            backupSaves("before-import");
            File old = new File(parent, ".savedata-previous");
            if (saves().exists() && !saves().renameTo(old)) throw new IOException("could not keep the current saves aside");
            if (!stage.renameTo(saves())) {
                if (old.exists() && !old.renameTo(saves())) throw new IOException("restore interrupted; your saves are in " + old);
                throw new IOException("could not put the imported saves in; your saves were kept");
            }
            Store.shareWithGroup(saves());
            Store.deleteTree(old);
        } finally { Store.deleteTree(tmp); if (stage != null) Store.deleteTree(stage); }
    }

    private void recoverSaves() throws IOException {
        File old = new File(saves().getParentFile(), ".savedata-previous");
        if (!old.exists()) return;
        if (!saves().exists()) { if (!old.renameTo(saves())) throw new IOException("could not recover the saves from " + old); }
        else { Store.deleteTree(old); if (old.exists()) throw new IOException("could not finish an earlier save import"); }
    }

    /** A zip of savedata in backups/, the newest 8 kept. Null without saves. */
    synchronized File backupSaves(String why) throws IOException {
        recoverSaves();
        if (saveSlots().isEmpty()) return null;
        if (!backups().isDirectory() && !backups().mkdirs()) throw new IOException("could not create the backups folder");
        String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss-SSS", Locale.US).format(new Date());
        File pending = File.createTempFile(".backup-", ".tmp", backups());
        File out = new File(backups(), "saves-" + stamp + "-" + why.replaceAll("[^A-Za-z0-9_-]", "_") + ".zip");
        try {
            try (FileOutputStream o = new FileOutputStream(pending)) { exportSaves(o); }
            try (FileOutputStream o = new FileOutputStream(pending, true)) { o.getFD().sync(); }
            Files.move(pending.toPath(), out.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally { pending.delete(); }
        File[] all = backupList();
        if (all.length > 8) for (int i = 0; i < all.length - 8; i++) all[i].delete();
        return out;
    }

    File[] backupList() {
        File[] all = backups().listFiles((d, n) -> n.startsWith("saves-") && n.endsWith(".zip"));
        if (all == null) return new File[0];
        Arrays.sort(all);
        return all;
    }

    /** Puts a backup zip back (the saves of now are backed up first). */
    void restoreBackup(File zip) throws IOException {
        try (InputStream in = new FileInputStream(zip)) { importSaves(in); }
    }

    /* ---- launch --------------------------------------------------------------------------------- */

    /** launch.env for the next start (tod_android.cpp reads it after SDL is up). */
    void writeLaunchEnv(Context c) throws IOException {
        ensureIni(c);
        File program = playableEboot(c);
        for (File d : new File[] { saves(), new File(data(), "cache/level_streams"), new File(data(), "mods") })
            if (!d.isDirectory() && !d.mkdirs()) throw new IOException("could not create " + d);
        if (convertsFirst() && data().getUsableSpace() < 1500L << 20)
            throw new IOException("The first start with the version " + spec.otherVersion + " disc needs 1.5 GB of free space for converted files.");
        StringBuilder s = new StringBuilder("# Written by the launcher before each start; edits here are replaced.\n");
        String g = launcherSetting("GAME");
        if (g != null && !g.isEmpty()) s.append("GAME=").append(g).append('\n');
        s.append("TOD_EBOOT=").append(program.getAbsolutePath()).append('\n');
        s.append(GpuDrivers.envLines());   // custom GPU driver, "" = the system one
        // The touch controls (2026-12-19): the Controls page's rows belong to the app, so ToD and QfB get A Crack in Time's values.
        for (String k : new String[] { "RACACIT_TOUCH", "RACACIT_TOUCH_SIZE", "RACACIT_TOUCH_OPACITY", "RACACIT_TOUCH_CAM_SENS",
                "RACACIT_TOUCH_FIRE", "RACACIT_TOUCH_INSET", "RACACIT_TOUCH_RAISE", "RACACIT_TOUCH_DPAD", "RACACIT_TOUCH_SHOULDERS",
                "RACACIT_TOUCH_CLICKS", "RACACIT_TOUCH_MENU" }) {
            String v = app.setting(k, null);
            if (v != null && !v.isEmpty() && v.indexOf('\n') < 0) s.append(k).append('=').append(v).append('\n');
        }
        Store.writeText(launchEnv(), s.toString());
    }

    /* ---- art: PIC1 (key art) and ICON0 (tile), as Art does for A Crack in Time ----------------------
     * Decoded once per process and game: [0] ToD, [1] QfB. */

    private static final Bitmap[] pic1s = new Bitmap[2], icon0s = new Bitmap[2];
    private static final int[] pic1Maxes = new int[2];
    private int slot() { return spec == QFB ? 1 : 0; }

    Bitmap cachedKeyArt() { synchronized (TodStore.class) { return pic1s[slot()]; } }
    Bitmap cachedIcon() { synchronized (TodStore.class) { return icon0s[slot()]; } }

    String refreshArt() {
        File pg = sfoDir(), out = artDir();
        int n = 0;
        if (out.isDirectory() || out.mkdirs()) {
            for (String[] f : new String[][] { { "PIC1.PNG", "pic1.png" }, { "ICON0.PNG", "icon0.png" } }) {
                File src = new File(pg, f[0]);
                if (!src.isFile()) continue;
                try (InputStream in = new FileInputStream(src); OutputStream o = new FileOutputStream(new File(out, f[1]))) { Store.copy(in, o); n++; }
                catch (IOException ignored) { }
            }
        }
        synchronized (TodStore.class) { pic1s[slot()] = null; icon0s[slot()] = null; if (spec == TOD) logoStamp = -1; }
        return n == 0 ? "No PIC1.PNG / ICON0.PNG in the game folder (no key art)." : "The game's key art and icon taken for the launcher.";
    }

    boolean artPresent() { return new File(artDir(), "pic1.png").isFile() || !new File(sfoDir(), "PIC1.PNG").isFile(); }

    Bitmap keyArt(int maxSide) {
        synchronized (TodStore.class) {
            int k = slot();
            if (pic1s[k] != null && pic1Maxes[k] >= maxSide) return pic1s[k];
            pic1s[k] = decode(new File(artDir(), "pic1.png"), maxSide);
            pic1Maxes[k] = maxSide;
            return pic1s[k];
        }
    }

    /* Tools of Destruction's ICON0 is a photo of Ratchet & Clank, not the title. The game cuts the title logo out of its
     * boot movie on the first start (src/ui/tod_logo.cpp) into tod/assets/logo_game.png, as on Windows: that is the ToD
     * icon, and until it exists none (the home screen shows the title text). Re-read when the file changes. */
    File logo()         { return new File(new File(base, "assets"), "logo_game.png"); }
    private static long logoStamp = -1;

    Bitmap icon() {
        synchronized (TodStore.class) {
            int k = slot();
            if (spec == TOD) {
                File f = logo();
                long st = f.isFile() ? f.lastModified() ^ f.length() : 0;
                if (st != 0 && st != logoStamp && !cutLogo(f)) st = 0;   /* an older version's cut, letters missing: the title text until the game has made a new one */
                if (st != logoStamp) { icon0s[k] = st == 0 ? null : decode(f, 1024); logoStamp = st; }
                return icon0s[k];
            }
            if (icon0s[k] == null) icon0s[k] = decode(new File(artDir(), "icon0.png"), 640);
            return icon0s[k];
        }
    }

    /** The mark the game writes into a logo it cut the way it does since 2026-12-30 (src/ui/tod_logo_cut.h: png_marked). */
    private static boolean cutLogo(File f) {
        byte[] h = new byte[57], mark = "tEXtRACiT-logo\0cut 2".getBytes(java.nio.charset.StandardCharsets.ISO_8859_1);
        try (java.io.DataInputStream in = new java.io.DataInputStream(new FileInputStream(f))) { in.readFully(h); }
        catch (IOException e) { return false; }
        for (int i = 0; i < mark.length; i++) if (h[37 + i] != mark[i]) return false;
        return true;
    }

    private static Bitmap decode(File f, int maxSide) {
        if (!f.isFile()) return null;
        maxSide = Math.max(1, Math.min(2048, maxSide));
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        BitmapFactory.decodeFile(f.getPath(), o);
        if (o.outWidth <= 0 || o.outHeight <= 0 || o.outWidth > 32768 || o.outHeight > 32768) return null;
        int side = Math.max(o.outWidth, o.outHeight), k = 1;
        while (side / (k * 2) >= maxSide) k *= 2;
        BitmapFactory.Options d = new BitmapFactory.Options();
        d.inSampleSize = k;
        try { return BitmapFactory.decodeFile(f.getPath(), d); } catch (OutOfMemoryError e) { return null; }
    }
}
