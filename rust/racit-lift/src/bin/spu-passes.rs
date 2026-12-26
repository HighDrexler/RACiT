//! spu-passes: the x86 speed passes (racit_lift::spu_pass) over every lifted SPU module, after the lift.
//!
//!     spu-passes [--root RACIT] [--spu-dir DIR] [--check]
//!
//! DIR (default game/spu, or RACACIT_SPU_DIR) holds MODULE/spu_recomp.c. The float runs to leave as lifted
//! come from scripts/spu_fx_skip.txt. --check says what would change and writes nothing.

use racit_lift::spu_pass::{self, Stats};
use racit_lift::{Result, base, default_root, parallel_map, read, write_if_changed};
use std::path::PathBuf;
use std::process::ExitCode;

fn run() -> Result<()> {
    let mut root = default_root();
    let mut dir = std::env::var_os("RACACIT_SPU_DIR").map(PathBuf::from);
    let mut check = false;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        let mut value = || args.next().ok_or(format!("{a} needs a value"));
        match a.as_str() {
            "--root" => root = value()?.into(),
            "--spu-dir" => dir = Some(value()?.into()),
            "--check" => check = true,
            _ => return Err(format!("unknown argument {a}")),
        }
    }
    let dir = dir.unwrap_or_else(|| root.join("game/spu"));
    let list = String::from_utf8_lossy(&read(&root.join("scripts/spu_fx_skip.txt"))?).into_owned();
    let skips = spu_pass::parse_skips(&list)?;
    let mut files: Vec<PathBuf> = std::fs::read_dir(&dir)
        .map_err(|e| format!("{}: {e}", dir.display()))?
        .flatten()
        .map(|e| e.path().join("spu_recomp.c"))
        .filter(|p| p.is_file())
        .collect();
    files.sort();
    if files.is_empty() {
        return Err(format!("{}: no lifted SPU modules", dir.display()));
    }
    let jobs = std::thread::available_parallelism().map_or(4, |n| n.get());
    let results = parallel_map(&files, jobs, |p| -> Result<Option<Stats>> {
        let text = String::from_utf8(read(p)?).map_err(|e| format!("{}: {e}", p.display()))?;
        let at = |e| format!("{}: {e}", base(p.parent().unwrap_or(p)));
        let passed = spu_pass::apply(&text, &skips).map_err(at)?;
        let (now, mut stats) = match &passed {
            Some((t, s)) => (t, *s),
            None => (&text, Stats::default()),
        };
        let hooked = spu_pass::hook(&base(p.parent().unwrap_or(p)), now).map_err(at)?;
        stats.hooked = usize::from(hooked.is_some());
        let Some(new) = hooked.or(passed.map(|(t, _)| t)) else {
            return Ok(None);
        };
        if !check {
            write_if_changed(p, new.as_bytes())?;
        }
        Ok(Some(stats))
    });
    let (mut t, mut n) = (Stats::default(), 0);
    for r in results {
        if let Some(s) = r? {
            n += 1;
            t.regions += s.regions;
            t.entries += s.entries;
            t.lines += s.lines;
            t.shufbs += s.shufbs;
            t.runs += s.runs;
            t.hooked += s.hooked;
        }
    }
    let known: usize = skips.values().map(|s| s.len()).sum();
    println!(
        "{n} of {} modules: {} regions split ({} entries moved, {} lines copied), {} shufb(x, x, c), {} of {known} listed float runs left as lifted, {} with native loops{}",
        files.len(),
        t.regions,
        t.entries,
        t.lines,
        t.shufbs,
        t.runs,
        t.hooked,
        if check { " [check only]" } else { "" }
    );
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("spu-passes: {e}");
            ExitCode::FAILURE
        }
    }
}
