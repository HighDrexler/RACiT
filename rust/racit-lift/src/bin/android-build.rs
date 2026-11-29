//! android-build: the Android APK from a lifted game, on macOS, Linux or Windows.
//!
//! `android-build setup [--root DIR] [--reset]` fetches the pinned sources the Android build
//! needs into tools/: the runtime as tools/ps3recomp-android (the desktop pin, the desktop patch,
//! then patches/ps3recomp-android.patch on top, so tools/ps3recomp stays the desktop runtime),
//! SDL2 with patches/sdl2-android.patch, Vulkan-Headers, glslang and zlib. Safe to run again: a
//! changed patch is put in afresh. Edits of your own in those two checkouts stop it; --reset
//! throws them away.
//!
//! `android-build patch [--root DIR]` writes patches/ps3recomp-android.patch again from
//! tools/ps3recomp-android: everything there that the desktop patch does not already change.
//! Then setup knows the new patch as its own.
//!
//! `android-build build [options]` builds libmain.so with CMake and the NDK, packages the APK
//! with Gradle, signs it, and checks it (aapt2, apksigner, zipalign, ELF segment alignment).
//! The APK and its debug symbols land in build-android/artifacts.
//!
//! Options:
//!   --root DIR        the RACiT checkout (default: the current directory)
//!   --lift DIR        a checkout whose game/src/recomp, game/spu and game/prx hold the lift
//!                     (default: --root). scripts/pipeline.sh makes them.
//!   --sdk DIR         Android SDK (default: ANDROID_HOME, else the usual per-OS place)
//!   --ndk DIR         Android NDK (default: ANDROID_NDK_HOME, else the newest under SDK/ndk)
//!   --state DIR       native objects and Gradle state (default: ROOT/build-android)
//!   --jobs N          compile jobs (default: CMake's)
//!   --app-id ID       application id (default: build.gradle's). A different id installs
//!                     beside another copy instead of over it.
//!   --keystore FILE   signing key (default: android/racit-independent.keystore, made on the
//!                     first build, never committed). An APK installs over another only when
//!                     both carry the same key.
//!   --native-only     stop after libmain.so;  --package-only: skip the native build
//!   -D NAME=VALUE     passed to CMake as is
//!
//! Exit codes: 0 done, 1 a step failed, 2 bad arguments.

use sha2::{Digest, Sha256};
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};

type Result<T> = std::result::Result<T, String>;

const RUNTIME_REPO: &str = "sp00nznet/ps3recomp";
const DESKTOP_PATCH: &str = "patches/ps3recomp-0001-racacit-runtime-fixes.patch";
const ANDROID_PATCH: &str = "patches/ps3recomp-android.patch";
const SDL_PATCH: &str = "patches/sdl2-android.patch";
const PINS: &[(&str, &str, &str)] = &[
    (
        "Vulkan-Headers",
        "KhronosGroup/Vulkan-Headers",
        "c46850864f4661461b0f6cb9922c058ffea4915e",
    ),
    (
        "glslang-src",
        "KhronosGroup/glslang",
        "2fbed5e1fb43a1c480fe020e3bb686a31010989a",
    ),
    (
        "zlib",
        "madler/zlib",
        "767c4c947852e143f582c85f14cf573411df1b35",
    ),
    (
        "SDL2-src",
        "libsdl-org/SDL",
        "5d249570393f7a37e037abf22cd6012a4cc56a71",
    ),
];
/// Marks a checkout whose changes are only the listed patches, with their hash.
const STAMP: &str = ".racit-patches";

fn run(cmd: &mut Command) -> Result<()> {
    let shown = format!("{cmd:?}");
    let status = cmd.status().map_err(|e| format!("{shown}: {e}"))?;
    if status.success() {
        Ok(())
    } else {
        Err(format!("{shown} failed ({status})"))
    }
}

fn output(cmd: &mut Command) -> Result<String> {
    let shown = format!("{cmd:?}");
    let out = cmd.output().map_err(|e| format!("{shown}: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "{shown} failed: {}",
            String::from_utf8_lossy(&out.stderr).trim()
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

fn git(dir: &Path) -> Command {
    let mut c = Command::new("git");
    c.arg("-C")
        .arg(dir)
        .args(["-c", "core.autocrlf=false", "-c", "core.eol=lf"]);
    c
}

/// The desktop runtime pin: mac/setup_macos.sh's COMMIT=, so the two never drift apart.
fn runtime_pin(root: &Path) -> Result<String> {
    let text = fs::read_to_string(root.join("mac/setup_macos.sh"))
        .map_err(|e| format!("mac/setup_macos.sh: {e}"))?;
    text.lines()
        .find_map(|l| l.strip_prefix("COMMIT=").map(|c| c.trim().to_string()))
        .filter(|c| c.len() == 40)
        .ok_or_else(|| "mac/setup_macos.sh has no COMMIT= line".to_string())
}

fn pin(root: &Path, dir: &str, repo: &str, commit: &str, reset: bool) -> Result<PathBuf> {
    let path = root.join("tools").join(dir);
    if !path.join(".git").exists() {
        fs::create_dir_all(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        if fs::read_dir(&path)
            .map(|mut d| d.next().is_some())
            .unwrap_or(false)
        {
            return Err(format!(
                "{} is not a Git checkout. Use an empty directory or the pinned checkout.",
                path.display()
            ));
        }
        run(git(&path).args(["init", "-q"]))?;
        run(git(&path).args([
            "remote",
            "add",
            "origin",
            &format!("https://github.com/{repo}"),
        ]))?;
    }
    let head = output(git(&path).args(["rev-parse", "--verify", "-q", "HEAD"])).unwrap_or_default();
    if head.trim() != commit {
        if !head.trim().is_empty() && !reset {
            return Err(format!(
                "{} is at {}, this tree needs {commit}. Run again with --reset to move it (throws away changes there).",
                path.display(),
                &head.trim()[..head.trim().len().min(12)]
            ));
        }
        run(git(&path).args(["fetch", "-q", "--depth", "1", "origin", commit]))?;
        run(git(&path).args(["checkout", "-q", "-f", "--detach", "FETCH_HEAD"]))?;
        let _ = fs::remove_file(path.join(STAMP));
    }
    println!("tools/{dir}: {repo} at {commit}");
    Ok(path)
}

/// Puts `patches` (in order) on the pinned checkout `dir`, unless they are on it already.
fn patch(root: &Path, dir: &Path, patches: &[&str], reset: bool) -> Result<()> {
    let mut h = Sha256::new();
    for p in patches {
        h.update(fs::read(root.join(p)).map_err(|e| format!("{p}: {e}"))?);
    }
    let want = hex(&h.finalize());
    let stamp = dir.join(STAMP);
    let have = fs::read_to_string(&stamp).unwrap_or_default();
    if have.trim() == want {
        println!("{}: patches already in", dir.display());
        return Ok(());
    }
    let dirty = !output(git(dir).args(["status", "--porcelain", "--untracked-files=no"]))?
        .trim()
        .is_empty();
    if dirty && have.is_empty() && !reset {
        return Err(format!(
            "{} has changes of its own. Run again with --reset to throw them away.",
            dir.display()
        ));
    }
    // Ours (an older patch) or --reset: back to the pin, then the patches afresh.
    run(git(dir).args(["checkout", "-q", "-f", "HEAD", "--", "."]))?;
    run(git(dir).args(["clean", "-q", "-fd"]))?;
    for p in patches {
        run(git(dir)
            .arg("apply")
            .arg("--whitespace=nowarn")
            .arg(root.join(p)))?;
        println!("{}: {p} applied", dir.display());
    }
    fs::write(&stamp, format!("{want}\n")).map_err(|e| format!("{}: {e}", stamp.display()))?;
    Ok(())
}

/// patches/ps3recomp-android.patch from tools/ps3recomp-android: the working tree against the
/// pin with the desktop patch applied, through a scratch index so the checkout is left alone.
fn write_patch(root: &Path) -> Result<()> {
    let dir = root.join("tools/ps3recomp-android");
    let index = dir.join(".git/racit-android-index");
    let with_index = |args: &[&str]| -> Command {
        let mut c = git(&dir);
        c.env("GIT_INDEX_FILE", &index).args(args);
        c
    };
    let _ = fs::remove_file(&index);
    run(&mut with_index(&["read-tree", "HEAD"]))?;
    run(with_index(&["apply", "--cached", "--whitespace=nowarn"]).arg(root.join(DESKTOP_PATCH)))?;
    // New files of the overlay, so the diff shows them (the stamp is setup's, not the runtime's).
    run(&mut with_index(&[
        "add",
        "-A",
        "-N",
        "--",
        ".",
        &format!(":!{STAMP}"),
    ]))?;
    let diff = output(&mut with_index(&[
        "diff",
        "--binary",
        "--",
        ".",
        &format!(":!{STAMP}"),
    ]));
    let _ = fs::remove_file(&index);
    let diff = diff?;
    let out = root.join(ANDROID_PATCH);
    fs::write(&out, &diff).map_err(|e| format!("{}: {e}", out.display()))?;
    // The checkout now matches the new patch: record it, so setup leaves it as it is.
    let mut h = Sha256::new();
    for p in [DESKTOP_PATCH, ANDROID_PATCH] {
        h.update(fs::read(root.join(p)).map_err(|e| format!("{p}: {e}"))?);
    }
    fs::write(dir.join(STAMP), format!("{}\n", hex(&h.finalize())))
        .map_err(|e| format!("stamp: {e}"))?;
    println!("{}: {} lines", out.display(), diff.lines().count());
    Ok(())
}

fn setup(root: &Path, reset: bool) -> Result<()> {
    let runtime = pin(
        root,
        "ps3recomp-android",
        RUNTIME_REPO,
        &runtime_pin(root)?,
        reset,
    )?;
    patch(root, &runtime, &[DESKTOP_PATCH, ANDROID_PATCH], reset)?;
    for (dir, repo, commit) in PINS {
        let path = pin(root, dir, repo, commit, reset)?;
        if *dir == "SDL2-src" {
            patch(root, &path, &[SDL_PATCH], reset)?;
        }
    }
    println!("Ready: lift with scripts/pipeline.sh, then android-build build.");
    Ok(())
}

struct Opts {
    root: PathBuf,
    lift: Option<PathBuf>,
    sdk: Option<PathBuf>,
    ndk: Option<PathBuf>,
    state: Option<PathBuf>,
    jobs: Option<String>,
    app_id: Option<String>,
    keystore: Option<PathBuf>,
    native_only: bool,
    package_only: bool,
    reset: bool,
    defines: Vec<String>,
}

fn host_tag() -> &'static str {
    // The NDK's prebuilt folder: x86-64 names, also on Apple Silicon (universal binaries).
    if cfg!(target_os = "macos") {
        "darwin-x86_64"
    } else if cfg!(windows) {
        "windows-x86_64"
    } else {
        "linux-x86_64"
    }
}

fn exe(name: &str) -> String {
    if cfg!(windows) {
        format!("{name}.exe")
    } else {
        name.to_string()
    }
}

fn default_sdk() -> Option<PathBuf> {
    for v in ["ANDROID_HOME", "ANDROID_SDK_ROOT"] {
        if let Some(p) = env::var_os(v) {
            return Some(PathBuf::from(p));
        }
    }
    let home = env::var_os(if cfg!(windows) {
        "LOCALAPPDATA"
    } else {
        "HOME"
    })
    .map(PathBuf::from)?;
    // Android Studio's place: ~/Library/Android/sdk on macOS, Android/Sdk under the home
    // folder on Linux and under %LOCALAPPDATA% on Windows.
    let p = if cfg!(target_os = "macos") {
        home.join("Library/Android/sdk")
    } else {
        home.join("Android/Sdk")
    };
    p.exists().then_some(p)
}

/// The newest NDK under SDK/ndk, by version number.
fn newest_ndk(sdk: &Path) -> Option<PathBuf> {
    let mut best: Option<(Vec<u64>, PathBuf)> = None;
    for e in fs::read_dir(sdk.join("ndk")).ok()?.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        let Ok(v) = name
            .split('.')
            .map(str::parse::<u64>)
            .collect::<std::result::Result<Vec<_>, _>>()
        else {
            continue;
        };
        if !e
            .path()
            .join("build/cmake/android.toolchain.cmake")
            .exists()
        {
            continue;
        }
        if best.as_ref().is_none_or(|(b, _)| v > *b) {
            best = Some((v, e.path()));
        }
    }
    best.map(|(_, p)| p)
}

fn gradle_value(text: &str, key: &str) -> Option<String> {
    text.lines().find_map(|l| {
        let rest = l.trim().strip_prefix(key)?.trim();
        Some(rest.trim_matches(|c| c == '\'' || c == '"').to_string())
    })
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn sha256_file(p: &Path) -> Result<String> {
    let bytes = fs::read(p).map_err(|e| format!("{}: {e}", p.display()))?;
    Ok(hex(&Sha256::digest(&bytes)))
}

fn newest_build_tools(sdk: &Path) -> Result<PathBuf> {
    let mut v: Vec<PathBuf> = fs::read_dir(sdk.join("build-tools"))
        .map_err(|e| format!("{}/build-tools: {e}", sdk.display()))?
        .flatten()
        .map(|e| e.path())
        .collect();
    v.sort_by_key(|p| {
        p.file_name().map(|n| {
            n.to_string_lossy()
                .split('.')
                .map(|x| x.parse::<u64>().unwrap_or(0))
                .collect::<Vec<_>>()
        })
    });
    v.pop()
        .ok_or_else(|| "no SDK build-tools installed".to_string())
}

/// What an installed copy is checked against: package, version, ABI, signature, zip and ELF
/// alignment. Packaging only; it says nothing about gameplay.
fn check_apk(
    apk: &Path,
    jni: &Path,
    sdk: &Path,
    llvm: &Path,
    app_id: &str,
    version_code: &str,
) -> Result<()> {
    let bt = newest_build_tools(sdk)?;
    let badging = output(
        Command::new(bt.join(exe("aapt2")))
            .args(["dump", "badging"])
            .arg(apk),
    )?;
    let first = badging.lines().next().unwrap_or("");
    let want = format!("package: name='{app_id}' versionCode='{version_code}'");
    if !first.starts_with(&want) {
        return Err(format!("APK identity is \"{first}\"; expected {want}"));
    }
    if !badging
        .lines()
        .any(|l| l.trim() == "native-code: 'arm64-v8a'")
    {
        return Err("APK must hold the arm64-v8a native code and nothing else".into());
    }
    let signer = bt.join(if cfg!(windows) {
        "apksigner.bat"
    } else {
        "apksigner"
    });
    run(Command::new(signer)
        .args(["verify", "--print-certs"])
        .arg(apk)
        .stdout(std::process::Stdio::null()))?;
    run(Command::new(bt.join(exe("zipalign")))
        .args(["-c", "-P", "16", "4"])
        .arg(apk))?;
    // Every LOAD segment of every packaged library aligned for 16 KB pages.
    let libs: Vec<PathBuf> = fs::read_dir(jni)
        .map_err(|e| format!("{}: {e}", jni.display()))?
        .flatten()
        .map(|e| e.path())
        .collect();
    for lib in &libs {
        let ph = output(
            Command::new(llvm.join("bin").join(exe("llvm-readelf")))
                .args(["-W", "-l"])
                .arg(lib),
        )?;
        for l in ph.lines().filter(|l| l.trim_start().starts_with("LOAD")) {
            let align = l.split_whitespace().last().unwrap_or("0");
            let a = u64::from_str_radix(align.trim_start_matches("0x"), 16).unwrap_or(0);
            if a < 0x4000 {
                return Err(format!(
                    "{}: LOAD segment aligned to {align}, needs 0x4000 (16 KB pages)",
                    lib.display()
                ));
            }
        }
    }
    println!(
        "APK checks passed: {app_id} {version_code}, arm64-v8a, signed, 16 KB aligned ({} libraries)",
        libs.len()
    );
    Ok(())
}

fn build(o: &Opts) -> Result<()> {
    let root = &o.root;
    let android = root.join("android");
    let sdk = o
        .sdk
        .clone()
        .or_else(default_sdk)
        .ok_or("No Android SDK: pass --sdk or set ANDROID_HOME")?;
    let ndk = o
        .ndk
        .clone()
        .or_else(|| env::var_os("ANDROID_NDK_HOME").map(PathBuf::from))
        .or_else(|| newest_ndk(&sdk))
        .ok_or("No NDK: install one with sdkmanager, or pass --ndk")?;
    let toolchain = ndk.join("build/cmake/android.toolchain.cmake");
    if !toolchain.exists() {
        return Err(format!("{} is not an NDK", ndk.display()));
    }
    let llvm = ndk.join("toolchains/llvm/prebuilt").join(host_tag());
    let state = o
        .state
        .clone()
        .unwrap_or_else(|| root.join("build-android"));
    let native = state.join("native");
    let artifacts = state.join("artifacts");
    let jni = android.join("app/src/main/jniLibs/arm64-v8a");
    for d in [&native, &artifacts, &jni] {
        fs::create_dir_all(d).map_err(|e| format!("{}: {e}", d.display()))?;
    }
    let gradle_file = fs::read_to_string(android.join("app/build.gradle"))
        .map_err(|e| format!("app/build.gradle: {e}"))?;
    let version_code =
        gradle_value(&gradle_file, "versionCode").ok_or("no versionCode in app/build.gradle")?;
    let version_name =
        gradle_value(&gradle_file, "versionName").ok_or("no versionName in app/build.gradle")?;
    let default_id = gradle_value(
        &gradle_file,
        "applicationId project.findProperty('racitAppId') ?:",
    )
    .ok_or("no applicationId in app/build.gradle")?;
    let app_id = o.app_id.clone().unwrap_or(default_id);
    println!(
        "NDK {} | SDK {} | {app_id} {version_name} ({version_code})",
        ndk.display(),
        sdk.display()
    );

    if !o.package_only {
        let lift = o.lift.clone().unwrap_or_else(|| root.clone());
        let mut cfg = Command::new("cmake");
        cfg.arg("-S")
            .arg(android.join("app/src/main/cpp"))
            .arg("-B")
            .arg(&native)
            .args(["-G", "Ninja"]);
        cfg.arg(format!("-DCMAKE_TOOLCHAIN_FILE={}", toolchain.display()));
        cfg.args([
            "-DANDROID_ABI=arm64-v8a",
            "-DANDROID_PLATFORM=android-29",
            "-DANDROID_STL=c++_shared",
            "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",
            "-DCMAKE_BUILD_TYPE=Release",
        ]);
        cfg.arg(format!(
            "-DRECOMP_DIR={}",
            lift.join("game/src/recomp").display()
        ));
        cfg.arg(format!("-DSPU_DIR={}", lift.join("game/spu").display()));
        cfg.arg(format!("-DPRX_DIR={}", lift.join("game/prx").display()));
        if cfg!(windows) {
            cfg.arg("-DCMAKE_OBJECT_PATH_MAX=240");
        }
        for d in &o.defines {
            cfg.arg(format!("-D{d}"));
        }
        run(&mut cfg)?;
        let mut b = Command::new("cmake");
        b.arg("--build").arg(&native);
        if let Some(j) = &o.jobs {
            b.args(["--parallel", j]);
        }
        b.args(["--target", "RaCACiTRecomp", "SDL2"]);
        run(&mut b)?;
        let strip = llvm.join("bin").join(exe("llvm-strip"));
        for (from, to) in [
            ("game/libmain.so", "libmain.so"),
            ("SDL2/libSDL2.so", "libSDL2.so"),
        ] {
            run(Command::new(&strip)
                .arg("--strip-unneeded")
                .arg(native.join(from))
                .arg("-o")
                .arg(jni.join(to)))?;
        }
        let cxx = llvm.join("sysroot/usr/lib/aarch64-linux-android/libc++_shared.so");
        fs::copy(&cxx, jni.join("libc++_shared.so"))
            .map_err(|e| format!("{}: {e}", cxx.display()))?;
        // Debug symbols kept beside the APK, for crash addresses and profiles from a device.
        let symbols = artifacts.join("symbols").join(&version_name);
        fs::create_dir_all(&symbols).map_err(|e| format!("{}: {e}", symbols.display()))?;
        for (from, to) in [
            ("game/libmain.so", "libmain.so.debug"),
            ("SDL2/libSDL2.so", "libSDL2.so.debug"),
        ] {
            run(Command::new(llvm.join("bin").join(exe("llvm-objcopy")))
                .args(["--only-keep-debug", "--compress-debug-sections=zlib"])
                .arg(native.join(from))
                .arg(symbols.join(to)))?;
        }
        if o.native_only {
            println!("Native build done: {}", jni.display());
            return Ok(());
        }
    }

    let keystore = o
        .keystore
        .clone()
        .unwrap_or_else(|| android.join("racit-independent.keystore"));
    if !keystore.exists() {
        let keytool = env::var_os("JAVA_HOME")
            .map(|j| PathBuf::from(j).join("bin").join(exe("keytool")))
            .unwrap_or_else(|| "keytool".into());
        run(Command::new(keytool)
            .args(["-genkeypair", "-keystore"])
            .arg(&keystore)
            .args([
                "-storepass",
                "android",
                "-keypass",
                "android",
                "-alias",
                "racacit",
                "-keyalg",
                "RSA",
                "-keysize",
                "3072",
                "-validity",
                "10000",
                "-dname",
                "CN=RACiT Independent Android Development",
            ]))?;
    }
    let sdk_dir = sdk.display().to_string().replace('\\', "/");
    fs::write(
        android.join("local.properties"),
        format!("sdk.dir={sdk_dir}\n"),
    )
    .map_err(|e| format!("local.properties: {e}"))?;
    let gradlew = android.join(if cfg!(windows) {
        "gradlew.bat"
    } else {
        "gradlew"
    });
    run(Command::new(&gradlew)
        .current_dir(&android)
        .args(["--no-daemon", "--console=plain", "assembleRelease"])
        .arg(format!("-PracitAppId={app_id}"))
        .arg(format!("-PracitKeystore={}", keystore.display())))?;
    let built = android.join("app/build/outputs/apk/release/app-release.apk");
    let apk = artifacts.join(format!("RACiT-{version_name}-arm64.apk"));
    fs::copy(&built, &apk).map_err(|e| format!("{}: {e}", built.display()))?;
    let hash = sha256_file(&apk)?;
    let name = apk.file_name().unwrap().to_string_lossy().into_owned();
    fs::write(
        artifacts.join(format!("{name}.sha256")),
        format!("{hash}  {name}\n"),
    )
    .map_err(|e| format!("sha256: {e}"))?;
    check_apk(&apk, &jni, &sdk, &llvm, &app_id, &version_code)?;
    println!("APK: {}\nSHA-256: {hash}", apk.display());
    Ok(())
}

fn parse(args: &[String]) -> std::result::Result<(String, Opts), String> {
    let mut o = Opts {
        root: PathBuf::from("."),
        lift: None,
        sdk: None,
        ndk: None,
        state: None,
        jobs: None,
        app_id: None,
        keystore: None,
        native_only: false,
        package_only: false,
        reset: false,
        defines: vec![],
    };
    let mut it = args.iter();
    let cmd = it
        .next()
        .cloned()
        .ok_or("usage: android-build setup|patch|build [options]")?;
    while let Some(a) = it.next() {
        let mut val = || it.next().cloned().ok_or(format!("{a} needs a value"));
        match a.as_str() {
            "--root" => o.root = val()?.into(),
            "--lift" => o.lift = Some(val()?.into()),
            "--sdk" => o.sdk = Some(val()?.into()),
            "--ndk" => o.ndk = Some(val()?.into()),
            "--state" => o.state = Some(val()?.into()),
            "--jobs" => o.jobs = Some(val()?),
            "--app-id" => o.app_id = Some(val()?),
            "--keystore" => o.keystore = Some(val()?.into()),
            "-D" => o.defines.push(val()?),
            "--native-only" => o.native_only = true,
            "--package-only" => o.package_only = true,
            "--reset" => o.reset = true,
            d if d.starts_with("-D") && d.len() > 2 => o.defines.push(d[2..].to_string()),
            _ => return Err(format!("unknown argument {a}")),
        }
    }
    o.root = fs::canonicalize(&o.root).map_err(|e| format!("{}: {e}", o.root.display()))?;
    if let Some(l) = &o.lift {
        o.lift = Some(fs::canonicalize(l).map_err(|e| format!("{}: {e}", l.display()))?);
    }
    Ok((cmd, o))
}

fn main() -> ExitCode {
    let args: Vec<String> = env::args().skip(1).collect();
    let (cmd, o) = match parse(&args) {
        Ok(x) => x,
        Err(e) => {
            eprintln!("android-build: {e}");
            return ExitCode::from(2);
        }
    };
    let r = match cmd.as_str() {
        "setup" => setup(&o.root, o.reset),
        "patch" => write_patch(&o.root),
        "build" => build(&o),
        _ => {
            eprintln!("android-build: unknown command {cmd} (setup, patch or build)");
            return ExitCode::from(2);
        }
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("android-build: {e}");
            ExitCode::from(1)
        }
    }
}
