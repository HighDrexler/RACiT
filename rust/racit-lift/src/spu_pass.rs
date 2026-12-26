//! Speed passes over a lifted SPU module (spu_recomp.c), for x86. The code keeps its results: each pass only
//! changes how the compiler sees it. A module that has been through them carries MARK and is left alone.
//!
//! 1. shufb(x, x, c), over a third of the lifted shufbs, becomes spu_shufb_aa(x, c): one table lookup instead
//!    of two and a select (spu_helpers.h).
//!
//! 2. Loops with side entries. A region is one C function for several SPU blocks, entered through a switch on
//!    the entry address, with a case for every block start the function finder saw. Many of those lie inside a
//!    loop, and a switch that can jump into the middle of a loop makes the loop irreducible: LLVM then hoists
//!    nothing out of it and keeps the SPU registers in memory. The entries are real (an interrupt resumes at an
//!    inner loop's back edge, a job call returns into a loop, a computed branch lands there), so such a region
//!    is split: it keeps the entries that leave its loops reducible, and a copy of it as it was, `REGION_cold`,
//!    takes the others. The copy runs until it reaches a label the region takes; there it stores its register
//!    locals back and goes on in the region. It is the same code from that label either way.
//!    First written for the Android port (scripts/android_spu_fast2.py there).
//!
//! 3. SPU_FX_BLOCKS (spu_lifter.py --fx-blocks) tests the float range once per run of ops and does the run
//!    again when the test fires. In the few runs of scripts/spu_fx_skip.txt it nearly always fires (square
//!    roots of zero, vectors with unused lanes): those keep the ops as lifted where SPU_FX_SKIP_HOT is set.
//!
//! 4. HOOKS: a few loops the game spends most of its SPU time in have a form written by hand for x86
//!    (game/spu_native). The lifted function calls it first; what it does not take, the lifted code does.
//!    This pass has a mark of its own, NATIVE_MARK, so it also reaches modules the others have been through.

use crate::Result;
use regex::Regex;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::sync::LazyLock;

pub const MARK: &str = "/* spu-passes: shufb_aa, loop entries, float runs */";
pub const NATIVE_MARK: &str = "/* spu-passes: native loops */";

/// How a lifted function reaches its hand-written form.
enum Hook {
    /// A call at the function's start; the lifted code goes on from the registers it leaves.
    First(&'static str),
    /// The same, and the call also gets the lifted function itself: that becomes a static one, `_lift_`.
    Around(&'static str),
    /// The form returns whether it did all of the function's work.
    Whole(&'static str),
    /// The same, but it has left the function too (pc, trampoline): nothing may follow it.
    Leaves(&'static str),
}

/// Module, header in game/, and the functions (by address) with their forms.
type Module = (&'static str, &'static str, &'static [(&'static str, Hook)]);
const HOOKS: &[Module] = &[
    (
        "sub_BFD480_04000",
        "spu_native/racacit_native_mix.h",
        &[
            ("00004980", Hook::Around("racacit_mix_4980")),
            ("00004C00", Hook::First("racacit_mix_4c00")),
            ("00004CC0", Hook::First("racacit_mix_4cc0")),
            ("00005288", Hook::First("racacit_mix_5288")),
        ],
    ),
    (
        "job_AFA200",
        "spu_native/racacit_native_cull.h",
        &[
            ("00000120", Hook::Whole("racacit_cull_120")),
            ("000003D0", Hook::Whole("racacit_cull_3d0")),
        ],
    ),
    (
        "job_B9B580",
        "spu_native/racacit_native_broad.h",
        &[
            ("00003E38", Hook::Whole("racacit_broad_3e38")),
            ("00003F18", Hook::Whole("racacit_broad_3f18")),
            ("00003FF0", Hook::Whole("racacit_broad_3ff0")),
            ("00004260", Hook::Whole("racacit_broad_4260")),
            ("00004650", Hook::Whole("racacit_broad_4650")),
            ("000047E0", Hook::Whole("racacit_broad_47e0")),
            ("00004960", Hook::Whole("racacit_broad_4960")),
            ("00005FCC", Hook::Whole("racacit_broad_5fcc")),
        ],
    ),
    (
        "job_B68E80",
        "spu_native/racacit_native_rand.h",
        &[
            ("0001A518", Hook::Whole("racacit_rand_1a518")),
            ("0001AA48", Hook::Whole("racacit_rand_1aa48")),
        ],
    ),
    (
        "job_B8A980",
        "spu_native/racacit_native_coll.h",
        &[
            ("00000120", Hook::Whole("racacit_coll_120")),
            ("00000380", Hook::Whole("racacit_coll_380")),
        ],
    ),
    (
        "sub_DCFF80_2BE40",
        "spu_native/racacit_native_box.h",
        &[("0002C400", Hook::Leaves("racacit_native_box"))],
    ),
];

macro_rules! re {
    ($name:ident, $text:expr) => {
        static $name: LazyLock<Regex> = LazyLock::new(|| Regex::new($text).unwrap());
    };
}
re!(
    REGION,
    r"^static void (\w+_spu_region_\w+)\(spu_context\* SPU_RESTRICT ctx, uint32_t entry\) \{$"
);
re!(
    FUNCTION,
    r"^(?:static )?void (\w+_spu_(?:func|region)_\w+)\("
);
re!(CASE, r"^\s*case 0x([0-9A-F]+)u: goto (loc_[0-9A-F]{8});$");
re!(LABEL, r"^(loc_[0-9A-F]{8}):$");
re!(GOTO, r"\bgoto (loc_[0-9A-F]{8});");
re!(
    SHUFB,
    r"\bspu_shufb\((ctx->gpr\[\d+\]|_r\d+), (ctx->gpr\[\d+\]|_r\d+), "
);
re!(CALL, r"^    (\w+_spu_region_\w+)\(ctx, 0x([0-9A-F]+)u\);$");
re!(COMMENT, r"/\*.*?\*/");
re!(BRACES, r"\{[^{}]*\}");
re!(RETURN, r"\breturn\b");
re!(LOCAL, r"\b_r(\d+) = ctx->gpr\[(\d+)\]");

/// What the passes did to a module.
#[derive(Default, Debug, Clone, Copy, PartialEq, Eq)]
pub struct Stats {
    pub regions: usize,
    pub entries: usize,
    pub lines: usize,
    pub shufbs: usize,
    pub runs: usize,
    pub hooked: usize,
}

/// scripts/spu_fx_skip.txt: `FUNCTION N` a line, the Nth float run (from 0) of that lifted function.
pub fn parse_skips(text: &str) -> Result<BTreeMap<String, BTreeSet<usize>>> {
    let mut out: BTreeMap<String, BTreeSet<usize>> = BTreeMap::new();
    for line in text.lines() {
        let line = line.split('#').next().unwrap_or("").trim();
        if line.is_empty() {
            continue;
        }
        let bad = || format!("spu_fx_skip.txt: cannot read \"{line}\"");
        let (name, n) = line.split_once(' ').ok_or_else(bad)?;
        out.entry(name.into())
            .or_default()
            .insert(n.trim().parse().map_err(|_| bad())?);
    }
    Ok(out)
}

fn label_address(label: &str) -> u32 {
    u32::from_str_radix(&label[4..], 16).unwrap()
}

fn label(line: &str) -> Option<&str> {
    LABEL
        .captures(line.trim())
        .map(|c| c.get(1).unwrap().as_str())
}

/// Control never falls through to the next line: its last top-level statement is a goto or a return. A line
/// wholly in braces is looked at inside them; the braced body of an `if` counts as a statement that may not
/// run. Taking a line as falling through when it does not only adds an edge to the graph, which can only make
/// it look less reducible: the safe way to be wrong.
fn ends_flow(line: &str) -> bool {
    let text = COMMENT.replace_all(line, "");
    let mut s = text.trim();
    while s.starts_with('{') && s.ends_with('}') {
        let mut depth = 0i32;
        let whole = s.char_indices().all(|(i, c)| {
            depth += (c == '{') as i32 - (c == '}') as i32;
            depth != 0 || i + 1 == s.len()
        });
        if !whole {
            break;
        }
        s = s[1..s.len() - 1].trim();
    }
    let mut s = s.to_string();
    loop {
        let next = BRACES.replace_all(&s, ";").into_owned();
        if next == s {
            break;
        }
        s = next;
    }
    let Some(last) = s.split(';').map(str::trim).rfind(|x| !x.is_empty()) else {
        return false;
    };
    !last.starts_with("if")
        && !last.starts_with("else")
        && (last.starts_with("goto loc_") || last.starts_with("SPU_RET") || RETURN.is_match(last))
}

/// A region body's basic blocks: each block's successors, and the block each label starts.
struct Graph {
    succ: Vec<BTreeSet<usize>>,
    block: HashMap<String, usize>,
}

fn graph(body: &[&str]) -> Graph {
    let n = body.len();
    let mut leaders = BTreeSet::from([0]);
    let mut lines = HashMap::new();
    let flows: Vec<bool> = body.iter().map(|l| !ends_flow(l)).collect();
    for (i, l) in body.iter().enumerate() {
        if let Some(name) = label(l) {
            lines.insert(name.to_string(), i);
            leaders.insert(i);
        }
        if (GOTO.is_match(l) || !flows[i]) && i + 1 < n {
            leaders.insert(i + 1);
        }
    }
    let starts: Vec<usize> = leaders.into_iter().collect();
    let block_of = |line: usize| starts.partition_point(|&s| s <= line) - 1;
    let mut succ = vec![BTreeSet::new(); starts.len()];
    for (b, &start) in starts.iter().enumerate() {
        let end = starts.get(b + 1).copied().unwrap_or(n);
        for l in &body[start..end] {
            for g in GOTO.captures_iter(l) {
                if let Some(&i) = lines.get(&g[1]) {
                    succ[b].insert(block_of(i));
                }
            }
        }
        if end < n && flows[end - 1] {
            succ[b].insert(block_of(end));
        }
    }
    let block = lines.into_iter().map(|(k, i)| (k, block_of(i))).collect();
    Graph { succ, block }
}

/// Every retreating edge of a depth-first walk from a virtual root over `entries` goes to a block that
/// dominates its source.
fn reducible(succ: &[BTreeSet<usize>], entries: &[usize]) -> bool {
    let root = succ.len();
    let mut adj: Vec<Vec<usize>> = succ.iter().map(|s| s.iter().copied().collect()).collect();
    adj.push(
        entries
            .iter()
            .copied()
            .collect::<BTreeSet<_>>()
            .into_iter()
            .collect(),
    );
    let (mut seen, mut on_stack) = (vec![false; root + 1], vec![false; root + 1]);
    let (mut post, mut retreating) = (Vec::new(), Vec::new());
    let mut stack = vec![(root, 0)];
    (seen[root], on_stack[root]) = (true, true);
    while let Some((v, k)) = stack.last_mut() {
        if let Some(&w) = adj[*v].get(*k) {
            *k += 1;
            if !seen[w] {
                (seen[w], on_stack[w]) = (true, true);
                stack.push((w, 0));
            } else if on_stack[w] {
                retreating.push((*v, w));
            }
        } else {
            on_stack[*v] = false;
            post.push(*v);
            stack.pop();
        }
    }
    post.reverse();
    const NONE: usize = usize::MAX;
    let mut order = vec![NONE; root + 1];
    for (i, &v) in post.iter().enumerate() {
        order[v] = i;
    }
    let mut preds = vec![Vec::new(); root + 1];
    for &v in &post {
        for &w in &adj[v] {
            preds[w].push(v);
        }
    }
    let mut idom = vec![NONE; root + 1];
    idom[root] = root;
    loop {
        let mut changed = false;
        for &v in &post[1..] {
            let mut d = NONE;
            for &p in preds[v].iter().filter(|&&p| idom[p] != NONE) {
                if d == NONE {
                    d = p;
                    continue;
                }
                let mut a = p;
                while a != d {
                    while order[a] > order[d] {
                        a = idom[a];
                    }
                    while order[d] > order[a] {
                        d = idom[d];
                    }
                }
            }
            if idom[v] != d {
                idom[v] = d;
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }
    retreating.iter().all(|&(source, head)| {
        let mut b = source;
        while b != head {
            if b == root {
                return false;
            }
            b = idom[b];
        }
        true
    })
}

/// The entries of a region that go to its copy, and the loop heads it can take as entries of its own (the
/// copy goes on in the region at the next of them it reaches).
fn split(body: &[&str], cases: &[(u32, String)]) -> (BTreeSet<u32>, Vec<String>) {
    let g = graph(body);
    let at = |name: &str| g.block.get(name).copied();
    let mut all = vec![0];
    all.extend(cases.iter().filter_map(|(_, l)| at(l)));
    // nothing to gain, or loops that are tangled without the entries as well
    if reducible(&g.succ, &all) || !reducible(&g.succ, &[0]) {
        return Default::default();
    }
    let (mut keep, mut cold) = (vec![0], BTreeSet::new());
    for (address, name) in cases {
        let Some(b) = at(name) else { continue };
        keep.push(b);
        if !reducible(&g.succ, &keep) {
            keep.pop();
            cold.insert(*address);
        }
    }
    let have: HashSet<&str> = cases.iter().map(|(_, l)| l.as_str()).collect();
    let lines: HashMap<&str, usize> = body
        .iter()
        .enumerate()
        .filter_map(|(i, l)| Some((label(l)?, i)))
        .collect();
    let mut heads = BTreeSet::new();
    for (i, l) in body.iter().enumerate() {
        for c in GOTO.captures_iter(l) {
            let name = c.get(1).unwrap().as_str();
            if let Some(&target) = lines.get(name).filter(|&&t| t <= i)
                && !have.contains(name)
            {
                heads.insert((target, name));
            }
        }
    }
    let mut extra = Vec::new();
    for (_, name) in heads {
        keep.push(g.block[name]);
        if reducible(&g.succ, &keep) {
            extra.push(name.to_string());
        } else {
            keep.pop();
        }
    }
    (cold, extra)
}

/// A region to split, by the lines of the module: its body, the switch in it, and what `split` said.
struct Plan {
    body: std::ops::Range<usize>,
    switch: usize,
    switch_end: usize,
    cold: BTreeSet<u32>,
    extra: Vec<String>,
}

fn case(line: &str) -> Option<(u32, String)> {
    let c = CASE.captures(line)?;
    Some((u32::from_str_radix(&c[1], 16).ok()?, c[2].to_string()))
}

fn plans(lines: &[&str]) -> Result<BTreeMap<String, Plan>> {
    let mut out = BTreeMap::new();
    let mut i = 0;
    while i < lines.len() {
        let Some(m) = REGION.captures(lines[i]) else {
            i += 1;
            continue;
        };
        let name = m[1].to_string();
        let find = |from: usize, what: &str| {
            (from..lines.len())
                .find(|&k| lines[k] == what)
                .ok_or_else(|| format!("{name}: no \"{what}\" after line {from}"))
        };
        let end = find(i + 1, "}")?;
        if let Some(switch) = (i + 1..end).find(|&k| lines[k].trim().starts_with("switch (entry)"))
        {
            let switch_end = find(switch, "    }")?;
            let cases: Vec<_> = lines[switch..switch_end]
                .iter()
                .filter_map(|l| case(l))
                .collect();
            let (cold, extra) = split(&lines[switch_end + 1..end], &cases);
            if !cold.is_empty() {
                let body = i + 1..end;
                out.insert(
                    name,
                    Plan {
                        body,
                        switch,
                        switch_end,
                        cold,
                        extra,
                    },
                );
            }
        }
        i = end + 1;
    }
    Ok(out)
}

/// `REGION_cold`: the whole region as it was, which leaves for the region at the first label that takes.
fn cold_copy(name: &str, p: &Plan, lines: &[&str], out: &mut Vec<String>) {
    let prologue = &lines[p.body.start..p.switch];
    let switch = &lines[p.switch..=p.switch_end];
    let start = u32::from_str_radix(name.rsplit('_').next().unwrap(), 16).unwrap();
    let mut kept: HashSet<u32> = switch.iter().filter_map(|l| case(l)).map(|c| c.0).collect();
    kept.extend(p.extra.iter().map(|l| label_address(l)));
    kept.insert(start);
    kept.retain(|a| !p.cold.contains(a));
    let flush: String = LOCAL
        .captures_iter(&prologue.join(" "))
        .filter(|c| c[1] == c[2])
        .map(|c| format!("ctx->gpr[{0}] = _r{0}; ", &c[1]))
        .collect();
    let go = |a: u32| format!("{{ {flush}{name}(ctx, 0x{a:X}u); return; }}");
    out.push(
        "/* spu-passes: the entries inside its loops (an interrupt resumed at an inner loop's back edge, a job"
            .into(),
    );
    out.push(
        " * call returning into a loop, a computed branch): runs until a label the region takes, then goes on there */"
            .into(),
    );
    out.push(format!(
        "__attribute__((noinline)) static void {name}_cold(spu_context* SPU_RESTRICT ctx, uint32_t entry) {{"
    ));
    out.extend(prologue.iter().chain(switch).map(|l| l.to_string()));
    for l in &lines[p.switch_end + 1..p.body.end] {
        if let Some(a) = label(l).map(label_address)
            && a != start
            && kept.contains(&a)
        {
            out.push(format!("        {}", go(a))); // falling through into it
        }
        let line = GOTO.replace_all(l, |g: &regex::Captures| {
            let a = label_address(&g[1]);
            if kept.contains(&a) {
                go(a)
            } else {
                g[0].to_string()
            }
        });
        out.push(line.into_owned());
    }
    out.push("}".into());
}

/// The float runs of `skips` get `&& !SPU_FX_SKIP_HOT` on both of their guards.
fn skip_runs(
    lines: &mut [String],
    skips: &BTreeMap<String, BTreeSet<usize>>,
) -> Result<BTreeSet<(String, usize)>> {
    const GUARD: &str = "#if SPU_FX_BLOCKS";
    let mut done = BTreeSet::new();
    let (mut name, mut n) = (String::new(), 0);
    for i in 0..lines.len() {
        if let Some(c) = FUNCTION.captures(&lines[i]) {
            (name, n) = (c[1].to_string(), 0);
        }
        if i == 0 || !lines[i].contains("spu_fx_init()") {
            continue;
        }
        let this = n;
        n += 1;
        if !skips.get(&name).is_some_and(|s| s.contains(&this)) {
            continue;
        }
        let is_guard = |l: &String| l.trim() == GUARD;
        let close = (i + 1..lines.len())
            .find(|&k| is_guard(&lines[k]))
            .filter(|&k| is_guard(&lines[i - 1]) && lines[k + 1].trim() == "} }")
            .ok_or_else(|| format!("{name}: float run {this} is not shaped as expected"))?;
        for k in [i - 1, close] {
            lines[k] = lines[k].replace(GUARD, "#if SPU_FX_BLOCKS && !SPU_FX_SKIP_HOT");
        }
        done.insert((name.clone(), this));
    }
    Ok(done)
}

/// The module's text with its hand-written loops hooked in, or None if it has none or has them already.
pub fn hook(module: &str, text: &str) -> Result<Option<String>> {
    let Some((_, header, funcs)) = HOOKS.iter().find(|m| m.0 == module) else {
        return Ok(None);
    };
    if text.contains(NATIVE_MARK) {
        return Ok(None);
    }
    let crlf = text.contains("\r\n");
    let text = text.replace("\r\n", "\n");
    let mut lines: Vec<String> = text.split('\n').map(String::from).collect();
    let at = |lines: &[String], want: &str| -> Result<usize> {
        let mut found = (0..lines.len()).filter(|&i| lines[i] == want);
        match (found.next(), found.next()) {
            (Some(i), None) => Ok(i),
            _ => Err(format!("not one line \"{want}\"")),
        }
    };
    let i = at(&lines, "#include \"spu_helpers.h\"")?;
    lines.insert(i + 1, format!("#include \"{header}\""));
    for (address, how) in *funcs {
        let name = format!("{module}_spu_func_{address}");
        let head = format!("void {name}(spu_context* SPU_RESTRICT ctx) {{");
        let i = at(&lines, &head)?;
        match how {
            Hook::First(f) => lines.insert(i + 1, format!("    {f}(ctx);")),
            Hook::Whole(f) => lines.insert(i + 1, format!("    if ({f}(ctx)) SPU_RET(ctx);")),
            Hook::Leaves(f) => lines.insert(i + 1, format!("    if ({f}(ctx)) return;")),
            Hook::Around(f) => {
                let end = (i..lines.len())
                    .find(|&k| lines[k] == "}")
                    .ok_or_else(|| format!("{name} has no end"))?;
                if lines[i + 1..end]
                    .iter()
                    .any(|l| l.contains(&format!("{name}(")))
                {
                    return Err(format!("{name} calls itself"));
                }
                let lift = format!("{module}_spu_lift_{address}");
                lines[i] = format!("static {}", head.replace(&name, &lift));
                lines.splice(
                    end + 1..end + 1,
                    [
                        head,
                        format!("    {f}(ctx, {lift});"),
                        format!("    {lift}(ctx);"),
                        "}".to_string(),
                    ],
                );
            }
        }
    }
    lines.insert(0, NATIVE_MARK.into());
    Ok(Some(lines.join(if crlf { "\r\n" } else { "\n" })))
}

/// The module's text after the passes, or None if it has been through them.
pub fn apply(
    text: &str,
    skips: &BTreeMap<String, BTreeSet<usize>>,
) -> Result<Option<(String, Stats)>> {
    if text.contains(MARK) {
        return Ok(None);
    }
    let crlf = text.contains("\r\n");
    let text = text.replace("\r\n", "\n");
    let mut owned: Vec<String> = text.split('\n').map(String::from).collect();
    let mut stats = Stats {
        runs: skip_runs(&mut owned, skips)?.len(),
        ..Default::default()
    };
    for l in &mut owned {
        let mut n = 0;
        let new = SHUFB.replace_all(l, |c: &regex::Captures| {
            if c[1] != c[2] {
                return c[0].to_string();
            }
            n += 1;
            format!("spu_shufb_aa({}, ", &c[1])
        });
        if n > 0 {
            *l = new.into_owned();
            stats.shufbs += n;
        }
    }
    let lines: Vec<&str> = owned.iter().map(String::as_str).collect();
    let plans = plans(&lines)?;
    let by_line: HashMap<usize, &String> =
        plans.iter().map(|(n, p)| (p.body.start - 1, n)).collect();
    let mut out = vec![MARK.to_string()];
    let mut i = 0;
    while i < lines.len() {
        if let Some(&name) = by_line.get(&i) {
            let p = &plans[name];
            out.push(lines[i].into());
            for (k, l) in lines[p.body.clone()].iter().enumerate() {
                let k = k + p.body.start;
                let in_switch = k > p.switch && k < p.switch_end;
                if in_switch && case(l).is_some_and(|c| p.cold.contains(&c.0)) {
                    continue;
                }
                if in_switch && l.trim() == "default: break;" {
                    out.extend(p.extra.iter().map(|e| {
                        format!(
                            "    case 0x{:X}u: goto {e};   /* a loop head (spu-passes) */",
                            label_address(e)
                        )
                    }));
                }
                out.push(l.to_string());
            }
            out.push("}".into());
            cold_copy(name, p, &lines, &mut out);
            stats.regions += 1;
            stats.entries += p.cold.len();
            stats.lines += p.body.len();
            i = p.body.end + 1;
            continue;
        }
        let cold_call = CALL.captures(lines[i]).filter(|c| {
            plans
                .get(&c[1])
                .is_some_and(|p| u32::from_str_radix(&c[2], 16).is_ok_and(|a| p.cold.contains(&a)))
        });
        out.push(match cold_call {
            Some(c) => format!("    {}_cold(ctx, 0x{}u);", &c[1], &c[2]),
            None => lines[i].into(),
        });
        i += 1;
    }
    let text = out.join(if crlf { "\r\n" } else { "\n" });
    Ok(Some((text, stats)))
}

#[cfg(test)]
mod tests {
    use super::*;

    const REGION_TEXT: &str = "\
static void m_spu_region_00000100(spu_context* SPU_RESTRICT ctx, uint32_t entry) {
    u128 _r3 = ctx->gpr[3];
    switch (entry) {
    case 0x110u: goto loc_00000110;
    case 0x120u: goto loc_00000120;
    default: break;
    }
loc_00000100:
        _r3 = spu_shufb(_r3, _r3, ctx->gpr[4]);
loc_00000110:
        _r3 = spu_shufb(_r3, ctx->gpr[5], ctx->gpr[4]);
loc_00000120:
        if (_r3._u32[0]) goto loc_00000110;
        ctx->gpr[3] = _r3; return;
}

void m_spu_func_00000110(spu_context* SPU_RESTRICT ctx) {
    m_spu_region_00000100(ctx, 0x110u);
}

void m_spu_func_00000120(spu_context* SPU_RESTRICT ctx) {
    m_spu_region_00000100(ctx, 0x120u);
}
";

    #[test]
    fn splits_a_loop_with_a_side_entry() {
        let (s, st) = apply(REGION_TEXT, &BTreeMap::new()).unwrap().unwrap();
        assert_eq!((st.regions, st.entries, st.shufbs), (1, 1, 1));
        let (region, rest) = s.split_once("/* spu-passes: the entries").unwrap();
        assert!(region.contains("case 0x110u") && !region.contains("case 0x120u"));
        assert!(region.contains("spu_shufb_aa(_r3, ctx->gpr[4])"));
        assert!(region.contains("spu_shufb(_r3, ctx->gpr[5], ctx->gpr[4])"));
        // the copy keeps both entries, and leaves for the region at the loop's head with its locals stored
        let leave = "{ ctx->gpr[3] = _r3; m_spu_region_00000100(ctx, 0x110u); return; }";
        assert!(
            rest.contains("case 0x120u") && rest.contains(&format!("if (_r3._u32[0]) {leave}"))
        );
        assert!(rest.contains(&format!("        {leave}\nloc_00000110:")));
        assert!(rest.contains("    m_spu_region_00000100(ctx, 0x110u);\n}"));
        assert!(rest.contains("    m_spu_region_00000100_cold(ctx, 0x120u);\n}"));
        assert!(apply(&s, &BTreeMap::new()).unwrap().is_none());
    }

    #[test]
    fn leaves_a_reducible_region_alone() {
        let s = REGION_TEXT.replace("    case 0x120u: goto loc_00000120;\n", "");
        let (out, st) = apply(&s, &BTreeMap::new()).unwrap().unwrap();
        assert_eq!(st.regions, 0);
        assert_eq!(
            out,
            format!(
                "{MARK}\n{}",
                s.replace("spu_shufb(_r3, _r3, ", "spu_shufb_aa(_r3, ")
            )
        );
    }

    #[test]
    fn line_ends() {
        for (line, ends) in [
            ("        return;", true),
            ("        if (x) goto loc_00000100;", false),
            (
                "        { if (irq) { a(); return; } goto loc_00000100; }",
                true,
            ),
            ("        if (x) { a(); return; }", false),
            ("        SPU_RET(ctx); /* bi $r0 */", true),
            ("        ctx->gpr[3] = spu_il(1);", false),
        ] {
            assert_eq!(ends_flow(line), ends, "{line}");
        }
    }

    #[test]
    fn hooks_the_native_loops_once() {
        let f = |a: &str| {
            format!(
                "void sub_BFD480_04000_spu_func_{a}(spu_context* SPU_RESTRICT ctx) {{\n        x{a}(ctx);\n}}\n"
            )
        };
        let text = format!(
            "#include \"spu_helpers.h\"\n{}{}{}{}",
            f("00004980"),
            f("00004C00"),
            f("00004CC0"),
            f("00005288")
        );
        let out = hook("sub_BFD480_04000", &text).unwrap().unwrap();
        assert!(out.starts_with(NATIVE_MARK));
        assert!(out.contains("spu_func_00004C00(spu_context* SPU_RESTRICT ctx) {\n    racacit_mix_4c00(ctx);\n        x00004C00(ctx);"));
        assert!(out.contains("static void sub_BFD480_04000_spu_lift_00004980("));
        assert!(out.contains("{\n    racacit_mix_4980(ctx, sub_BFD480_04000_spu_lift_00004980);\n    sub_BFD480_04000_spu_lift_00004980(ctx);\n}"));
        assert_eq!(hook("sub_BFD480_04000", &out).unwrap(), None);
        assert_eq!(hook("job_other", &text).unwrap(), None);
        assert!(hook("sub_BFD480_04000", "#include \"spu_helpers.h\"\n").is_err());
    }

    #[test]
    fn skips_the_named_float_run() {
        let run = "    #if SPU_FX_BLOCKS\n    { spu_fx_acc _fx = spu_fx_init();\n    #endif\n    #if SPU_FX_BLOCKS\n    } }\n    #endif\n";
        let text =
            format!("void m_spu_func_00000100(spu_context* SPU_RESTRICT ctx) {{\n{run}{run}}}\n");
        let skips = parse_skips("# comment\nm_spu_func_00000100 1\n").unwrap();
        let (out, st) = apply(&text, &skips).unwrap().unwrap();
        assert_eq!(st.runs, 1);
        let guards: Vec<_> = out.lines().filter(|l| l.contains("#if")).collect();
        assert!(!guards[0].contains("SKIP") && !guards[1].contains("SKIP"));
        assert!(guards[2].contains("SKIP") && guards[3].contains("SKIP"));
        assert!(parse_skips("name").is_err());
    }
}
