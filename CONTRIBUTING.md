# Contributing to RACiT

RACiT is maintained by two people who do most of their work with AI agents. This is how changes get in, so everyone (and every agent) works the same way. AGENTS.md has the short rules agents follow, and BUILDING.md has the build steps.

## Branches

`main` is the only long-lived branch. Every change is a short branch off current `main`, one concern each, merged back through a pull request. There are no per-platform branches: platform code lives in its folder (`mac/`, `windows/`, `android/`) or behind `#ifdef` on `main`, and each platform's build only includes its own code. Merged branches are deleted.

## Don't duplicate work

This is the most important rule. Both maintainers work on every platform, so the only way to know what's taken is what's open on GitHub.

- **Look first.** Before starting, search open PRs and issues for the feature or the files you'd touch (`gh pr list --state open`, `gh search prs`, `gh search issues`). If it's already there, build on it.
- **Claim it right away.** The moment you start, push the branch and open a draft PR, even with a single commit, titled with what it will do. Don't wait until it works. An open draft PR means it's taken.
- **Build on each other's drafts.** Comment on the draft first, then either push commits to its branch, or branch off it and open your PR against that branch so it merges into theirs. Branches pushed to HighDrexler/RACiT itself can be pushed by both maintainers, and fork branches can be too when "Allow edits by maintainers" is on (the default). Never force-push someone else's branch.
- **Keep drafts small and moving.** One concern per PR, merged within a day or two, so there's less to overlap with.

## Pull requests

1. Search open PRs and issues, then branch off current `main`.
2. Push and open a draft PR right away (see above).
3. Build and test locally on the platforms the change affects. Building isn't playing: a PR that changes the build reaches gameplay on 1.00 and 1.20 (and the EU disc when it's touched) before it's ready. Test on copies of saves.
4. Run `check-repo` (rust/racit-lift). It refuses game data and line-ending churn.
5. Get an AI review (below), fix what it finds, and mark the PR ready.
6. Squash-merge. The PR title becomes the commit, so it says what changed for players or developers.

The description says what was wrong, who it hits and how it showed, what the change does, and which checks actually ran: which platforms, which game versions, at which commit. If a platform still needs a run, say so, and whoever has that platform at hand runs it.

Merge within a day or two so a branch doesn't drift. If `main` moved a lot, merge it into the branch and test again.

## Code review

Every PR is reviewed by an AI agent before it merges, and the author can merge their own PR once that review passes. The reviewer is a fresh session that didn't write the change, on a strong model listed in `.github/ai-review-models.txt` (any vendor). It reviews the exact head commit against `main`. Fix its findings on the branch, or say in the PR why one stays open.

Then post the result:

```sh
rust/racit-lift/target/release/ai-review-status --pr 123 --model claude-opus-5-5 --notes <link to the review notes>
```

It posts the `ai-review` commit status on the PR's head commit, which the `main` ruleset requires. A new push changes the head commit, so it needs a new review. `--fail` posts a failing status instead. The tool needs `gh` signed in with write access.

GitHub can't prove which model did a review, so this works on trust between maintainers: the tool only takes listed models, and the status names the one used. Either maintainer can still review any PR themselves.

## What never goes in the repo

No game files, anywhere: executables (EBOOT.BIN, EBOOT.elf), PRX modules, keys, disc images, PKGs, or the game's audio and video. Not in commits, issues, logs, releases or CI. `check-repo` refuses them. Signing keys and tokens stay outside the repo too.

## Runtime changes

Every change to ps3recomp lives in `patches/ps3recomp-0001-racacit-runtime-fixes.patch`. Keep the runtime as real commits in a ps3recomp clone and regenerate the patch as BUILDING.md says. Don't edit the patch by hand. General fixes also go upstream to sp00nznet/ps3recomp.

## Releases

A release is one commit on `main` for every platform. Whoever makes the draft sets its target to that commit's full SHA, and the notes say `Built from <sha>`. Each maintainer builds their platform's zip or APK from that SHA and uploads it to the same draft with its SHA-256. Whoever publishes checks they all match. Every platform gets the same version number. A patch release (1.3.1) is for compatible fixes, and the notes say when saves or settings changed. Release tags are never moved or deleted.

## Issues

New issues get triaged as they come in, usually by a maintainer's agent: labeled, asked for anything missing (platform, release, game version, hardware, log), and linked to duplicates and the PRs that fix them. Each question gets one answer, so check the thread before replying. Replies go out from the maintainer's own account, in their own words and style. Feature decisions, won't-fix and release dates are the maintainers' call.

## Keeping main safe

Nobody pushes to `main`, admins included. The rulesets in `.github/rulesets/` block pushes, force-pushes and deletion on `main` and protect release tags on GitHub. `.githooks/pre-push` (turned on by `scripts/pipeline.sh`) refuses the same pushes locally, and `.claude/settings.json` denies them to agents. Don't bypass any of these. If one blocks you, open a PR or ask the other maintainer.

## Recovering from a bad change

Nothing pushed to `main` is ever lost: the ruleset blocks force-pushes and deletion. A bad merged PR is undone with the Revert button on the PR (or `git revert <commit>`), and the release tags always point at a known-good build.
