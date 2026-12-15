use super::*;
use crate::rollout::confirmation_audit;
use serde_json::Value;
use std::path::Path;

const REPEATS: usize = 3;
const WARP: usize = 32;

fn kernel_resources(kernel: Handle) -> Result<Value> {
    let (mut registers, mut local_bytes, mut blocks) = (0, 0, 0);
    // Driver attributes CU_FUNC_ATTRIBUTE_NUM_REGS and LOCAL_SIZE_BYTES.
    unsafe {
        check(cuFuncGetAttribute(&mut registers, 4, kernel), "read rollout registers")?;
        check(cuFuncGetAttribute(&mut local_bytes, 3, kernel), "read rollout local memory")?;
        check(cuOccupancyMaxActiveBlocksPerMultiprocessor(&mut blocks, kernel, WARP as i32, 0),
              "query rollout occupancy")?;
    }
    Ok(json!({"registers_per_thread": registers, "local_bytes_per_thread": local_bytes,
              "max_warp_blocks_per_sm": blocks}))
}

fn warp_steps(ticks: &[u32]) -> u64 {
    ticks.chunks(WARP).map(|warp| u64::from(*warp.iter().max().unwrap())).sum()
}

pub(super) fn packet(field: &Value, ids: &[usize], include_anchor: bool) -> Result<Vec<u8>> {
    let mut entrants = Vec::with_capacity(ids.len() + usize::from(include_anchor));
    if include_anchor { entrants.push(&field["incumbent"]); }
    entrants.extend(ids.iter().map(|&id| &field["entrants"][id]));
    Ok(serde_json::to_vec(&json!({"entrants": entrants, "first_release": field["first_release"],
        "shared_road": field["shared_road"], "shared_edges": field["shared_edges"]}))?)
}

fn timed_screen(gpu: &mut ColdGpu, data: &[u8], anchor: Option<&[u8]>) -> Result<(f64, ScreenTiming)> {
    let start = Instant::now();
    let (_, timing) = match anchor {
        Some(anchor) => gpu.screen_branches(data, anchor)?,
        None => gpu.screen(data)?,
    };
    Ok((start.elapsed().as_secs_f64(), timing))
}

pub(super) fn run(scene: &[u8], request: &[u8], encoded: &[u8], image: &Path) -> Result<()> {
    let field: Value = serde_json::from_slice(encoded)?;
    let entrants = field["entrants"].as_array().ok_or("rollout profile needs entrants")?;
    if entrants.is_empty() || !field["shared_road"].is_array() || !field["shared_edges"].is_array() {
        return Err("rollout profile requires a nonempty field with shared road and edges".into());
    }
    let first_release = field["first_release"].as_bool().ok_or("rollout profile needs first_release")?;
    let mut gpu = ColdGpu::open_bytes(scene, request, image, first_release)?;
    let releases = gpu.batch.releases.len;
    let mut full_resources = kernel_resources(gpu.kernel)?;
    full_resources["block_threads"] = json!(WARP);
    let anchor = if field["incumbent"].is_null() {
        None
    } else {
        gpu.enable_standing_checkpoints()?;
        Some(serde_json::to_vec(&field["incumbent"])?)
    };
    let branch_resources = gpu.branch_kernels.filter(|_| anchor.is_some())
        .map(|(_, branch)| kernel_resources(branch)).transpose()?;
    let ids: Vec<_> = (0..entrants.len()).collect();
    let control = field["expect_full_replay"].as_array().into_iter().flatten()
        .map(|id| id.as_u64().and_then(|id| usize::try_from(id).ok()).filter(|&id| id < ids.len())
             .ok_or("invalid rollout fallback control"))
        .collect::<std::result::Result<std::collections::BTreeSet<_>, _>>()?;
    let mut rows = Vec::new();
    let mut full_field = Vec::new();
    let mut capture = None;
    let mut widths = [8, 32, 96, ids.len()].map(|n| n.min(ids.len())).to_vec();
    widths.dedup();
    for width in widths {
        let full = packet(&field, &ids[..width], false)?;
        timed_screen(&mut gpu, &full, None)?;
        let expected = gpu.outcomes.clone();
        let full_ticks: Vec<_> = expected.iter().map(|row| row.tick).collect();
        let branched = anchor.as_ref().map(|_| packet(&field, &ids[..width], true)).transpose()?;
        let mut suffix = None;
        if let (Some(branches), Some(key)) = (&branched, &anchor) {
            let (wall, timing) = timed_screen(&mut gpu, branches, Some(key))?;
            if timing.prefix_captures > 0 {
                capture = Some(json!({"wall_s": wall, "timing": timing}));
            }
            if gpu.outcomes != expected { return Err("checkpoint warmup changed a rollout outcome".into()); }
            suffix = Some(gpu.branches.iter().map(|row| row.outcome.tick - row.skipped_ticks).collect::<Vec<_>>());
        }
        let mut samples = Vec::new();
        for sample in 0..REPEATS {
            let mut measure = |checkpointed: bool| -> Result<Value> {
                let bytes = if checkpointed { branched.as_ref().unwrap() } else { &full };
                let key = if checkpointed { anchor.as_deref() } else { None };
                let (wall, timing) = timed_screen(&mut gpu, bytes, key)?;
                if gpu.outcomes != expected || timing.prefix_captures != 0 {
                    return Err("matched rollout sample changed outcomes or rebuilt the cache".into());
                }
                Ok(json!({"wall_s": wall, "timing": timing}))
            };
            let (full, branch) = if branched.is_none() {
                (measure(false)?, None)
            } else if sample % 2 == 0 {
                (measure(false)?, Some(measure(true)?))
            } else {
                let branch = measure(true)?;
                (measure(false)?, Some(branch))
            };
            samples.push(json!({"full": full, "cached": branch}));
        }
        rows.push(json!({"candidates": width, "cases": expected.len(), "samples": samples,
            "full_ticks": full_ticks.iter().map(|&n| u64::from(n)).sum::<u64>(), "full_warp_steps": warp_steps(&full_ticks),
            "suffix_ticks": suffix.as_ref().map(|ticks| ticks.iter().map(|&n| u64::from(n)).sum::<u64>()),
            "suffix_warp_steps": suffix.as_deref().map(warp_steps)}));
        if width == ids.len() { full_field = expected; }
    }

    let split = if let Some(key) = anchor.as_deref().filter(|_| !control.is_empty() && control.len() < ids.len()) {
        let (fallback, shared): (Vec<_>, Vec<_>) = ids.iter().copied().partition(|id| control.contains(id));
        let mixed = packet(&field, &ids, true)?;
        let suffix = packet(&field, &shared, true)?;
        let full = packet(&field, &fallback, false)?;
        let mut samples = Vec::new();
        for i in 0..REPEATS {
            let mut compare = |separated: bool| -> Result<Value> {
                if separated {
                    let (branch_wall, branch) = timed_screen(&mut gpu, &suffix, Some(key))?;
                    check_subset(&gpu.outcomes, &full_field, &shared, releases)?;
                    let (full_wall, full) = timed_screen(&mut gpu, &full, None)?;
                    check_subset(&gpu.outcomes, &full_field, &fallback, releases)?;
                    if branch.prefix_captures != 0 { return Err("split dispatch rebuilt an unchanged prefix".into()); }
                    Ok(json!({"wall_s": branch_wall + full_wall, "suffix": branch, "fallback": full}))
                } else {
                    let (wall, timing) = timed_screen(&mut gpu, &mixed, Some(key))?;
                    if gpu.outcomes != full_field || timing.prefix_captures != 0
                        || fallback.iter().any(|id| gpu.branches[id * releases..(id + 1) * releases]
                            .iter().any(|row| row.skipped_ticks != 0))
                    { return Err("mixed fallback dispatch changed a rollout or reused an invalid prefix".into()); }
                    Ok(json!({"wall_s": wall, "timing": timing}))
                }
            };
            let (mixed, split) = if i % 2 == 0 { (compare(false)?, compare(true)?) } else {
                let split = compare(true)?;
                (compare(false)?, split)
            };
            samples.push(json!({"mixed": mixed, "split": split}));
        }
        Some(json!({"fallback_ids": fallback, "samples": samples}))
    } else { None };

    let cuda_scores: Vec<_> = full_field.iter().map(|row| {
        ((row.time_s > 0. && row.time_s.is_finite()).then_some(row.time_s), row.gates as usize, row.off_asphalt != 0)
    }).collect();
    drop(gpu);
    let confirmation = confirmation_audit::measure(scene, request, &field, &cuda_scores)?;
    println!("{}", serde_json::to_string_pretty(&json!({"releases": releases, "batches": rows,
        "full_kernel": full_resources, "branch_kernel": branch_resources, "capture": capture,
        "split_fallback": split, "equal_cuda_outcomes": true, "rust_confirmation": confirmation}))?);
    Ok(())
}

pub(super) fn check_subset(actual: &[Outcome], oracle: &[Outcome], ids: &[usize], releases: usize) -> Result<()> {
    if actual.len() != ids.len() * releases || actual.chunks_exact(releases).zip(ids).any(|(rows, &id)| {
        rows != &oracle[id * releases..(id + 1) * releases]
    }) { return Err("split fallback changed a rollout outcome".into()); }
    Ok(())
}
