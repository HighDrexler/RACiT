# Contributing to RACiT

RACiT is maintained by two people who do most of their work with AI agents. This is how changes get in, so everyone (and every agent) works the same way. AGENTS.md has the short rules agents follow, and BUILDING.md has the build steps.

## Branches

`main` is the only long-lived branch. Every change is a short branch off current `main`, one concern each, merged back through a pull request. There are no per-platform branches: platform code lives in its folder (`mac/`, `windows/`, `android/`) or behind `#ifdef` on `main`, and each platform's build only includes its own code. Merged branches are deleted.

## Don't duplicate work

This is the most important rule. Both maintainers work on every platform, so the only way to know what's taken is what's open on GitHub.

- **Look first.** Before starting, search open PRs and issues for the feature or the files you'd touch (`gh pr list --state open`, `gh search prs`, `gh search issues`). If it's already there, build on it.
- **Claim it right away.** The moment you start, push the branch and open a draft PR, even with a single commit, titled with what it will do. Don't wait until it works. An open draft PR means it's taken.
- **Build on each other's drafts.** Ask on the draft first. Once its author says OK, push commits to its branch (branches on HighDrexler/RACiT, and fork branches with "Allow edits by maintainers" on). Without an OK, branch off it and open your PR against that branch so it merges into theirs. Never force-push someone else's branch.
- **Keep drafts small and moving.** One concern per PR, aiming to merge within a day or two, so there's less to overlap with.

## Pull requests

1. Search open PRs and issues, then branch off current `main`.
2. Push and open a draft PR right away (see above). A draft doesn't have to build yet.
3. Before marking it ready, build and test locally on the platforms the change affects. Building isn't playing: a PR that changes the build reaches gameplay on 1.00 and 1.20 (and the EU disc when it's touched) before it's ready. Test on copies of saves.
4. Run `check-repo` (rust/racit-lift). It refuses game data and line-ending churn.
5. Get an AI review (below), fix what it finds, and mark the PR ready.
6. Squash-merge. The PR title becomes the commit, so it says what changed for players or developers.

The description says what was wrong, who it hits and how it showed, what the change does, and which checks actually ran: which platforms, which game versions, at which commit. If a platform still needs a run, say so, and whoever has that platform at hand runs it.


Merge within a day or two when you can, so a branch doesn't drift. `main` only takes a PR whose branch is up to date with it, so if `main` moved, merge it into the branch, test again and get the new head reviewed.

## Code review

Every PR is reviewed by an AI agent before it merges, and the author can merge their own PR once that review passes. The reviewer is a fresh session that didn't write the change, on a strong model listed in `.github/ai-review-models.txt` (any vendor). It reviews the exact head commit against current `main`. Fix its findings on the branch, or say in the PR why one stays open. Post the review notes as a PR comment. They name the model and say what was checked, since that's what they're for.

Then post the result, with the full 40-character head SHA that was reviewed and the link to the notes comment:

```sh
cargo build --release --manifest-path rust/racit-lift/Cargo.toml
rust/racit-lift/target/release/ai-review-status --pr 123 --sha 0123456789abcdef0123456789abcdef01234567 --model claude-opus-5-5 --notes "https://github.com/HighDrexler/RACiT/pull/123#issuecomment-1"
```

On Windows the binary is `rust\racit-lift\target\release\ai-review-status.exe` with the same arguments. It refuses a model that isn't listed, a SHA that isn't the PR's current head, and a PR that isn't open into `main`, then posts the `ai-review` commit status the `main` ruleset requires. A new push changes the head, so it needs a new review. `--fail` posts a failing status instead. It needs `gh` signed in (`gh auth status`) with write access to the repo.

What this protects and what it doesn't: it stops a PR from merging without a review of its current head, whether by mistake or because an agent skipped a step. It doesn't stop a maintainer from posting the status by hand, and GitHub can't prove which model did a review. That part works on trust between the two of us, and the notes comment shows what was checked. Either maintainer can still review any PR themselves.

## What never goes in the repo

No game files, anywhere: executables (EBOOT.BIN, EBOOT.elf), PRX modules, keys, disc images, PKGs, or the game's audio and video. Not in commits, issues, logs, releases or CI. `check-repo` refuses them in commits, and the rest is on us. Signing keys and tokens stay outside the repo too.

## Runtime changes

Every change to ps3recomp lives in `patches/ps3recomp-0001-racacit-runtime-fixes.patch`. Keep the runtime as real commits in a ps3recomp clone and regenerate the patch as BUILDING.md says. Don't edit the patch by hand. General fixes also go upstream to sp00nznet/ps3recomp.

## Releases

A release is one commit on `main` for every platform. Whoever makes the draft sets its target to that commit's full SHA, and the notes say `Built from <sha>`. Each maintainer builds their platform's zip or APK from that SHA and uploads it to the same draft, and the notes list each file with its SHA-256 and the commit it was built from. Whoever publishes checks every file lists the same commit as the draft's target. Every platform gets the same version number. A patch release (1.3.1) is for compatible fixes, and the notes say when saves or settings changed. Release tags are never moved or deleted.

## Issues

New issues get triaged as they come in, usually by a maintainer's agent: labeled, asked for anything missing (platform, release, game version, hardware, log), and linked to duplicates and the PRs that fix them. Each question gets one answer, so check the thread before replying. Replies go out from the maintainer's own account, in their own words and style. Feature decisions, won't-fix and release dates are the maintainers' call.

## Keeping main safe

Nobody pushes to `main`, admins included. While the rulesets in `.github/rulesets/` are active, GitHub blocks direct pushes, force-pushes and deletion on `main`, and moving or deleting release tags. An admin can still turn a ruleset off in Settings, so that's a deliberate step, never something an agent does. `.githooks/pre-push` refuses the same pushes before they leave the machine, and `.claude/settings.json` denies the usual commands to Claude Code. Those two catch mistakes, they aren't a lock. Don't bypass any of these. If one blocks you, open a PR or ask the other maintainer.

One-time setup per clone:

```sh
git config core.hooksPath .githooks
gh auth login
```

`scripts/pipeline.sh` sets the hooks path too when nothing else is set. Claude Code reads `AGENTS.md` directly (version 2.1.277 or newer) and loads `.claude/settings.json` from the repo.

## Recovering from a bad change

With the rulesets active, `main` can't be force-pushed or deleted, so every merged commit stays in its history. Undoing a bad PR takes a few minutes:

1. Open the merged PR on GitHub and press **Revert**. GitHub opens a new PR that undoes it.
2. Get it reviewed and merge it like any other PR. If it conflicts because later PRs touched the same lines, revert on a branch instead: `git switch -c revert-123 origin/main`, then `git revert <squash commit sha>`, fix the conflicts, push and open the PR.
3. Players who need a working build right away still have the last release, since release tags can't be moved.

Nobody has to keep a separate backup branch for this. Every commit on `main` is already the backup.
