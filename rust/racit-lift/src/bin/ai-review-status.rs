//! ai-review-status: posts the `ai-review` commit status that the main ruleset requires.
//!
//! `ai-review-status --pr N --sha SHA --model MODEL --notes URL [--fail] [--repo OWNER/NAME]`
//!
//! Run it after a fresh agent session that didn't write the change has reviewed the PR's
//! head commit SHA against main (CONTRIBUTING.md, "Code review"). It checks that SHA is
//! still the PR's head (a push since the review needs a new review), that MODEL matches a
//! line of `.github/ai-review-models.txt`, then posts `success` (or `failure` with --fail)
//! on SHA with the model in the description and URL as the link. GitHub can't prove which
//! model reviewed, so the list and the description are a record kept on trust.
//!
//! Needs `gh` signed in with write access to the repo. Exit 0 posted, 1 refused or failed,
//! 2 bad arguments.

use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};

const CONTEXT: &str = "ai-review";
const DEFAULT_REPO: &str = "HighDrexler/RACiT";
const MODELS_FILE: &str = ".github/ai-review-models.txt";

#[derive(Debug, PartialEq)]
struct Args {
    pr: u64,
    sha: String,
    model: String,
    notes: String,
    fail: bool,
    repo: String,
}

fn usage() -> String {
    "usage: ai-review-status --pr N --sha SHA --model MODEL --notes URL [--fail] [--repo OWNER/NAME]"
        .to_string()
}

fn parse(argv: &[String]) -> Result<Args, String> {
    let (mut pr, mut sha, mut model, mut notes) = (None, None, None, None);
    let (mut fail, mut repo) = (false, DEFAULT_REPO.to_string());
    let mut it = argv.iter();
    while let Some(a) = it.next() {
        let mut val = || {
            it.next()
                .cloned()
                .ok_or_else(|| format!("{a} needs a value"))
        };
        match a.as_str() {
            "--pr" => pr = Some(val()?.parse::<u64>().map_err(|_| "--pr takes a number")?),
            "--sha" => sha = Some(val()?),
            "--model" => model = Some(val()?),
            "--notes" => notes = Some(val()?),
            "--repo" => repo = val()?,
            "--fail" => fail = true,
            "-h" | "--help" => return Err(usage()),
            other => return Err(format!("unknown argument {other}\n{}", usage())),
        }
    }
    let need =
        |v: Option<String>, n: &str| v.ok_or_else(|| format!("{n} is required\n{}", usage()));
    let sha = need(sha, "--sha")?;
    if sha.len() != 40 || !sha.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err("--sha takes the full 40-character commit hash".into());
    }
    let notes = need(notes, "--notes")?;
    if !notes.starts_with("https://") {
        return Err("--notes takes an https link to the review notes".into());
    }
    Ok(Args {
        pr: pr.ok_or_else(|| format!("--pr is required\n{}", usage()))?,
        sha: sha.to_ascii_lowercase(),
        model: need(model, "--model")?,
        notes,
        fail,
        repo,
    })
}

/// `*` in a pattern matches any run of characters, everything else literally, case-insensitive.
fn glob(pat: &str, s: &str) -> bool {
    let (p, s) = (pat.to_ascii_lowercase(), s.to_ascii_lowercase());
    let parts: Vec<&str> = p.split('*').collect();
    if parts.len() == 1 {
        return p == s;
    }
    let (first, last) = (parts[0], parts[parts.len() - 1]);
    if !s.starts_with(first) || s.len() < first.len() + last.len() || !s.ends_with(last) {
        return false;
    }
    let mut rest = &s[first.len()..s.len() - last.len()];
    for mid in &parts[1..parts.len() - 1] {
        match rest.find(mid) {
            Some(i) => rest = &rest[i + mid.len()..],
            None => return false,
        }
    }
    true
}

/// The patterns in the models file: one per line, `#` starts a comment.
fn patterns(text: &str) -> Vec<&str> {
    text.lines()
        .map(|l| l.split('#').next().unwrap_or("").trim())
        .filter(|l| !l.is_empty())
        .collect()
}

fn repo_root() -> Result<PathBuf, String> {
    let out = Command::new("git")
        .args(["rev-parse", "--show-toplevel"])
        .output()
        .map_err(|e| format!("git: {e}"))?;
    if !out.status.success() {
        return Err("run it inside the RACiT checkout".into());
    }
    Ok(PathBuf::from(String::from_utf8_lossy(&out.stdout).trim()))
}

fn gh(args: &[&str]) -> Result<String, String> {
    let out = Command::new("gh")
        .args(args)
        .output()
        .map_err(|e| format!("gh: {e} (is the GitHub CLI installed?)"))?;
    if !out.status.success() {
        return Err(format!(
            "gh {}: {}",
            args.join(" "),
            String::from_utf8_lossy(&out.stderr).trim()
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
}

fn run(a: &Args, root: &Path) -> Result<(), String> {
    let list = std::fs::read_to_string(root.join(MODELS_FILE))
        .map_err(|e| format!("{MODELS_FILE}: {e}"))?;
    if a.model.is_empty()
        || !a
            .model
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || "-._".contains(c))
    {
        return Err(format!(
            "{:?} isn't a model id (letters, digits, '-', '.', '_').",
            a.model
        ));
    }
    if !patterns(&list).iter().any(|p| glob(p, &a.model)) {
        return Err(format!(
            "{} isn't in {MODELS_FILE}. Review with a listed model, or add it to the list in a PR.",
            a.model
        ));
    }
    let pr = a.pr.to_string();
    let info = gh(&[
        "pr",
        "view",
        &pr,
        "-R",
        &a.repo,
        "--json",
        "headRefOid,state,baseRefName",
        "-q",
        "[.headRefOid, .state, .baseRefName] | join(\" \")",
    ])?;
    let mut it = info.split_whitespace();
    let (head, pr_state, base) = (
        it.next().unwrap_or(""),
        it.next().unwrap_or(""),
        it.next().unwrap_or(""),
    );
    if pr_state != "OPEN" {
        return Err(format!("PR #{} is {pr_state}, not open.", a.pr));
    }
    if base != "main" {
        return Err(format!(
            "PR #{} targets {base}, not main. The ai-review check is for PRs into main.",
            a.pr
        ));
    }
    if !head.eq_ignore_ascii_case(&a.sha) {
        return Err(format!(
            "PR #{} is at {head} now, not the reviewed {}. Review the new head.",
            a.pr, a.sha
        ));
    }
    let (state, what) = if a.fail {
        ("failure", "blocking findings")
    } else {
        ("success", "no blocking findings")
    };
    // Status descriptions are capped at 140 characters. Count characters, not bytes,
    // so a non-ASCII model name can't split one.
    let desc: String = format!("{}: {what}", a.model).chars().take(140).collect();
    gh(&[
        "api",
        "-X",
        "POST",
        &format!("repos/{}/statuses/{}", a.repo, a.sha),
        "-f",
        &format!("state={state}"),
        "-f",
        &format!("context={CONTEXT}"),
        "-f",
        &format!("description={desc}"),
        "-f",
        &format!("target_url={}", a.notes),
    ])?;
    println!(
        "posted {CONTEXT}: {state} on {} (PR #{}, {})",
        &a.sha[..12],
        a.pr,
        a.model
    );
    Ok(())
}

fn main() -> ExitCode {
    let argv: Vec<String> = std::env::args().skip(1).collect();
    let args = match parse(&argv) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::from(2);
        }
    };
    match repo_root().and_then(|root| run(&args, &root)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("ai-review-status: {e}");
            ExitCode::from(1)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(s: &str) -> Vec<String> {
        s.split_whitespace().map(String::from).collect()
    }

    #[test]
    fn glob_matches() {
        assert!(glob("claude-opus-*", "claude-opus-5-5"));
        assert!(glob("gpt-*-astra", "GPT-6-Astra"));
        assert!(glob("gemini-*neon*", "gemini-3-neon-pro"));
        assert!(glob("deepseek-r2", "deepseek-r2"));
        assert!(!glob("claude-opus-*", "claude-haiku-5-5"));
        assert!(!glob("gpt-*-sol", "gpt-6-luna"));
        assert!(!glob("a*b*c", "acb"));
    }

    #[test]
    fn patterns_skip_comments() {
        assert_eq!(
            patterns("# list\nclaude-opus-*  # Anthropic\n\n gpt-*-sol\n"),
            vec!["claude-opus-*", "gpt-*-sol"]
        );
    }

    #[test]
    fn the_shipped_list_parses_and_rejects_small_models() {
        let list = include_str!("../../../../.github/ai-review-models.txt");
        let p = patterns(list);
        assert!(!p.is_empty());
        assert!(p.iter().any(|x| glob(x, "claude-opus-5-5")));
        assert!(!p.iter().any(|x| glob(x, "claude-haiku-5-5")));
    }

    #[test]
    fn parse_args() {
        let sha = "a".repeat(40);
        let a = parse(&v(&format!(
            "--pr 7 --sha {sha} --model claude-opus-5-5 --notes https://x/y"
        )))
        .unwrap();
        assert_eq!(a.pr, 7);
        assert!(!a.fail);
        assert_eq!(a.repo, DEFAULT_REPO);
        assert!(parse(&v("--pr 7 --sha abc --model m --notes https://x")).is_err());
        assert!(
            parse(&v(&format!(
                "--pr 7 --sha {sha} --model m --notes http://x"
            )))
            .is_err()
        );
        assert!(parse(&v(&format!("--sha {sha} --model m --notes https://x"))).is_err());
        assert!(parse(&v("--bogus")).is_err());
    }
}
