# Agent instructions for RACiT

Read `BUILDING.md` first. It has the build steps, the layout and how to change the runtime.

## Where this is going: a Rust engine

- The long-term goal is a full game engine in Rust, built the way modern engines are: jobs with explicit dependencies instead of PS3-style SPU mailboxes and spin-waits, data laid out for the host CPU, a fixed simulation clock with render interpolation, and a native renderer instead of translating the RSX command stream. It runs A Crack in Time and Into the Nexus, and later Tools of Destruction, Quest for Booty and the other PS3 Ratchet & Clank games on the same engine generation. `docs/rust-engine.md` has the plan.
- The recompiled code stays the reference and the fallback, so the game is playable at every step. Parts move to Rust one at a time behind the existing C ABI, and each one ships when it matches the code it replaces.
- Rewrite in Rust as you go. When a change touches code that profiling shows is performance critical (SPU jobs such as collision, the RSX command walker, job dispatch, PPU and SPU sync, timing), write the change as a Rust module rather than adding more C or C++ there. Other runtime and game code moves when you're already changing it and the port is small enough to check.
- The direction is agreed here, so a port doesn't need its own sign-off before work starts. It's normal work in normal PRs under the same rules: a draft PR first, one concern per PR, gameplay on 1.00 and 1.20, AI review. Either maintainer can raise a problem on the PR like any other.
- A port matches before it's faster: same outputs from copies of the same state on 1.00 and 1.20 (and EU when it's affected). The old path stays selectable until the port has passed on every platform and version it touches, then it's removed.
- Rust runtime code builds on every platform the runtime does: Windows (MSVC), macOS, Linux and Android (NDK), through cargo called from CMake. The first PR that links Rust into the game proves that on all four before anything depends on it. Panics never cross the C ABI.
- A port that regresses frame rate, behavior or a platform build doesn't merge until it's fixed. That's a reason to fix the port, not to drop the direction. New runtime and engine subsystems go in Rust, not C or C++.

## Scripts are Rust

- Write every new script, build step, check and tool in Rust, in a crate under `rust/` (today `rust/racit-lift`, one binary per tool in `src/bin/`). Don't add Python, shell, JS or other languages for this.
- When you change an existing Python or shell script, port it to Rust in the same change, switch its callers and delete the old script. Keep its behavior, its error messages' meaning and its exit codes.
- Check a port against the script it replaces: same generated files byte for byte on NA 1.00 and update 1.20 (and the EU disc when you have it) before the old one goes.
- Exceptions: ps3recomp's own Python tools (`tools/ps3recomp/tools/*.py`, upstream's), CMake files, and short shell entry points such as `scripts/pipeline.sh` that only call tools in order. New logic in those goes into a Rust tool they call.
- Use the latest stable Rust and edition. Run `cargo fmt`, `cargo clippy` and `cargo test` in the crate you touch.

## Game code hooks

- Comments and docs say which game versions code runs on, and check it against the 1.20 recipe: a hook patch-lift adds for the disc usually has a 1.20 recipe entry too.
- A hook in the generated code goes into both lifts: the disc's (patch-lift) and update 1.20's recipe (`versions/BCUS98124-1.20-hooks.json`, fingerprinted edits per function). Find the 1.20 function by its normalized code, not by its address.
- The build stops when a required hook is missing or applied twice. Keep it that way.

## Runtime changes

- Every change to ps3recomp lives in `patches/ps3recomp-0001-racacit-runtime-fixes.patch`. Regenerate it as `BUILDING.md` says, with `core.autocrlf=false`, so line endings don't churn.
- After regenerating it, run `rust/racit-lift/target/release/check-repo` (scripts/pipeline.sh runs it too and stops on a problem): no CRLF lines added, no line changed only by its line ending. Also check `git diff --stat` on the patch is about the size of your change. A patch diff that rewrites whole files means Git changed their line endings (on Windows, `git config --global core.autocrlf false`). Fix that before committing. The 1.2 commit rewrote three files that way, about 12,500 lines with no change, and every runtime change after it conflicted.
- The runtime runs on Windows, macOS, Linux and Android. Text players see doesn't name one system's settings or tools unless it's inside that platform's `#ifdef`.
- State that more than one thread reads or writes goes through atomics (or a lock), with the order spelled out in code. A comment that a racing thread "sees both or neither" isn't a guarantee in C, and ARM cores (Apple Silicon, Android) do reorder plain stores.
- New on-screen elements don't cover existing ones: the FPS counter is at the top left, trophies at the top right.

## Pull requests

- Run `check-repo` (rust/racit-lift) before committing. It also refuses tracked game data: executables, firmware modules, keys, disc images, packages, the game's audio and video, and any file over 10 MB.
- A change that adds, removes or changes a setting (launcher option, in-game menu entry or `settings.txt` name) updates the Settings tables in `README.md` in the same PR: name, default and what it does, in words a player understands.
- Every change reaches `main` through a pull request. Don't push to `main` directly, even for a release: a release is a set of merged PRs, then a release commit that only bumps versions and notes if one is needed.
- `main` and the `v*` release tags are protected by the rulesets in `.github/rulesets/` (imported under Settings > Rules > Rulesets). If a push is refused, open a PR. Don't ask for a bypass.
- One concern per PR, on current `main`.
- The description says what was wrong, who it hits and how it showed, what the change does, and only the checks that actually ran, with their scope (which platform, which game version).
- A PR that changes the build reaches gameplay on 1.00 and 1.20 before it's ready. Keep owner saves untouched: test on copies.

## Releases

- A release is built from one commit on `main`, the same for every platform. The draft release's target is that commit's full SHA, not `main`, and its notes say `Built from <sha>`.
- Before building a platform's zip for a draft, check out that SHA (`git checkout <sha>`), not the tip of `main`. If `main` has moved and the release should include the new commits, move the draft's target and the notes to the new SHA, and rebuild every zip already on the draft from it.
- Each zip goes on the same draft. Whoever publishes checks that every zip was built from the SHA in the notes. The tag is created at that SHA when the draft is published.
