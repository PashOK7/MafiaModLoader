use super::*;
use std::cell::RefCell;
use std::path::Path;
use std::time::Duration;

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
use crate::cuda_road::resident::{ColdGpu, ScreenTiming};

type SearchResult<T> = Result<T, Box<dyn std::error::Error>>;

#[derive(Clone, Default, Serialize)]
struct Work {
    cpu_rollouts: usize,
    cpu_skipped_ticks: usize,
    gpu_rollouts: usize,
    gpu_batches: usize,
    gpu_screen_s: f64,
    gpu_cpu_rechecked: usize,
    gpu_cpu_recheck_s: f64,
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    gpu_stages: ScreenTiming,
    cpu_rescreens: usize,
    gpu_max_checked_error_s: f64,
}

struct Search {
    work: Work,
    deadline: Instant,
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    gpu: Option<ColdGpu>,
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    gpu_min_batch: usize,
}

// The standalone solver owns the CUDA context on its calling thread.
// Worker threads only run the existing CPU physics.
thread_local! {
    static SEARCH: RefCell<Option<Search>> = const { RefCell::new(None) };
}

pub(super) fn count_cpu(cases: usize) {
    SEARCH.with_borrow_mut(|search| {
        if let Some(search) = search { search.work.cpu_rollouts += cases; }
    });
}

pub(super) fn count_skipped_cpu_ticks(ticks: usize) {
    SEARCH.with_borrow_mut(|search| {
        if let Some(search) = search { search.work.cpu_skipped_ticks += ticks; }
    });
}

pub(super) fn active() -> bool { SEARCH.with_borrow(|search| search.is_some()) }

const MIN_GPU_BATCH: usize = 1024;
const ERROR_S: f64 = 0.100;

pub(super) fn has_budget_ms(reserve: u64) -> bool {
    SEARCH.with_borrow(|active| active.as_ref().is_none_or(|search| {
        search.deadline.saturating_duration_since(Instant::now()) > Duration::from_millis(reserve)
    }))
}

pub(super) fn remaining_budget() -> Option<Duration> {
    SEARCH.with_borrow(|active| active.as_ref().map(|search| search.deadline.saturating_duration_since(Instant::now())))
}

pub(super) struct Screen {
    pub selected: Vec<usize>,
    times: Vec<Option<f64>>,
}

impl Screen {
    pub(super) fn verify(&self, actual: &[Option<f64>], elapsed: Duration) -> bool {
        let mut error = 0.0_f64;
        let mut bad = false;
        for (&index, &cpu) in self.selected.iter().zip(actual) {
            match (self.times[index], cpu) {
                (Some(gpu), Some(cpu)) => error = error.max((gpu - cpu).abs()),
                (Some(_), None) | (None, Some(_)) => bad = true,
                (None, None) => {}
            }
        }
        bad |= error > ERROR_S;
        SEARCH.with_borrow_mut(|search| {
            if let Some(search) = search {
                search.work.gpu_cpu_rechecked += actual.len();
                search.work.gpu_cpu_recheck_s += elapsed.as_secs_f64();
                search.work.gpu_max_checked_error_s = search.work.gpu_max_checked_error_s.max(error);
                search.work.cpu_rescreens += usize::from(bad);
            }
        });
        !bad
    }
}

pub(super) fn screen(
    track: &Track, plans: &[Vec<RouteEdit>], launch: Option<Launch>, classes: &[usize], limit: usize,
    faster_than: Option<f64>, incumbent: &[RouteEdit],
) -> Result<Option<Screen>, &'static str> {
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    if gpu_accepts(plans.len()) {
        return SEARCH.with_borrow_mut(|search| {
            let Some(search) = search else { return Ok(None); };
            let Some(gpu) = &mut search.gpu else { return Ok(None); };
            let started = Instant::now();
            let anchor = gpu.has_branches().then(|| serde_json::json!({"launch": launch, "plan": incumbent}));
            let entrants: Vec<_> = anchor.iter().cloned().chain(plans.iter().map(|plan| {
                serde_json::json!({"launch": launch, "plan": plan})
            })).collect();
            let field = serde_json::json!({
                "shared_road": track.road, "shared_edges": track.edges, "first_release": true,
                "entrants": entrants,
            });
            let field = serde_json::to_vec(&field).map_err(|_| "could not encode cold GPU batch")?;
            let screened = if let Some(anchor) = anchor {
                let key = serde_json::to_vec(&anchor).map_err(|_| "could not encode cold GPU anchor")?;
                gpu.screen_branches(&field, &key)
            } else {
                gpu.screen(&field)
            };
            let (times, stages) = screened.map_err(|error| {
                    eprintln!("cold GPU batch: {error}");
                    "cold GPU screening failed"
                })?;
            search.work.gpu_rollouts += times.len();
            search.work.gpu_batches += 1;
            search.work.gpu_screen_s += started.elapsed().as_secs_f64();
            search.work.gpu_stages.add(&stages);
            let mut by_class = vec![Vec::new(); classes.iter().max().map_or(0, |class| class + 1)];
            for (&class, time) in classes.iter().zip(&times) {
                if let Some(time) = time { by_class[class].push(*time); }
            }
            // CPU rechecks the cutoff band, all incomplete GPU runs and a
            // deterministic sample of rejected results. Rank error can move
            // both sides of the cutoff, so reserve twice the observed bound.
            let latest = faster_than.map_or(f64::INFINITY, |time| time + ERROR_S);
            let cutoffs: Vec<_> = by_class.into_iter().map(|mut group| {
                if group.len() <= limit { return latest; }
                latest.min(*group.select_nth_unstable_by(limit - 1, f64::total_cmp).1 + 2. * ERROR_S)
            }).collect();
            let selected = classes.iter().zip(&times).enumerate().filter_map(|(index, (&class, &time))| {
                (index % 97 == 0 || time.is_none_or(|time| time <= cutoffs[class])).then_some(index)
            }).collect();
            Ok(Some(Screen { selected, times }))
        });
    }
    let _ = (track, plans, launch, classes, limit, faster_than, incumbent);
    Ok(None)
}

pub(super) fn gpu_accepts(candidates: usize) -> bool {
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    return SEARCH.with_borrow(|search| {
        search.as_ref().is_some_and(|search| search.gpu.is_some() && candidates >= search.gpu_min_batch)
    });
    #[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
    { let _ = candidates; false }
}

pub(super) fn screen_geometry(
    trials: &[(Track, Vec<RouteEdit>)], launch: Option<Launch>,
    gates: Option<&[crate::route_bound::Gate]>, wheel_clearance_m: Option<f32>,
) -> Result<Option<Vec<Option<f64>>>, &'static str> {
    screen_geometry_batch(trials, launch, gates, wheel_clearance_m, 256)
}

pub(super) fn screen_seed_geometry(trials: &[(Track, Vec<RouteEdit>)])
    -> Result<Option<Vec<Option<f64>>>, &'static str>
{
    screen_geometry_batch(trials, None, None, None, 1)
}

fn screen_geometry_batch(
    trials: &[(Track, Vec<RouteEdit>)], launch: Option<Launch>,
    gates: Option<&[crate::route_bound::Gate]>, wheel_clearance_m: Option<f32>, minimum: usize,
) -> Result<Option<Vec<Option<f64>>>, &'static str> {
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    if trials.len() >= minimum {
        return SEARCH.with_borrow_mut(|active| {
            let Some(search) = active else { return Ok(None); };
            let Some(gpu) = search.gpu.as_mut() else { return Ok(None); };
            let started = Instant::now();
            let base = &trials[0].0;
            let profiles = trials.iter().map(|(track, plan)| {
                (track.road.as_slice(), track.edges.as_slice(), plan.as_slice())
            });
            let result = gpu.screen_geometry_trials((&base.road, &base.edges), profiles, &launch, gates, wheel_clearance_m);
            match result {
                Ok((times, stages)) => {
                    search.work.gpu_batches += 1;
                    search.work.gpu_rollouts += times.len();
                    search.work.gpu_screen_s += started.elapsed().as_secs_f64();
                    search.work.gpu_stages.add(&stages);
                    Ok(Some(times))
                }
                Err(error) => {
                    eprintln!("corner branches falling back to CPU: {error}");
                    Ok(None)
                }
            }
        });
    }
    let _ = (trials, launch, gates, wheel_clearance_m, minimum);
    Ok(None)
}

#[derive(Serialize)]
pub struct BudgetedColdRoute {
    core: ColdRouteReport,
    preview_tracking: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    road_materials: Option<Vec<u8>>,
    gear_unlock_ticks: [u32; 8],
    core_work: Work,
    total_work: Work,
    aggressive_search: super::aggressive::AggressiveReport,
    sector_search: super::aggressive::SectorSearchReport,
    #[serde(skip_serializing_if = "Option::is_none")]
    nominal_refinement: Option<super::aggressive::RecordSearch>,
    #[serde(skip_serializing_if = "Option::is_none")]
    nominal_refinement_error: Option<String>,
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    times_s: Vec<f64>,
    plan: Vec<RouteEdit>,
    launch: Option<Launch>,
    profiles_tested: usize,
    budget_s: u64,
    elapsed_s: f64,
    gpu_preload_bytes: usize,
    gpu_preload_s: f64,
    gpu_min_batch: Option<usize>,
}

impl Scene {
    fn replay_gate_window_seed(&mut self, request: &ColdRoute, seed: GateWindowSeed) -> SearchResult<ColdRouteReport> {
        if seed.road.len() != request.geometry.road.len() || seed.edges.len() != seed.road.len()
            || seed.road.iter().flatten().any(|v| !v.is_finite())
            || seed.edges.iter().any(|[lo, hi]| !lo.is_finite() || !hi.is_finite() || lo >= hi)
            || request.wheel_streams.is_empty() {
            return Err("window seed does not match the surveyed route and releases".into());
        }
        let centre = request.gates.last().ok_or("window seed needs a finish gate")?.centre_xz;
        let distance = |row: &[f64; 5]| (row[0] - centre[0]).hypot(row[1] - centre[1]);
        let finish_index = request.geometry.road.iter().enumerate()
            .min_by(|(_, a), (_, b)| distance(a).total_cmp(&distance(b))).map(|(index, _)| index);
        self.track = Some(Track { road: seed.road.clone(), edges: seed.edges.clone(),
            wheels: request.geometry.wheels.map(|wheel| wheel.map(|v| v as f32)), finish_index,
            offset: 0., speed_offset: 0., shift_offset: 0. });
        self.road_index = RoadIndex::new(&self.triangles);
        let route = WholeRoute { gates: request.gates.clone(), split_limit: request.split_limit,
            measure_wheel_clearance: false, max_ticks: request.max_ticks, shift_model: request.shift_model.clone(),
            plans: vec![seed.plan.clone()], launches: vec![seed.launch], trace_policy: None,
            initial_pedal: 0., steering_transition: 0.75, tick_brake: None };
        let releases: Vec<_> = request.wheel_streams.iter().map(|&rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(request.additional_releases.iter().cloned()).collect();
        let times = self.cold_times(&route, &releases, None)?
            .ok_or("gate-window reference did not finish every release")?;
        Ok(ColdRouteReport { profiles_tested: 1, seed_times_s: times.clone(), times_s: times,
            launch: seed.launch, road: seed.road, edges: seed.edges, plan: seed.plan, ..Default::default() })
    }

    pub fn cold_route_budgeted(
        &mut self, scene: &str, input: Vec<u8>, budget_s: u64, image: Option<&Path>, min_batch: Option<usize>,
    ) -> SearchResult<BudgetedColdRoute> {
        if !(1..=3600).contains(&budget_s) { return Err("invalid cold search budget".into()); }
        if min_batch.is_some_and(|size| !(32..=8192).contains(&size)) {
            return Err("GPU batch minimum must be between 32 and 8192".into());
        }
        let gpu_min_batch = image.map(|_| min_batch.unwrap_or(MIN_GPU_BATCH));
        let started = Instant::now();
        let deadline = started + Duration::from_secs(budget_s);
        let request: ColdRoute = serde_json::from_slice(&input)?;
        if request.gate_windows.is_some_and(|[width, stride]| stride == 0 || stride >= width || width > request.gates.len()) {
            return Err("gate windows require 0 < stride < width <= gate count".into());
        }
        if request.gate_window_seed.is_some() && request.gate_windows.is_none() {
            return Err("gate_window_seed requires gate_windows".into());
        }
        if request.cold_nominal_refine && (request.gate_window_seed.is_some() || request.gate_windows.is_none()) {
            return Err("cold_nominal_refine requires an unseeded gate-window search".into());
        }
        let windows = request.gate_windows.map(|windows| (windows, request.gate_window_clearance_m.unwrap_or(0.10)));
        if request.gate_window_clearance_m.is_some() && windows.is_none()
            || windows.is_some_and(|(_, margin)| !margin.is_finite() || margin < 0.) {
            return Err("gate-window clearance requires gate_windows and a nonnegative finite margin".into());
        }
        #[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
        if image.is_some() { return Err("this build has no resident CUDA support".into()); }
        let search = Search {
            work: Work::default(),
            deadline: if request.gate_windows.is_some() && request.gate_window_seed.is_none() {
                started + Duration::from_secs_f64(budget_s as f64 * 0.20)
            } else { deadline },
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            gpu: image.map(|path| ColdGpu::open(scene, &input, path)).transpose()?,
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            gpu_min_batch: gpu_min_batch.unwrap_or(MIN_GPU_BATCH),
        };
        let _ = scene;
        if SEARCH.with_borrow(|active| active.is_some()) { return Err("cold search already active".into()); }
        let (gpu_preload_bytes, gpu_preload_s) = (0, 0.);
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        let (gpu_preload_bytes, gpu_preload_s) = search.gpu.as_ref().map_or((gpu_preload_bytes, gpu_preload_s),
            |gpu| (gpu.preload_bytes, gpu.preload_s));
        SEARCH.with_borrow_mut(|active| *active = Some(search));
        struct SearchGuard;
        impl Drop for SearchGuard {
            fn drop(&mut self) { SEARCH.with_borrow_mut(|active| *active = None); }
        }
        let _guard = SearchGuard;
        let work = || SEARCH.with_borrow(|active| active.as_ref().unwrap().work.clone());
        let core = match request.gate_window_seed.clone() {
            Some(seed) => self.replay_gate_window_seed(&request, seed)?,
            None => self.cold_route(request.clone())?,
        };
        SEARCH.with_borrow_mut(|active| active.as_mut().unwrap().deadline = deadline);
        let core_work = work();
        let mut result = BudgetedColdRoute {
            preview_tracking: self.preview_tracking,
            road_materials: self.asphalt_only.then(|| {
                let mask = self.road_material_mask.unwrap_or(1 << 1);
                (0..64).filter(|&id| mask & (1u64 << id) != 0).collect()
            }),
            gear_unlock_ticks: request.shift_model.gear_unlock_ticks,
            times_s: core.times_s.clone(), plan: core.plan.clone(), launch: core.launch,
            profiles_tested: core.profiles_tested, core, core_work,
            total_work: Work::default(), aggressive_search: Default::default(), sector_search: Default::default(),
            nominal_refinement: None, nominal_refinement_error: None,
            road: Vec::new(), edges: Vec::new(), budget_s, elapsed_s: 0.,
            gpu_preload_bytes, gpu_preload_s, gpu_min_batch,
        };
        if request.cold_nominal_refine && !result.times_s.is_empty() && has_budget_ms(2500) {
            result.total_work = work();
            let seed = serde_json::to_vec(&result.core)?;
            drop(_guard);
            result.road = result.core.road.clone();
            result.edges = result.core.edges.clone();
            let margin = windows.map(|(_, margin)| margin);
            match self.search_route_record(scene, &input, &seed, 512, image, 32, None, margin, &[], 0, Some(deadline)) {
                Ok(refined) => {
                    let (road, edges, plan, times) = refined.route_policy();
                    result.road = road.to_vec();
                    result.edges = edges.to_vec();
                    result.plan = plan.to_vec();
                    result.times_s = times.to_vec();
                    let (cpu, gpu, batches, screen_s) = refined.work();
                    result.total_work.cpu_rollouts += cpu;
                    result.total_work.gpu_rollouts += gpu;
                    result.total_work.gpu_batches += batches;
                    result.total_work.gpu_screen_s += screen_s;
                    result.nominal_refinement = Some(refined);
                }
                Err(error) => result.nominal_refinement_error = Some(error.to_string()),
            }
            result.elapsed_s = started.elapsed().as_secs_f64();
            return Ok(result);
        }
        let [x, z] = request.gates.last().unwrap().centre_xz;
        let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
        self.track = Some(Track {
            road: result.core.road.clone(), edges: result.core.edges.clone(),
            wheels: request.geometry.wheels.map(|wheel| wheel.map(|v| v as f32)),
            finish_index: request.geometry.road.iter().enumerate()
                .min_by(|(_, a), (_, b)| distance(a).total_cmp(&distance(b))).map(|(index, _)| index),
            offset: 0., speed_offset: 0., shift_offset: 0.,
        });
        let launches = vec![result.core.launch];
        let mut route = WholeRoute {
            gates: request.gates, split_limit: request.split_limit, measure_wheel_clearance: windows.is_some(),
            max_ticks: request.max_ticks, shift_model: request.shift_model,
            plans: vec![result.plan.clone()], launches, trace_policy: None,
            initial_pedal: 0., steering_transition: 0.75, tick_brake: None,
        };
        let releases: Vec<_> = request.wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(request.additional_releases).collect();
        let (times, sectors) = self.optimize_sector_beam(&mut route, &releases, result.times_s,
            &request.geometry, windows, result.core.alternate_track.take())?;
        result.sector_search = sectors;
        let (times, aggressive) = if request.gate_windows.is_some() {
            (times, Default::default())
        } else {
            self.optimize_corner_branches(&mut route, &releases, times, &request.geometry)?
        };
        result.times_s = times;
        result.aggressive_search = aggressive;
        let track = self.track.as_ref().unwrap();
        result.road = track.road.clone();
        result.edges = track.edges.clone();
        result.plan = route.plans.remove(0);
        result.total_work = work();
        result.elapsed_s = started.elapsed().as_secs_f64();
        Ok(result)
    }
}
