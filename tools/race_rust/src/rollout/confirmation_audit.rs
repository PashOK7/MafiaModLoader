use super::*;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
pub(crate) type ReleaseOutcome = (Option<f64>, usize, bool);
pub(crate) type RankedPolicy = (usize, Vec<f64>);

#[derive(Deserialize)]
struct Request {
    geometry: Geometry,
    finish_index: usize,
    gates: Vec<crate::route_bound::Gate>,
    max_ticks: usize,
    shift_model: crate::fleet::ShiftModel,
    wheel_streams: Vec<[u32; WHEELS]>,
    #[serde(default)]
    additional_releases: Vec<RouteRelease>,
}

#[derive(Deserialize)]
struct Geometry {
    wheels: [[f32; 2]; WHEELS],
}

#[derive(Deserialize)]
struct Profile {
    plan: Vec<RouteEdit>,
    launch: Option<Launch>,
}

fn legal(row: &ReleaseOutcome, gates: usize) -> bool {
    row.0.is_some_and(|time| time.is_finite() && time > 0.) && row.1 == gates && !row.2
}

pub(crate) fn compare_rank(a: &RankedPolicy, b: &RankedPolicy) -> std::cmp::Ordering {
    aggressive::compare_flying_times(&a.1, &b.1).then(a.0.cmp(&b.0))
}

pub(crate) fn rank(rows: impl IntoIterator<Item = (usize, Vec<ReleaseOutcome>)>, gates: usize) -> Vec<RankedPolicy> {
    let mut ranked: Vec<_> = rows.into_iter().filter_map(|(id, rows)| {
        rows.iter().map(|row| row.0.filter(|_| legal(row, gates))).collect::<Option<Vec<_>>>()
            .map(|times| (id, times))
    }).collect();
    ranked.sort_by(compare_rank);
    ranked
}

fn classification_matches(a: &[ReleaseOutcome], b: &[ReleaseOutcome], gates: usize) -> bool {
    a.len() == b.len() && a.iter().zip(b).all(|(a, b)| (a.1, a.2, legal(a, gates)) == (b.1, b.2, legal(b, gates)))
}

pub(crate) struct Confirmation {
    scene: Scene,
    track: Track,
    route: WholeRoute,
    profiles: Vec<Profile>,
    releases: Vec<RouteRelease>,
}

impl Confirmation {
    pub(crate) fn open(scene: &[u8], request: &[u8], field: &Value) -> Result<Self> {
        let mut scene: Scene = serde_json::from_slice(scene)?;
        scene.validate()?;
        scene.road_index = Some(RoadIndex::new(&scene.triangles).ok_or("invalid confirmation road index")?);
        let Request { geometry, finish_index, gates, max_ticks, shift_model, wheel_streams, additional_releases } =
            serde_json::from_slice(request)?;
        let track = Track {
            road: serde_json::from_value(field["shared_road"].clone())?,
            edges: serde_json::from_value(field["shared_edges"].clone())?,
            wheels: geometry.wheels,
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(finish_index),
        };
        if track.edges.len() != track.road.len() || finish_index >= track.road.len() {
            return Err("invalid exact confirmation track dimensions".into());
        }
        let mut releases: Vec<_> = wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(additional_releases).collect();
        if field["first_release"].as_bool() == Some(true) { releases.truncate(1); }
        if releases.is_empty() || releases.iter().any(|release| release.driver.is_some()) {
            return Err("confirmation profile expects release states without controller checkpoints".into());
        }
        let profiles = serde_json::from_value(field["entrants"].clone())?;
        let route = WholeRoute { gates, split_limit: None, measure_wheel_clearance: false, max_ticks, shift_model,
            plans: Vec::new(), launches: Vec::new(), trace_policy: None, initial_pedal: 0., steering_transition: 0.75,
            tick_brake: None };
        Ok(Self { scene, track, route, profiles, releases })
    }

    pub(crate) fn evaluate(&self, id: usize) -> Result<Vec<ReleaseOutcome>> {
        (0..self.releases.len()).map(|release| self.evaluate_release(id, release)).collect()
    }

    pub(crate) fn evaluate_release(&self, id: usize, release: usize) -> Result<ReleaseOutcome> {
        let profile = self.profiles.get(id).ok_or("unknown confirmation candidate")?;
        let release = self.releases.get(release).ok_or("unknown confirmation release")?;
        let rows = self.scene.evaluate_policy_replay(&self.route, std::slice::from_ref(&profile.plan), &[profile.launch],
            None, Some(release), None, Some(&self.track), PolicyReplay::Full)?;
        let result = &rows[0];
        Ok((result.time_s, result.gates_crossed, result.first_off_asphalt.is_some()))
    }
}

pub(crate) fn measure(scene: &[u8], request: &[u8], field: &Value, cuda: &[ReleaseOutcome]) -> Result<Value> {
    let confirmation = Confirmation::open(scene, request, field)?;
    let policies = confirmation.profiles.len();
    let releases = confirmation.releases.len();
    let gates = confirmation.route.gates.len();
    if cuda.len() != policies * releases { return Err("mismatched confirmation field size".into()); }
    let confirm = |id| confirmation.evaluate(id);
    let gpu_rows: Vec<_> = cuda.chunks_exact(releases).collect();
    let gpu_rank = rank(gpu_rows.iter().enumerate().map(|(id, &rows)| (id, rows.to_vec())), gates);
    let eligible: BTreeSet<_> = gpu_rank.iter().map(|row| row.0).collect();
    let mut strata = BTreeMap::<_, Vec<usize>>::new();
    for (id, rows) in gpu_rows.iter().enumerate().filter(|(id, _)| !eligible.contains(id)) {
        let finished = rows.iter().filter(|row| legal(row, gates)).count();
        let earliest_gate = rows.iter().filter(|row| !legal(row, gates)).map(|row| row.1).min().unwrap();
        let off_road = rows.iter().filter(|row| row.2).count();
        strata.entry((finished, earliest_gate, off_road)).or_default().push(id);
    }

    let started = Instant::now();
    let mut deferred = BTreeMap::new();
    for &(id, _) in gpu_rank.iter().take(8) { deferred.insert(id, confirm(id)?); }
    let mut audit = Vec::new();
    for (group, ids) in strata {
        // Use the middle member of each ordered group as a reproducible witness.
        let sample = ids[ids.len() / 2];
        let cpu = confirm(sample)?;
        let expand = !classification_matches(&cpu, gpu_rows[sample], gates);
        deferred.insert(sample, cpu);
        if expand {
            for &id in ids.iter().filter(|&&id| id != sample) { deferred.insert(id, confirm(id)?); }
        }
        audit.push(json!({"group": group, "candidates": ids.len(), "sample": sample, "expanded": expand}));
    }
    let deferred_s = started.elapsed().as_secs_f64();

    let started = Instant::now();
    let eager: Vec<_> = gpu_rank.iter().map(|&(id, _)| Ok((id, confirm(id)?))).collect::<Result<_>>()?;
    let eager_s = started.elapsed().as_secs_f64();
    let started = Instant::now();
    let oracle: Vec<_> = (0..policies).map(confirm).collect::<Result<_>>()?;
    let oracle_s = started.elapsed().as_secs_f64();
    if deferred.iter().chain(eager.iter().map(|(id, rows)| (id, rows))).any(|(&id, rows)| *rows != oracle[id]) {
        return Err("repeated Rust confirmation changed a fixed rollout".into());
    }
    let cpu_rank = rank(oracle.iter().cloned().enumerate(), gates);
    let eager_count = eager.len();
    let eager_rank = rank(eager, gates);
    let deferred_rank = rank(deferred.iter().map(|(&id, rows)| (id, rows.clone())), gates);
    let disagree: Vec<_> = oracle.iter().zip(&gpu_rows).enumerate()
        .filter_map(|(id, (cpu, gpu))| (!classification_matches(cpu, gpu, gates)).then_some(id)).collect();
    let max_error = oracle.iter().flatten().zip(cuda).filter_map(|(cpu, gpu)|
        cpu.0.zip(gpu.0).map(|(cpu, gpu)| (cpu - gpu).abs())).fold(0., f64::max);
    let oracle_winner = cpu_rank.first();
    let missed: Vec<_> = cpu_rank.iter().map(|row| row.0).filter(|id| !eligible.contains(id)).collect();
    Ok(json!({"gates": gates, "releases": releases, "cuda_eligible": eligible.len(), "cuda_winner": gpu_rank.first(),
        "rust_eligible": cpu_rank.len(), "oracle_winner": oracle_winner, "cuda_rejected_rust_finishes": missed,
        "classification_disagreement_ids": disagree, "max_joint_finish_error_s": max_error,
        "all_candidates": {"candidates": policies, "cpu_s": oracle_s},
        "eager": {"candidates": eager_count, "cpu_s": eager_s, "winner": eager_rank.first()},
        "deferred": {"candidates": deferred.len(), "cpu_s": deferred_s, "winner": deferred_rank.first(),
            "oracle_winner_retained": oracle_winner.map(|winner| deferred_rank.first() == Some(winner)), "rejected_audit": audit}}))
}
