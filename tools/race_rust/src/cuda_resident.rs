use super::*;
use std::time::Duration;

#[allow(dead_code)]
mod model {
    include!(env!("MML_RESIDENT_MODEL"));
}

use model::rollout::{Batch, BranchOutcome, Buffer, FlyingBranchOutcome, FlyingSpeedOutcome, GuardedOutcome, Outcome, Prefix, host::Dataset};
pub(crate) use model::rollout::GuardedOutcome as TickBrakeOutcome;
pub(crate) use model::rollout::GateExit;
pub(crate) use model::rollout::ObservedSpeeds;
pub(crate) use model::rollout::JoinMotion;

const FLYING_KERNEL: u32 = 1 << 31;
const ROLLOUT_KERNEL: &CStr = c"resident_rollouts_v17";

fn rollout_kernel(module: &Module, preview: bool) -> Result<Handle> {
    let kernel = module.function(ROLLOUT_KERNEL)
        .map_err(|_| "CUDA image uses an incompatible rollout layout; rebuild the resident image")?;
    if preview { Ok(module.function(c"resident_preview_route_rollouts")?) } else { Ok(kernel) }
}

fn observed_control_kernel(module: &Module) -> Result<Handle> {
    module.function(c"resident_observed_preview_v2")
        .map_err(|error| format!("rebuild the CUDA rollout image for independent control: {error}").into())
}

pub(crate) struct ColdGpu {
    buffers: [Scratch; 6],
    prefix: Scratch,
    gate_buffer: Scratch,
    variation_config: Scratch,
    tick_brake: Scratch,
    observed_release: Scratch,
    observed_preview: [Scratch; 3],
    observed_speed_buffer: Scratch,
    observed_join_buffers: [Scratch; 2],
    default_gates: Buffer,
    _static_buffers: Vec<DeviceBuffer>,
    module: Module,
    _context: Context,
    kernel: Handle,
    observed_kernel: Handle,
    observed_split_kernel: Option<Handle>,
    observed_passage_kernel: Option<Handle>,
    observed_join_kernel: Option<Handle>,
    guarded_kernel: Option<Handle>,
    flying_kernel: Option<Handle>,
    flying_speed_kernel: Option<Handle>,
    gate_exit_kernel: Option<Handle>,
    gate_exit_capture: bool,
    gate_exit_buffer: Scratch,
    gate_exits: Vec<GateExit>,
    flying_materials: Option<u64>,
    flying_steering_argument: Option<u32>,
    flying_block: u32,
    branch_kernels: Option<(Handle, Handle)>,
    flying_branch_kernels: Option<(Handle, Handle)>,
    standing_prefixes: bool,
    anchor: Vec<u8>,
    data: Dataset,
    batch: Batch,
    outcomes: Vec<Outcome>,
    guarded_outcomes: Vec<GuardedOutcome>,
    branches: Vec<BranchOutcome>,
    flying_branches: Vec<FlyingBranchOutcome>,
    flying_speed_outcomes: Vec<FlyingSpeedOutcome>,
    flying_speeds: Vec<f32>,
    pub(crate) preload_bytes: usize,
    pub(crate) preload_s: f64,
}

#[derive(Default)]
struct Scratch(Option<DeviceBuffer>);

impl Scratch {
    fn reserve(&mut self, bytes: usize) -> io::Result<&DeviceBuffer> {
        if self.0.as_ref().is_none_or(|buffer| buffer.bytes < bytes) {
            let capacity = bytes.max(1).checked_next_power_of_two()
                .ok_or_else(|| io::Error::other("resident buffer capacity overflow"))?;
            self.0 = Some(DeviceBuffer::allocate(capacity)?);
        }
        Ok(self.0.as_ref().unwrap())
    }

    fn upload<T>(&mut self, rows: &[T]) -> io::Result<Buffer> {
        let buffer = self.reserve(size_of_val(rows))?;
        if !rows.is_empty() { buffer.upload(rows)?; }
        Ok(Buffer { pointer: buffer.address, len: rows.len() })
    }
}

#[derive(Clone, Default, serde::Serialize)]
pub(crate) struct ScreenTiming {
    pub(crate) prepare_s: f64,
    pub(crate) upload_s: f64,
    pub(crate) kernel_sync_s: f64,
    pub(crate) limited_kernel_s: f64,
    pub(crate) drive_wait_s: f64,
    pub(crate) limited_launches: usize,
    pub(crate) readback_s: f64,
    pub(crate) upload_bytes: usize,
    pub(crate) prefix_captures: usize,
    pub(crate) prefix_capture_s: f64,
    pub(crate) skipped_ticks: u64,
    pub(crate) branch_ticks: u64,
}

impl ScreenTiming {
    pub(crate) fn add(&mut self, other: &Self) {
        self.prepare_s += other.prepare_s;
        self.upload_s += other.upload_s;
        self.kernel_sync_s += other.kernel_sync_s;
        self.limited_kernel_s += other.limited_kernel_s;
        self.drive_wait_s += other.drive_wait_s;
        self.limited_launches += other.limited_launches;
        self.readback_s += other.readback_s;
        self.upload_bytes += other.upload_bytes;
        self.prefix_captures += other.prefix_captures;
        self.prefix_capture_s += other.prefix_capture_s;
        self.skipped_ticks += other.skipped_ticks;
        self.branch_ticks += other.branch_ticks;
    }
}

impl ColdGpu {
    pub(crate) fn open(scene: &str, request: &[u8], image: &std::path::Path) -> Result<Self> {
        Self::open_for_releases(scene, request, image, true)
    }

    pub(crate) fn open_for_releases(scene: &str, request: &[u8], image: &std::path::Path, first_release: bool) -> Result<Self> {
        Self::open_bytes(&fs::read(scene)?, request, image, first_release)
    }

    pub(crate) fn open_bytes(scene: &[u8], request: &[u8], image: &std::path::Path, first_release: bool) -> Result<Self> {
        let context = Context::open()?;
        unsafe { check(cuCtxSetLimit(0, 8192), "set rollout kernel stack limit")?; }
        let module = Module::load(&fs::read(image)?)?;
        let observed_kernel = observed_control_kernel(&module)?;
        let observed_split_kernel = module.function(c"resident_observed_preview_split_v1").ok();
        let observed_passage_kernel = module.function(c"resident_observed_passages_v1").ok();
        let observed_join_kernel = module.function(c"resident_observed_join_v1").ok();
        let started = Instant::now();
        let data = Dataset::load_static(scene, request, first_release)?;
        let preview = data.config.preview_tracking;
        let kernel = rollout_kernel(&module, preview)?;
        let guarded_kernel = if preview {
            Some(module.function(c"resident_preview_guarded_rollouts")?)
        } else {
            module.function(c"resident_guarded_rollouts").ok()
        };
        let flying_kernel = module.function(c"resident_flying_rollouts").ok();
        let flying_speed_kernel = module.function(c"resident_flying_speed_rollouts").ok();
        let branch_kernels = (!preview).then(|| module.function(c"resident_capture_prefix").ok()
            .zip(module.function(c"resident_branches").ok())).flatten();
        let flying_branch_kernels = (!preview).then(|| module.function(c"resident_capture_flying_prefix").ok()
            .zip(module.function(c"resident_flying_branches").ok())).flatten();
        let index = RoadIndex::new(&data.triangles).ok_or("invalid road geometry")?;
        let (grid, offsets, indices) = Grid::from_index(&index)?;
        let mut static_buffers = Vec::new();
        let batch = prepare_batch(&data, &grid, &offsets, &indices, Some(&mut static_buffers))?;
        let preload_bytes = static_buffers.iter().map(|buffer| buffer.bytes).sum();
        Ok(Self {
            buffers: Default::default(), prefix: Scratch::default(), gate_buffer: Scratch::default(),
            variation_config: Scratch::default(), tick_brake: Scratch::default(),
            observed_release: Scratch::default(),
            observed_preview: Default::default(), observed_speed_buffer: Scratch::default(),
            observed_join_buffers: Default::default(),
            default_gates: batch.gates, _static_buffers: static_buffers, module, _context: context,
            kernel, observed_kernel, observed_split_kernel, observed_passage_kernel, observed_join_kernel,
            guarded_kernel, flying_kernel, flying_speed_kernel, flying_materials: None, branch_kernels, flying_branch_kernels,
            flying_steering_argument: None, flying_block: 32,
            gate_exit_kernel: None, gate_exit_capture: false, gate_exit_buffer: Scratch::default(), gate_exits: Vec::new(),
            standing_prefixes: false, anchor: Vec::new(), data, batch, outcomes: Vec::new(),
            guarded_outcomes: Vec::new(), branches: Vec::new(), flying_branches: Vec::new(),
            flying_speed_outcomes: Vec::new(), flying_speeds: Vec::new(),
            preload_bytes, preload_s: started.elapsed().as_secs_f64(),
        })
    }

    pub(crate) fn set_flying_materials(&mut self, allowed: u64) -> Result<()> {
        if allowed != 1 << 1 {
            self.flying_kernel = Some(self.module.function(c"resident_surface_flying_rollouts")?);
            self.flying_materials = Some(allowed);
        }
        Ok(())
    }

    pub(crate) fn set_flying_steering(&mut self, adaptive_from: Option<u32>, preview: bool) -> Result<()> {
        let (entry, argument) = if preview {
            let adaptive = adaptive_from.map_or(0, |from| crate::fleet::mml_fleet_adaptive_steering_flags(from));
            (c"resident_preview_tracking_rollouts", (adaptive | crate::fleet::PREVIEW_TRACKING) as u32)
        } else if let Some(from) = adaptive_from {
            (c"resident_adaptive_steering_rollouts", from)
        } else {
            return Ok(());
        };
        self.flying_speed_kernel = Some(self.module.function(entry)?);
        self.flying_steering_argument = Some(argument);
        self.flying_branch_kernels = None;
        Ok(())
    }

    pub(crate) fn set_flying_block(&mut self, block: u32) {
        self.flying_block = block;
    }

    pub(crate) fn load_gate_exit_kernel(&mut self) -> Result<()> {
        self.gate_exit_kernel = Some(self.module.function(c"resident_joint_exit_rollouts_v1")
            .map_err(|error| format!("rebuild the CUDA rollout image for joint gate exits: {error}"))?);
        self.flying_branch_kernels = None;
        Ok(())
    }

    pub(crate) fn set_gate_exit_capture(&mut self, capture: bool) {
        self.gate_exit_capture = capture;
    }

    pub(crate) fn captures_gate_exits(&self) -> bool {
        self.gate_exit_capture
    }

    pub(crate) fn gate_exits(&self) -> &[GateExit] {
        &self.gate_exits
    }

    pub(crate) fn screen(&mut self, field: &[u8]) -> Result<(Vec<Option<f64>>, ScreenTiming)> {
        self.screen_impl(field, None, None, None)
    }

    pub(crate) fn screen_until(&mut self, field: &[u8], gates: &[u8]) -> Result<(Vec<Option<f64>>, ScreenTiming)> {
        let gates: Vec<model::route_bound::Gate> = serde_json::from_slice(gates)?;
        if gates.is_empty() || gates.iter().any(|gate| !gate.valid()) { return Err("invalid CUDA timing gates".into()); }
        self.screen_impl(field, None, Some(&gates), None)
    }

    pub(crate) fn screen_guarded(&mut self, field: &[u8], split_gate: u32)
        -> Result<(&[GuardedOutcome], ScreenTiming)>
    {
        let (_, timing) = self.screen_impl(field, None, None, Some(split_gate))?;
        Ok((&self.guarded_outcomes, timing))
    }

    pub(crate) fn screen_guarded_trials<'a, T: serde::Serialize + ?Sized + 'a>(
        &mut self,
        base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a T)>,
        launch: &impl serde::Serialize,
        split_gate: u32,
    ) -> Result<(&[GuardedOutcome], ScreenTiming)> {
        let started = Instant::now();
        let changed_road = self.data.update_trials(base, trials, launch)?;
        let (_, timing) = self.screen_prepared(started, changed_road, None, None, Some(split_gate))?;
        Ok((&self.guarded_outcomes, timing))
    }

    pub(crate) fn screen_flying_trials<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        start_gate: u32,
    ) -> Result<(&[GuardedOutcome], &[f32], ScreenTiming)> {
        self.screen_flying_on(base, trials, None, start_gate)
    }

    pub(crate) fn screen_flying_on<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        gates: Option<&[crate::route_bound::Gate]>, start_gate: u32,
    ) -> Result<(&[GuardedOutcome], &[f32], ScreenTiming)> {
        self.screen_flying_releases(base, trials, gates, start_gate, 1)
    }

    pub(crate) fn screen_flying_matched<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        start_gate: u32,
    ) -> Result<(&[GuardedOutcome], &[f32], ScreenTiming)> {
        self.screen_flying_releases(base, trials, None, start_gate, self.data.releases.len())
    }

    pub(crate) fn audit_flying_prefixes(&mut self, road: &[[f32; 5]], edges: &[[f32; 2]],
                                         plan: &[crate::rollout::RouteEdit], start_gate: u32,
                                         release: usize, reference_s: f64, mut tick_limits: Vec<usize>) -> Result<serde_json::Value> {
        let horizon = self.batch.max_ticks;
        if tick_limits.iter().any(|&tick| tick == 0 || tick > horizon) {
            return Err("a requested audit tick is outside the rollout horizon".into());
        }
        if tick_limits.is_empty() {
            tick_limits = (1..=horizon.min(64)).chain((128..=horizon).step_by(512)).collect();
        }
        tick_limits.sort_unstable();
        tick_limits.dedup();
        let saved_capture = self.gate_exit_capture;
        let audit = (|| -> Result<_> {
            let mut run = |tick_limit, capture| -> Result<_> {
                self.batch.max_ticks = tick_limit;
                self.set_gate_exit_capture(capture);
                let (rows, _, _) = self.screen_flying_matched((road, edges), [(road, edges, plan)], start_gate)?;
                rows.get(release).copied().ok_or_else(|| "invalid CUDA release index".into())
            };
            let regular = run(horizon, false)?;
            let with_exits = run(horizon, true)?;
            let timed = |row: GuardedOutcome| row.outcome.time_s - if start_gate > 0 { row.split_s } else { 0. };
            let capture = (timed(with_exits) - reference_s).abs() <= (timed(regular) - reference_s).abs();
            let mut prefixes = Vec::new();
            // End an unchanged scoring rollout at successive ticks. The
            // selected kernel writes its endpoint through the ordinary ABI.
            for tick in tick_limits {
                let row = run(tick, capture)?.outcome;
                prefixes.push(serde_json::json!({"tick_limit": tick, "tick": row.tick,
                    "position": row.position, "progress": row.progress, "gates": row.gates,
                    "off_asphalt": row.off_asphalt}));
            }
            Ok(serde_json::json!({"capture_gate_exits": capture, "captured_timed_s": reference_s,
                "regular_timed_s": timed(regular), "exit_capture_timed_s": timed(with_exits),
                "regular_finish_tick": regular.outcome.tick, "exit_capture_finish_tick": with_exits.outcome.tick,
                "regular_gates": regular.outcome.gates, "exit_capture_gates": with_exits.outcome.gates,
                "prefixes": prefixes}))
        })();
        self.batch.max_ticks = horizon;
        self.set_gate_exit_capture(saved_capture);
        audit
    }

    fn screen_flying_releases<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        gates: Option<&[crate::route_bound::Gate]>, start_gate: u32, releases: usize,
    ) -> Result<(&[GuardedOutcome], &[f32], ScreenTiming)> {
        let started = Instant::now();
        let gates = gates.map(|gates| {
            serde_json::from_slice::<Vec<model::route_bound::Gate>>(&serde_json::to_vec(gates)?)
        }).transpose()?;
        if gates.as_ref().is_some_and(|gates| gates.is_empty() || gates.iter().any(|gate| !gate.valid())) {
            return Err("invalid CUDA timing gates".into());
        }
        if let Some(marker) = std::env::var_os("MML_CUDA_DRIVE_ACTIVITY").map(std::path::PathBuf::from)
            && marker.is_file()
        {
            let mut trials = trials.into_iter().peekable();
            let mut outcomes = Vec::new();
            let mut speeds = Vec::new();
            let mut gate_exits = Vec::new();
            let mut timing = ScreenTiming::default();
            while trials.peek().is_some() {
                let limited = marker.is_file();
                let started = Instant::now();
                // Very small launches leave most of the device idle and repeat the same long tail.
                let limit = if limited { (384 / releases.max(1)).max(1) } else { usize::MAX };
                let mut part = self.screen_flying_chunk(base, trials.by_ref().take(limit),
                    gates.as_deref(), start_gate, releases, started)?;
                outcomes.extend_from_slice(&self.guarded_outcomes);
                speeds.extend_from_slice(&self.flying_speeds);
                gate_exits.extend_from_slice(&self.gate_exits);
                if limited {
                    part.limited_launches = 1;
                    part.limited_kernel_s = part.kernel_sync_s;
                    let wait = Instant::now();
                    let pause = Duration::from_secs_f64(part.kernel_sync_s);
                    while marker.is_file() && wait.elapsed() < pause {
                        std::thread::sleep(pause.saturating_sub(wait.elapsed()).min(Duration::from_millis(50)));
                    }
                    part.drive_wait_s = wait.elapsed().as_secs_f64();
                }
                timing.add(&part);
            }
            if outcomes.is_empty() { return Err("CUDA screen needs at least one candidate".into()); }
            self.guarded_outcomes = outcomes;
            self.flying_speeds = speeds;
            self.gate_exits = gate_exits;
            return Ok((&self.guarded_outcomes, &self.flying_speeds, timing));
        }
        let timing = self.screen_flying_chunk(base, trials, gates.as_deref(), start_gate, releases, started)?;
        Ok((&self.guarded_outcomes, &self.flying_speeds, timing))
    }

    fn screen_flying_chunk<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        gates: Option<&[model::route_bound::Gate]>, start_gate: u32, releases: usize, started: Instant,
    ) -> Result<ScreenTiming> {
        let changed = self.data.update_trials(base, trials, &Option::<()>::None)?;
        let original = std::mem::replace(&mut self.batch.releases.len, releases);
        let result = self.screen_prepared(started, changed, None, gates, Some(FLYING_KERNEL | start_gate));
        self.batch.releases.len = original;
        let (_, timing) = result?;
        Ok(timing)
    }

    pub(crate) fn screen_observed_preview(
        &mut self, road: &[[f32; 5]], edges: &[[f32; 2]], plans: &[Vec<crate::rollout::RouteEdit>],
        release: &serde_json::Value, driver: crate::rollout::PreviewMemory,
        actions: &[crate::rollout::PreviewAction], gate: Option<usize>, transition: f32, audit: bool,
    ) -> Result<(Vec<GuardedOutcome>, Vec<model::rollout::PreviewStep>, ScreenTiming)> {
        self.screen_observed_profiles((road, edges), plans.iter().map(|plan| (road, edges, plan.as_slice())),
            release, driver, actions, gate.map(|i| i..i.saturating_add(1)), transition, audit, None)
    }

    pub(crate) fn screen_observed_profiles<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        profiles: impl ExactSizeIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        release: &serde_json::Value, driver: crate::rollout::PreviewMemory,
        actions: &[crate::rollout::PreviewAction], gate_range: Option<std::ops::Range<usize>>, transition: f32, audit: bool,
        tick_limit: Option<usize>,
    ) -> Result<(Vec<GuardedOutcome>, Vec<model::rollout::PreviewStep>, ScreenTiming)> {
        self.screen_observed_profiles_at_split(base, profiles, release, driver, actions, gate_range, transition, audit,
            tick_limit, None)
    }

    pub(crate) fn captures_observed_split(&self) -> bool { self.observed_split_kernel.is_some() }

    pub(crate) fn screen_observed_profiles_at_split<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        profiles: impl ExactSizeIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        release: &serde_json::Value, driver: crate::rollout::PreviewMemory,
        actions: &[crate::rollout::PreviewAction], gate_range: Option<std::ops::Range<usize>>, transition: f32, audit: bool,
        tick_limit: Option<usize>, split_gate: Option<usize>,
    ) -> Result<(Vec<GuardedOutcome>, Vec<model::rollout::PreviewStep>, ScreenTiming)> {
        let (outcome, trace, _, _, timing) = self.screen_observed(base, profiles, release, driver, actions,
            gate_range, transition, audit, tick_limit, split_gate, false, None)?;
        Ok((outcome, trace, timing))
    }

    pub(crate) fn screen_observed_passages<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        profiles: impl ExactSizeIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        release: &serde_json::Value, driver: crate::rollout::PreviewMemory, actions: &[crate::rollout::PreviewAction],
        gate_range: std::ops::Range<usize>, transition: f32, split_gate: usize,
        join: Option<(&crate::route_bound::Gate, usize)>,
    ) -> Result<(Vec<GuardedOutcome>, Vec<ObservedSpeeds>, Vec<JoinMotion>, ScreenTiming)> {
        let (outcome, _, speeds, motion, timing) = self.screen_observed(base, profiles, release, driver, actions,
            Some(gate_range), transition, false, None, Some(split_gate), true, join)?;
        Ok((outcome, speeds, motion, timing))
    }

    fn screen_observed<'a>(
        &mut self, base: (&[[f32; 5]], &[[f32; 2]]),
        profiles: impl ExactSizeIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a [crate::rollout::RouteEdit])>,
        release: &serde_json::Value, driver: crate::rollout::PreviewMemory,
        actions: &[crate::rollout::PreviewAction], gate_range: Option<std::ops::Range<usize>>, mut transition: f32, audit: bool,
        tick_limit: Option<usize>, split_gate: Option<usize>, capture_speed: bool,
        join: Option<(&crate::route_bound::Gate, usize)>,
    ) -> Result<(Vec<GuardedOutcome>, Vec<model::rollout::PreviewStep>, Vec<ObservedSpeeds>, Vec<JoinMotion>, ScreenTiming)> {
        let started = Instant::now();
        let count = profiles.len();
        if actions.is_empty() || (count != 1 && count != actions.len()) {
            return Err("observed rollouts need one policy or one policy per action".into());
        }
        let max_ticks = tick_limit.filter(|&ticks| ticks > 0 && ticks <= self.batch.max_ticks)
            .or_else(|| tick_limit.is_none().then_some(self.batch.max_ticks)).ok_or("invalid observed rollout tick limit")?;
        let release: model::rollout::PreparedRelease = serde_json::from_value(release.clone())?;
        let driver: model::rollout::PreviewMemory = serde_json::from_value(serde_json::to_value(driver)?)?;
        let actions: Vec<model::rollout::PreviewAction> = serde_json::from_value(serde_json::to_value(actions)?)?;
        let gate_buffer = if let Some(range) = gate_range {
            let gates = self.data.gates.get(range).filter(|gates| !gates.is_empty() && gates.iter().all(|gate| gate.valid()))
                .ok_or("invalid observation gates")?;
            self.gate_buffer.upload(gates)?
        } else {
            self.default_gates
        };
        let release_buffer = self.observed_release.upload(std::slice::from_ref(&release))?;
        let changed = self.data.update_trials(base, profiles, &Option::<()>::None)?;
        let prepared = Instant::now();
        let [road_buffer, edge_buffer, edit_buffer, profile_buffer, input, output] = &mut self.buffers;
        if changed {
            self.anchor.clear();
            self.batch.road = road_buffer.upload(&self.data.road)?;
            self.batch.edges = edge_buffer.upload(&self.data.edges)?;
        }
        self.batch.edits = edit_buffer.upload(&self.data.edits)?;
        self.batch.profiles = profile_buffer.upload(&self.data.profiles)?;
        let saved_release = std::mem::replace(&mut self.batch.releases, release_buffer);
        let saved_gates = std::mem::replace(&mut self.batch.gates, gate_buffer);
        let saved_ticks = std::mem::replace(&mut self.batch.max_ticks, max_ticks);
        let input_buffer = input.upload(std::slice::from_ref(&self.batch));
        self.batch.releases = saved_release;
        self.batch.gates = saved_gates;
        self.batch.max_ticks = saved_ticks;
        let mut input = input_buffer?.pointer;
        let output = output.reserve(actions.len() * size_of::<GuardedOutcome>())?;
        let mut output_address = output.address;
        let [driver_buffer, action_buffer, trace_buffer] = &mut self.observed_preview;
        let mut driver_address = driver_buffer.upload(std::slice::from_ref(&driver))?.pointer;
        let mut action_address = action_buffer.upload(&actions)?.pointer;
        let mut trace_address = if audit {
            trace_buffer.reserve(actions.len() * max_ticks * size_of::<model::rollout::PreviewStep>())?.address
        } else { 0 };
        let speed_buffer = if capture_speed {
            Some(self.observed_speed_buffer.reserve(actions.len() * size_of::<ObservedSpeeds>())?)
        } else { None };
        let [probe_buffer, motion_buffer] = &mut self.observed_join_buffers;
        let (mut probe_address, motion_buffer) = if let Some((gate, preceding_gates)) = join {
            let probe = model::rollout::JoinProbe {
                plane: serde_json::from_value(serde_json::to_value(gate)?)?, preceding_gates: u32::try_from(preceding_gates)?,
            };
            (probe_buffer.upload(&[probe])?.pointer, Some(motion_buffer.reserve(actions.len() * size_of::<JoinMotion>())?))
        } else { (0, None) };
        let mut motion_address = motion_buffer.map_or(0, |buffer| buffer.address);
        let mut speed_address = speed_buffer.map_or(0, |buffer| buffer.address);
        let mut broadcast_policy = u32::from(count == 1);
        let mut count = u32::try_from(actions.len())?;
        let kernel = if join.is_some() { self.observed_join_kernel.ok_or("rebuild the CUDA rollout image to capture join velocity")? }
            else if capture_speed { self.observed_passage_kernel.ok_or("CUDA image cannot capture observed crossing speeds")? }
            else if split_gate.is_some() { self.observed_split_kernel.ok_or("CUDA image cannot capture an observed split")? }
            else { self.observed_kernel };
        let mut split_gate = u32::try_from(split_gate.unwrap_or(0))?;
        let mut parameters = [(&mut input as *mut u64).cast(), (&mut output_address as *mut u64).cast(),
            (&mut count as *mut u32).cast(), (&mut driver_address as *mut u64).cast(),
            (&mut action_address as *mut u64).cast(), (&mut transition as *mut f32).cast(),
            (&mut trace_address as *mut u64).cast(), (&mut broadcast_policy as *mut u32).cast(),
            (&mut split_gate as *mut u32).cast(), (&mut speed_address as *mut u64).cast(),
            (&mut probe_address as *mut u64).cast(), (&mut motion_address as *mut u64).cast()];
        let uploaded = Instant::now();
        unsafe {
            check(cuLaunchKernel(kernel, count.div_ceil(32), 1, 1, 32, 1, 1, 0,
                null_mut(), parameters.as_mut_ptr(), null_mut()), "launch observed preview")?;
            check(cuCtxSynchronize(), "complete observed preview")?;
        }
        let finished = Instant::now();
        let mut outcomes = vec![GuardedOutcome::default(); actions.len()];
        output.download(&mut outcomes)?;
        let mut trace = Vec::new();
        if audit {
            trace.resize(actions.len() * max_ticks, model::rollout::PreviewStep::default());
            trace_buffer.0.as_ref().ok_or("missing preview trace buffer")?.download(&mut trace)?;
        }
        let mut speeds = Vec::new();
        if let Some(buffer) = speed_buffer {
            speeds.resize(actions.len(), ObservedSpeeds::default());
            buffer.download(&mut speeds)?;
        }
        let mut motion = Vec::new();
        if let Some(buffer) = motion_buffer {
            motion.resize(actions.len(), JoinMotion::default());
            buffer.download(&mut motion)?;
        }
        let timing = ScreenTiming { prepare_s: (prepared - started).as_secs_f64(),
            upload_s: (uploaded - prepared).as_secs_f64(), kernel_sync_s: (finished - uploaded).as_secs_f64(),
            readback_s: finished.elapsed().as_secs_f64(), ..Default::default() };
        Ok((outcomes, trace, speeds, motion, timing))
    }

    pub(crate) fn screen_geometry_trials<'a, T: serde::Serialize + ?Sized + 'a>(
        &mut self,
        base: (&[[f32; 5]], &[[f32; 2]]),
        trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a T)>,
        launch: &impl serde::Serialize,
        gates: Option<&[crate::route_bound::Gate]>,
        margin: Option<f32>,
    ) -> Result<(Vec<Option<f64>>, ScreenTiming)> {
        let gates = gates.map(|gates| {
            serde_json::from_slice::<Vec<model::route_bound::Gate>>(&serde_json::to_vec(gates)?)
        }).transpose()?;
        if gates.as_ref().is_some_and(|gates| gates.is_empty() || gates.iter().any(|gate| !gate.valid())) {
            return Err("invalid CUDA timing gates".into());
        }
        let started = Instant::now();
        let changed_road = self.data.update_trials(base, trials, launch)?;
        let (mut times, timing) = self.screen_prepared(started, changed_road, None, gates.as_deref(), margin.map(|_| 0))?;
        if let Some(margin) = margin {
            times = self.guarded_outcomes.iter().map(|row| {
                let time = row.outcome.time_s;
                (time.is_finite() && time > 0. && row.wheel_minimum_m.iter().all(|&m| m >= margin)).then_some(time)
            }).collect();
        }
        Ok((times, timing))
    }

    pub(crate) fn prepare_tick_brake(
        &mut self, road: &[[f32; 5]], edges: &[[f32; 2]], actions: &[crate::rollout::RouteEdit],
        launch: &impl serde::Serialize,
    ) -> Result<()> {
        self.prepare_tick_brake_profiles(road, edges, std::iter::once(actions), launch)
    }

    pub(crate) fn has_joint_tick_brake(&self) -> bool {
        self.module.function(c"resident_joint_tick_brake").is_ok()
    }

    pub(crate) fn prepare_tick_brake_profiles<'a>(
        &mut self, road: &'a [[f32; 5]], edges: &'a [[f32; 2]],
        actions: impl IntoIterator<Item = &'a [crate::rollout::RouteEdit]>,
        launch: &impl serde::Serialize,
    ) -> Result<()> {
        let trials = actions.into_iter().map(|plan| (road, edges, plan));
        self.data.update_trials((road, edges), trials, launch)?;
        let [road, edges, edits, profiles, input, _] = &mut self.buffers;
        self.batch.road = road.upload(&self.data.road)?;
        self.batch.edges = edges.upload(&self.data.edges)?;
        self.batch.edits = edits.upload(&self.data.edits)?;
        self.batch.profiles = profiles.upload(&self.data.profiles)?;
        input.upload(std::slice::from_ref(&self.batch))?;
        Ok(())
    }

    pub(crate) fn screen_tick_brake(
        &mut self, pressures: &[f32], mut first_tick: u32, mut length: u32, mut start_gate: u32,
        mut allowed_materials: u64,
    ) -> Result<&[GuardedOutcome]> {
        if length == 0 || pressures.is_empty() || pressures.len() % length as usize != 0 {
            return Err("invalid CUDA tick-brake batch".into());
        }
        let mut count = u32::try_from(pressures.len() / length as usize)?;
        let profiles = self.data.profiles.len();
        if profiles != 1 && profiles != count as usize {
            return Err("joint tick-brake batch needs one action plan per pressure schedule".into());
        }
        let custom_materials = allowed_materials != 1 << 1;
        let kernel = self.module.function(if custom_materials { c"resident_surface_tick_brake" }
            else if profiles == 1 { c"resident_tick_brake" } else { c"resident_joint_tick_brake" })?;
        let mut schedule = self.tick_brake.upload(pressures)?.pointer;
        let [_, _, _, _, input, output] = &mut self.buffers;
        let mut input = input.0.as_ref().ok_or("tick-brake track is not prepared")?.address;
        let result = output.reserve(count as usize * size_of::<GuardedOutcome>())?;
        let mut output = result.address;
        let mut parameters = [(&mut input as *mut u64).cast(), (&mut output as *mut u64).cast(),
            (&mut count as *mut u32).cast(), (&mut start_gate as *mut u32).cast(),
            (&mut schedule as *mut u64).cast(), (&mut first_tick as *mut u32).cast(), (&mut length as *mut u32).cast(),
            (&mut allowed_materials as *mut u64).cast()];
        let parameters = &mut parameters[..if custom_materials { 8 } else { 7 }];
        unsafe {
            check(cuLaunchKernel(kernel, count.div_ceil(32), 1, 1, 32, 1, 1, 0,
                null_mut(), parameters.as_mut_ptr(), null_mut()), "launch tick-brake rollouts")?;
            check(cuCtxSynchronize(), "complete tick-brake rollouts")?;
        }
        self.guarded_outcomes.resize(count as usize, GuardedOutcome::default());
        result.download(&mut self.guarded_outcomes)?;
        Ok(&self.guarded_outcomes)
    }

    pub(crate) fn screen_guarded_at_grip(&mut self, field: &[u8], split_gate: u32, scale: f32)
        -> Result<(&[GuardedOutcome], ScreenTiming)>
    {
        if scale == 1. { return self.screen_guarded(field, split_gate); }
        let grip = self.data.lateral_grip();
        self.data.replace_lateral_grip(grip * scale);
        let started = Instant::now();
        let config = self.variation_config.upload(std::slice::from_ref(&self.data.config));
        self.data.replace_lateral_grip(grip);
        let original = std::mem::replace(&mut self.batch.config, config?);
        let upload_s = started.elapsed().as_secs_f64();
        let measured = self.screen_impl(field, None, None, Some(split_gate));
        self.batch.config = original;
        let (_, mut timing) = measured?;
        timing.upload_bytes += size_of_val(&self.data.config);
        timing.upload_s += upload_s;
        Ok((&self.guarded_outcomes, timing))
    }

    pub(crate) fn has_branches(&self) -> bool {
        self.branch_kernels.is_some() && (self.standing_prefixes || self.batch.max_ticks <= 6000)
    }

    fn enable_standing_checkpoints(&mut self) -> Result<()> {
        let names = if self.data.config.preview_tracking {
            (c"resident_preview_capture_standing_prefixes_v2", c"resident_preview_standing_branches_v2")
        } else {
            (c"resident_capture_standing_prefixes_v2", c"resident_standing_branches_v2")
        };
        self.branch_kernels = Some((self.module.function(names.0)?, self.module.function(names.1)?));
        self.standing_prefixes = true;
        Ok(())
    }

    pub(crate) fn screen_branches(&mut self, field: &[u8], anchor: &[u8]) -> Result<(Vec<Option<f64>>, ScreenTiming)> {
        if !self.has_branches() { return Err("CUDA image has no checkpoint kernels".into()); }
        self.screen_impl(field, Some(anchor), None, None)
    }

    fn screen_impl(&mut self, field: &[u8], anchor: Option<&[u8]>, gates: Option<&[model::route_bound::Gate]>,
                   guard_gate: Option<u32>)
        -> Result<(Vec<Option<f64>>, ScreenTiming)>
    {
        let started = Instant::now();
        let changed_road = self.data.update_field(field)?;
        self.screen_prepared(started, changed_road, anchor, gates, guard_gate)
    }

    fn screen_prepared(&mut self, started: Instant, changed_road: bool, anchor: Option<&[u8]>,
                       gates: Option<&[model::route_bound::Gate]>, guard_gate: Option<u32>)
        -> Result<(Vec<Option<f64>>, ScreenTiming)>
    {
        if changed_road { self.anchor.clear(); }
        if anchor.is_some() && !self.standing_prefixes && self.batch.releases.len != 1 {
            return Err("CUDA checkpoint screening requires exactly one release".into());
        }
        let count = (self.data.profiles.len() - usize::from(anchor.is_some())) * self.batch.releases.len;
        if count == 0 { return Err("CUDA screen needs at least one candidate".into()); }
        let guarded = guard_gate.map(|gate| {
            if gate & FLYING_KERNEL != 0 {
                self.flying_kernel.map(|kernel| (gate & !FLYING_KERNEL, kernel)).ok_or("CUDA image has no asphalt flying-lap kernel")
            } else {
                self.guarded_kernel.map(|kernel| (gate, kernel)).ok_or("CUDA image has no wheel-clearance kernel")
            }
        }).transpose()?;
        if guarded.is_none() { self.outcomes.resize(count, Outcome::default()); }
        let prepared = Instant::now();
        let [road, edges, edits, profiles, input, output] = &mut self.buffers;
        let mut upload_bytes = size_of_val(self.data.edits.as_slice()) + size_of_val(self.data.profiles.as_slice());
        if changed_road {
            self.batch.road = road.upload(&self.data.road)?;
            self.batch.edges = edges.upload(&self.data.edges)?;
            upload_bytes += size_of_val(self.data.road.as_slice()) + size_of_val(self.data.edges.as_slice());
        }
        self.batch.edits = edits.upload(&self.data.edits)?;
        self.batch.profiles = profiles.upload(&self.data.profiles)?;
        self.batch.gates = if let Some(gates) = gates {
            upload_bytes += size_of_val(gates);
            self.gate_buffer.upload(gates)?
        } else { self.default_gates };
        let input = input.upload(std::slice::from_ref(&self.batch))?;
        upload_bytes += size_of_val(&self.batch);
        let branch = anchor.zip(self.branch_kernels);
        let flying_branch = guard_gate.filter(|gate| !crate::FAIR_PLAY_REQUIRE_FRESH_RUN_UP && gate & FLYING_KERNEL != 0)
            .filter(|_| self.batch.releases.len == 1 && self.data.profiles_on_base_geometry() >= 4)
            .zip(self.flying_branch_kernels);
        let exit_kernel = self.gate_exit_kernel.filter(|_| self.gate_exit_capture);
        let flying_speed = guard_gate.filter(|gate| gate & FLYING_KERNEL != 0 && flying_branch.is_none())
            .zip(exit_kernel.or(self.flying_speed_kernel));
        let exit_rows = if flying_speed.is_some() && exit_kernel.is_some() {
            count / self.batch.releases.len * self.batch.gates.len
        } else { 0 };
        let exit_buffer = if exit_rows != 0 {
            Some(self.gate_exit_buffer.reserve(exit_rows * size_of::<GateExit>())?)
        } else { None };
        let result_size = if flying_branch.is_some() { size_of::<FlyingBranchOutcome>() }
            else if flying_speed.is_some() { size_of::<FlyingSpeedOutcome>() }
            else if guarded.is_some() { size_of::<GuardedOutcome>() }
            else if branch.is_some() { size_of::<BranchOutcome>() } else { size_of::<Outcome>() };
        let output = output.reserve(count * result_size)?;
        let uploaded = Instant::now();
        let mut timing = ScreenTiming { upload_bytes, ..Default::default() };
        if let Some((anchor, (capture, drive))) = branch {
            let prefix_count = if self.standing_prefixes { self.batch.releases.len } else { 1 };
            let prefix_bytes = size_of::<Prefix>().checked_mul(prefix_count).ok_or("CUDA checkpoint allocation overflow")?;
            let prefix = self.prefix.reserve(prefix_bytes)?.address;
            if self.anchor != anchor {
                capture_prefix(capture, input.pointer, prefix, self.standing_prefixes.then_some(prefix_count.try_into()?))?;
                timing.prefix_captures = prefix_count;
                timing.prefix_capture_s = uploaded.elapsed().as_secs_f64();
                self.anchor.clear();
                self.anchor.extend_from_slice(anchor);
            }
            launch_branches(drive, input.pointer, prefix, output.address, count.try_into()?)?;
        } else if let Some((gate, (capture, drive))) = flying_branch {
            self.anchor.clear();
            let prefix = self.prefix.reserve(size_of::<Prefix>())?.address;
            let allowed = self.flying_materials.unwrap_or(1 << 1);
            launch_flying_branches(capture, drive, input.pointer, prefix, output.address, count.try_into()?,
                gate & !FLYING_KERNEL, allowed, &mut timing)?;
        } else if let Some((gate, kernel)) = flying_speed {
            // Sparse long-running fields use more blocks. Dense fields fill the device with full warps.
            let block = if count <= 384 { self.flying_block } else { 32 };
            let steering = if exit_buffer.is_some() { Some(self.flying_steering_argument.unwrap_or(u32::MAX)) }
                else { self.flying_steering_argument };
            launch_guarded(kernel, input.pointer, output.address, count.try_into()?, gate & !FLYING_KERNEL,
                Some(self.flying_materials.unwrap_or(1 << 1)), steering, exit_buffer.map(|buffer| buffer.address), block)?;
        } else if let Some((gate, kernel)) = guarded {
            let materials = guard_gate.filter(|gate| gate & FLYING_KERNEL != 0).and(self.flying_materials);
            launch_guarded(kernel, input.pointer, output.address, count.try_into()?, gate, materials, None, None, 32)?;
        } else {
            launch_kernel(self.kernel, input.pointer, output.address, count)?;
        }
        let finished = Instant::now();
        self.flying_speeds.clear();
        if branch.is_some() {
            self.branches.resize(count, BranchOutcome::default());
            output.download(&mut self.branches)?;
            for (outcome, branch) in self.outcomes.iter_mut().zip(&self.branches) {
                *outcome = branch.outcome;
                timing.skipped_ticks += u64::from(branch.skipped_ticks);
                timing.branch_ticks += u64::from(branch.outcome.tick - branch.skipped_ticks);
            }
        } else if flying_branch.is_some() {
            self.flying_branches.resize(count, FlyingBranchOutcome::default());
            output.download(&mut self.flying_branches)?;
            self.guarded_outcomes.clear();
            for branch in &self.flying_branches {
                self.guarded_outcomes.push(branch.result);
                timing.skipped_ticks += u64::from(branch.skipped_ticks);
                timing.branch_ticks += u64::from(branch.result.outcome.tick - branch.skipped_ticks);
            }
            if std::env::var_os("MML_VERIFY_FLYING_PREFIX").is_some() {
                let (gate, kernel) = guarded.unwrap();
                launch_guarded(kernel, input.pointer, output.address, count.try_into()?, gate, self.flying_materials, None, None, 32)?;
                let mut full = vec![GuardedOutcome::default(); count];
                output.download(&mut full)?;
                if full != self.guarded_outcomes {
                    return Err("the flying checkpoints differed from full CUDA rollouts".into());
                }
            }
        } else if flying_speed.is_some() {
            self.flying_speed_outcomes.resize(count, FlyingSpeedOutcome::default());
            output.download(&mut self.flying_speed_outcomes)?;
            self.guarded_outcomes.clear();
            for outcome in &self.flying_speed_outcomes {
                self.guarded_outcomes.push(outcome.result);
                self.flying_speeds.push(outcome.start_speed_m_s);
            }
        } else if guarded.is_some() {
            self.guarded_outcomes.resize(count, GuardedOutcome::default());
            output.download(&mut self.guarded_outcomes)?;
        } else {
            output.download(&mut self.outcomes)?;
        }
        self.gate_exits.resize(exit_rows, GateExit::default());
        if let Some(buffer) = exit_buffer { buffer.download(&mut self.gate_exits)?; }
        let downloaded = Instant::now();
        timing.prepare_s = (prepared - started).as_secs_f64();
        timing.upload_s = (uploaded - prepared).as_secs_f64();
        timing.kernel_sync_s = (finished - uploaded).as_secs_f64();
        timing.readback_s = (downloaded - finished).as_secs_f64();
        let times = if guarded.is_some() { Vec::new() } else { finish_times(&self.outcomes) };
        Ok((times, timing))
    }

    fn rebuilt_screen(&self, scene: &[u8], request: &[u8], field: &[u8]) -> Result<(Vec<Option<f64>>, ScreenTiming)> {
        let started = Instant::now();
        let data = Dataset::load(scene, request, field)?;
        let index = RoadIndex::new(&data.triangles).ok_or("invalid road geometry")?;
        let (grid, offsets, indices) = Grid::from_index(&index)?;
        let prepared = Instant::now();
        let mut allocations = Vec::new();
        let batch = prepare_batch(&data, &grid, &offsets, &indices, Some(&mut allocations))?;
        let input = DeviceBuffer::from_slice(&[batch])?;
        let mut outcomes = vec![Outcome::default(); data.profiles.len()];
        let output = DeviceBuffer::allocate(size_of_val(outcomes.as_slice()))?;
        let uploaded = Instant::now();
        launch(&self.module, &input, &output, outcomes.len())?;
        let finished = Instant::now();
        output.download(&mut outcomes)?;
        let downloaded = Instant::now();
        Ok((finish_times(&outcomes), ScreenTiming {
            prepare_s: (prepared - started).as_secs_f64(), upload_s: (uploaded - prepared).as_secs_f64(),
            kernel_sync_s: (finished - uploaded).as_secs_f64(), readback_s: (downloaded - finished).as_secs_f64(),
            upload_bytes: allocations.iter().map(|buffer| buffer.bytes).sum::<usize>() + input.bytes,
            ..Default::default()
        }))
    }
}

#[path = "cuda_live_worker.rs"]
pub mod live_worker;
#[path = "cuda_resident/profile.rs"]
mod profile;
#[path = "cuda_resident/delivery.rs"]
mod delivery;

fn finish_times(outcomes: &[Outcome]) -> Vec<Option<f64>> {
    outcomes.iter().map(|row| (row.time_s.is_finite() && row.time_s > 0.).then_some(row.time_s)).collect()
}

fn capture_prefix(kernel: Handle, mut input: u64, mut prefix: u64, releases: Option<u32>) -> io::Result<()> {
    let mut count = releases.unwrap_or(1);
    let mut args = [(&mut input as *mut u64).cast(), (&mut prefix as *mut u64).cast(), (&mut count as *mut u32).cast()];
    let args = &mut args[..2 + usize::from(releases.is_some())];
    unsafe {
        check(cuLaunchKernel(kernel, count, 1, 1, 1, 1, 1, 0, null_mut(), args.as_mut_ptr(), null_mut()),
            "capture CUDA checkpoints")?;
        check(cuCtxSynchronize(), "complete CUDA checkpoints")
    }
}

fn launch_branches(kernel: Handle, mut input: u64, mut prefix: u64, mut output: u64, mut count: u32) -> io::Result<()> {
    let mut args = [(&mut input as *mut u64).cast(), (&mut prefix as *mut u64).cast(),
        (&mut output as *mut u64).cast(), (&mut count as *mut u32).cast()];
    unsafe {
        check(cuLaunchKernel(kernel, count.div_ceil(32), 1, 1, 32, 1, 1, 0, null_mut(), args.as_mut_ptr(), null_mut()),
            "simulate CUDA branches")?;
        check(cuCtxSynchronize(), "complete CUDA branches")
    }
}

fn launch_flying_branches(capture: Handle, drive: Handle, mut input: u64, mut prefix: u64,
                          mut output: u64, mut count: u32, mut gate: u32, mut allowed: u64,
                          timing: &mut ScreenTiming) -> io::Result<()> {
    let started = Instant::now();
    let mut capture_args = [(&mut input as *mut u64).cast(), (&mut prefix as *mut u64).cast(),
        (&mut gate as *mut u32).cast(), (&mut allowed as *mut u64).cast()];
    let mut drive_args = [(&mut input as *mut u64).cast(), (&mut prefix as *mut u64).cast(),
        (&mut output as *mut u64).cast(), (&mut count as *mut u32).cast(), (&mut gate as *mut u32).cast(),
        (&mut allowed as *mut u64).cast()];
    unsafe {
        check(cuLaunchKernel(capture, 1, 1, 1, 1, 1, 1, 0, null_mut(), capture_args.as_mut_ptr(), null_mut()),
            "capture flying CUDA checkpoints")?;
        check(cuCtxSynchronize(), "complete flying CUDA checkpoints")?;
        timing.prefix_captures = 1;
        timing.prefix_capture_s = started.elapsed().as_secs_f64();
        check(cuLaunchKernel(drive, count.div_ceil(32), 1, 1, 32, 1, 1, 0, null_mut(), drive_args.as_mut_ptr(), null_mut()),
            "simulate flying CUDA branches")?;
        check(cuCtxSynchronize(), "complete flying CUDA branches")
    }
}

fn prepare_batch(
    data: &Dataset, grid: &Grid, offsets: &[u32], indices: &[u32], mut allocations: Option<&mut Vec<DeviceBuffer>>,
) -> Result<Batch> {
    macro_rules! buffer {
        ($slice:expr) => {{
            let slice: &[_] = $slice;
            let pointer = if let Some(allocations) = allocations.as_deref_mut() {
                let buffer = DeviceBuffer::from_slice(slice)?;
                let pointer = buffer.address;
                allocations.push(buffer);
                pointer
            } else {
                slice.as_ptr() as u64
            };
            Buffer { pointer, len: slice.len() }
        }};
    }
    Ok(Batch {
        config: buffer!(std::slice::from_ref(&data.config)),
        curve: buffer!(&data.curve), ratios: buffer!(&data.ratios),
        planes: buffer!(&data.planes), triangles: buffer!(&data.triangles),
        offsets: buffer!(offsets), indices: buffer!(indices),
        bounds: [grid.left, grid.near, grid.width, grid.height],
        road: buffer!(&data.road), edges: buffer!(&data.edges),
        edits: buffer!(&data.edits), profiles: buffer!(&data.profiles),
        releases: buffer!(&data.releases), gates: buffer!(&data.gates),
        shift_model: buffer!(std::slice::from_ref(&data.shift_model)),
        wheels: data.wheels, finish_index: data.finish_index, max_ticks: data.max_ticks,
        triangle_materials: buffer!(&data.triangle_materials), surfaces: buffer!(&data.surfaces),
        material_side_reference: data.material_side_reference,
    })
}

fn launch(module: &Module, input: &DeviceBuffer, output: &DeviceBuffer, count: usize) -> io::Result<()> {
    launch_kernel(module.function(ROLLOUT_KERNEL)?, input.address, output.address, count)
}

fn launch_kernel(kernel: Handle, input: u64, output: u64, count: usize) -> io::Result<()> {
    launch_blocks(kernel, input, output, count, 32)
}

fn launch_guarded(kernel: Handle, mut input: u64, mut output: u64, mut count: u32, mut split_gate: u32,
                  materials: Option<u64>, adaptive_steering_from: Option<u32>, exit_buffer: Option<u64>, block: u32)
    -> io::Result<()>
{
    if adaptive_steering_from.is_some() && materials.is_none() {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "adaptive steering requires a material mask"));
    }
    let mut allowed = materials.unwrap_or_default();
    let mut steering_from = adaptive_steering_from.unwrap_or_default();
    let mut exits = exit_buffer.unwrap_or_default();
    let mut parameters = [(&mut input as *mut u64).cast(), (&mut output as *mut u64).cast(),
                          (&mut count as *mut u32).cast(), (&mut split_gate as *mut u32).cast(),
                          (&mut allowed as *mut u64).cast(), (&mut steering_from as *mut u32).cast(), (&mut exits as *mut u64).cast()];
    let parameters = &mut parameters[..4 + usize::from(materials.is_some())
        + usize::from(adaptive_steering_from.is_some()) + usize::from(exit_buffer.is_some())];
    unsafe {
        check(cuLaunchKernel(kernel, count.div_ceil(block), 1, 1, block, 1, 1, 0,
                             null_mut(), parameters.as_mut_ptr(), null_mut()), "launch wheel-clearance rollouts")?;
        check(cuCtxSynchronize(), "complete wheel-clearance rollouts")
    }
}

fn launch_blocks(kernel: Handle, mut input: u64, mut output: u64, count: usize, block: u32) -> io::Result<()> {
    let count = u32::try_from(count).map_err(|error| io::Error::new(io::ErrorKind::InvalidInput, error))?;
    let mut count = count;
    let mut parameters = [(&mut input as *mut u64).cast(), (&mut output as *mut u64).cast(),
                          (&mut count as *mut u32).cast()];
    unsafe {
        check(cuLaunchKernel(kernel, count.div_ceil(block), 1, 1, block, 1, 1, 0,
                             null_mut(), parameters.as_mut_ptr(), null_mut()), "launch resident rollouts")?;
        check(cuCtxSynchronize(), "complete resident rollouts")
    }
}

fn sweep_launches(module: &Module, input: &DeviceBuffer, unique: usize) -> Result<()> {
    let kernel = module.function(ROLLOUT_KERNEL)?;
    // CUDA Driver API attributes from cuda.h.
    const MULTIPROCESSORS: i32 = 16;
    const THREADS_PER_SM: i32 = 39;
    const LOCAL_BYTES: i32 = 3;
    const REGISTERS: i32 = 4;
    let (mut device, mut sms, mut threads_per_sm, mut registers, mut local_bytes) = (0, 0, 0, 0, 0);
    unsafe {
        check(cuDeviceGet(&mut device, 0), "select device")?;
        check(cuDeviceGetAttribute(&mut sms, MULTIPROCESSORS, device), "read SM count")?;
        check(cuDeviceGetAttribute(&mut threads_per_sm, THREADS_PER_SM, device), "read threads per SM")?;
        check(cuFuncGetAttribute(&mut registers, REGISTERS, kernel), "read kernel register count")?;
        check(cuFuncGetAttribute(&mut local_bytes, LOCAL_BYTES, kernel), "read kernel local memory")?;
    }
    let mut rows = Vec::new();
    for count in [256.min(unique), unique, 4 * unique] {
        let mut actual = vec![Outcome::default(); count];
        let output = DeviceBuffer::allocate(size_of_val(actual.as_slice()))?;
        let mut expected = None;
        for block in [32_u32, 64, 128, 256] {
            let mut active_blocks = 0;
            unsafe {
                check(cuOccupancyMaxActiveBlocksPerMultiprocessor(&mut active_blocks, kernel, block as i32, 0),
                    "query resident kernel occupancy")?;
            }
            if active_blocks == 0 { continue; }
            launch_blocks(kernel, input.address, output.address, count, block)?;
            let gpu_ms = median_repeated_ms(3, || launch_blocks(kernel, input.address, output.address, count, block))?;
            output.download(&mut actual)?;
            let digest = actual.iter().flat_map(|outcome| {
                [outcome.time_s.to_bits(), outcome.tick.into(), outcome.gates.into(), outcome.off_asphalt.into(),
                 outcome.progress.to_bits().into(), outcome.position[0].to_bits().into(),
                 outcome.position[1].to_bits().into(), outcome.position[2].to_bits().into()]
            }).fold(14695981039346656037_u64, |hash, value| (hash ^ value).wrapping_mul(1099511628211));
            if *expected.get_or_insert(digest) != digest { return Err("block size changed simulation outcomes".into()); }
            let grid_blocks = count.div_ceil(block as usize);
            let active_threads = (grid_blocks.min((active_blocks * sms) as usize) * block as usize).min(count);
            rows.push(json!({
                "candidates": count, "block": block, "gpu_ms": gpu_ms,
                "active_blocks_per_sm": active_blocks, "grid_blocks": grid_blocks,
                "useful_thread_slot_upper_bound": active_threads as f64 / f64::from(sms * threads_per_sm),
                "outcome_digest": format!("{digest:016x}"),
            }));
        }
    }
    println!("{}", serde_json::to_string_pretty(&json!({
        "sm_count": sms, "max_threads_per_sm": threads_per_sm,
        "registers_per_thread": registers, "local_bytes_per_thread": local_bytes, "rows": rows,
    }))?);
    Ok(())
}

fn measure_residency(scene: &str, request: &[u8], field: serde_json::Value, image: &str) -> Result<()> {
    let mut gpu = ColdGpu::open(scene, request, std::path::Path::new(image))?;
    let scene = fs::read(scene)?;
    let total = field["entrants"].as_array().ok_or("missing moving-control candidates")?.len();
    let sizes = [256, 512, 1024, total];
    let mut rows = Vec::new();
    for count in sizes {
        let mut sample = field.clone();
        sample["entrants"].as_array_mut().unwrap().truncate(count);
        let data = serde_json::to_vec(&sample)?;
        let _ = gpu.screen(&data)?;
        let mut resident = ScreenTiming::default();
        let mut rebuilt = ScreenTiming::default();
        let repeats = 5;
        for _ in 0..repeats {
            let (old, rebuild_time) = gpu.rebuilt_screen(&scene, request, &data)?;
            let (new, resident_time) = gpu.screen(&data)?;
            if old != new { return Err("resident and rebuilt screens produced different finish scores".into()); }
            resident.add(&resident_time);
            rebuilt.add(&rebuild_time);
        }
        rows.push(json!({"candidates": count.min(total), "repeats": repeats, "rebuilt": rebuilt, "resident": resident}));
    }
    println!("{}", serde_json::to_string_pretty(&json!({
        "preload_bytes": gpu.preload_bytes, "preload_s": gpu.preload_s, "batches": rows, "equal_finish_scores": true
    }))?);
    Ok(())
}

fn best_complete(outcomes: &[Outcome], releases: usize, first: usize) -> Option<(usize, f64, f64)> {
    outcomes.chunks_exact(releases).enumerate().filter_map(|(i, rows)| {
        rows.iter().all(|row| row.time_s > 0. && row.time_s.is_finite() && row.off_asphalt == 0)
            .then(|| (first + i, rows.iter().map(|row| row.time_s).sum::<f64>(),
                      rows.iter().map(|row| row.time_s).fold(0., f64::max)))
    }).min_by(|a, b| a.1.total_cmp(&b.1).then(a.2.total_cmp(&b.2)).then(a.0.cmp(&b.0)))
}

fn measure_checkpoints(scene: &str, request: &[u8], mut field: serde_json::Value, image: &str, standing: bool) -> Result<()> {
    let first_release = field["first_release"].as_bool().unwrap_or(false);
    let mut gpu = ColdGpu::open_for_releases(scene, request, std::path::Path::new(image), first_release)?;
    let releases = gpu.batch.releases.len;
    if standing {
        gpu.enable_standing_checkpoints()?;
    }
    let original = serde_json::to_vec(&field)?;
    let anchor = field["incumbent"].take();
    if anchor.is_null() { return Err("missing checkpoint incumbent".into()); }
    let key = serde_json::to_vec(&anchor)?;
    field["entrants"].as_array_mut().ok_or("missing checkpoint candidates")?.insert(0, anchor.clone());
    let branches = serde_json::to_vec(&field)?;
    let mut full = ScreenTiming::default();
    let mut first_full = ScreenTiming::default();
    let mut reused = ScreenTiming::default();
    let mut first = ScreenTiming::default();
    let mut full_ticks = 0;
    let mut skipped_per_release = vec![0_u64; releases];
    let repeats = 5;
    for pass in 0..=repeats {
        let (old_times, old) = gpu.screen(&original)?;
        let old_outcomes = gpu.outcomes.clone();
        let (new_times, new) = gpu.screen_branches(&branches, &key)?;
        if old_times != new_times || old_outcomes != gpu.outcomes {
            let first = old_outcomes.iter().zip(&gpu.outcomes).position(|(old, new)| old != new);
            return Err(format!("checkpoint and full outcomes differ at {first:?}").into());
        }
        if pass == 0 {
            first_full = old;
            first = new;
            full_ticks = old_outcomes.iter().map(|outcome| u64::from(outcome.tick)).sum();
            for (id, branch) in gpu.branches.iter().enumerate() {
                skipped_per_release[id % releases] += u64::from(branch.skipped_ticks);
            }
            if first.branch_ticks + first.skipped_ticks != full_ticks {
                return Err("checkpoint tick accounting differs from full replay".into());
            }
            if let Some(controls) = field["expect_full_replay"].as_array() {
                for id in controls {
                    let id = id.as_u64().ok_or("invalid fallback control index")? as usize;
                    let rows = gpu.branches.chunks_exact(releases).nth(id).ok_or("unknown fallback control")?;
                    if rows.iter().any(|branch| branch.skipped_ticks != 0) {
                        return Err("a changed launch or geometry reused a stale prefix".into());
                    }
                }
            }
        } else {
            full.add(&old);
            reused.add(&new);
        }
    }
    let winner = best_complete(&gpu.outcomes, releases, 0);
    let cases = gpu.outcomes.len();
    let budget = if let Some(ms) = field["score_budget_ms"].as_u64().filter(|&ms| ms > 0) {
        let candidates = &field["entrants"].as_array().unwrap()[1..];
        let evaluate = |gpu: &mut ColdGpu, checkpoints: bool| -> Result<_> {
            gpu.anchor.clear();
            let started = Instant::now();
            let limit = Duration::from_millis(ms);
            let mut completed = 0;
            let mut winner: Option<(usize, f64, f64)> = None;
            for (batch, chunk) in candidates.chunks(32).enumerate() {
                if started.elapsed() >= limit { break; }
                let mut packet = vec![];
                if checkpoints { packet.push(anchor.clone()); }
                packet.extend_from_slice(chunk);
                let encoded = serde_json::to_vec(&json!({"shared_road":field["shared_road"],
                    "shared_edges":field["shared_edges"],"first_release":first_release,"entrants":packet}))?;
                if checkpoints { gpu.screen_branches(&encoded, &key)?; } else { gpu.screen(&encoded)?; }
                if started.elapsed() > limit { break; }
                completed += chunk.len();
                if let Some(next) = best_complete(&gpu.outcomes, releases, batch * 32)
                    && winner.is_none_or(|old| (next.1, next.2, next.0) < (old.1, old.2, old.0))
                {
                    winner = Some(next);
                }
            }
            Ok(json!({"completed_candidates":completed,"winner":winner,
                "wall_ms":started.elapsed().as_secs_f64()*1000.}))
        };
        json!({"ms":ms,"full":evaluate(&mut gpu,false)?,"checkpoints":evaluate(&mut gpu,true)?})
    } else { serde_json::Value::Null };
    println!("{}", serde_json::to_string_pretty(&json!({
        "candidates": cases / releases, "releases":releases,"cases":cases,"winner":winner,
        "equal_outcomes": true, "repeats": repeats, "full_ticks":full_ticks,"skipped_per_release":skipped_per_release,
        "first_full_screen": first_full, "full": full, "first_branch_screen": first, "cached_branch_screens": reused,
        "cpu_checkpoint": field["cpu_checkpoint"],"matched_scoring_budget":budget,
    }))?);
    Ok(())
}

pub fn run(scene: &str, request: &str, field: &str, image: &str, mode: Option<&str>) -> Result<()> {
    let scene_path = scene;
    let moving = mode == Some("--moving-screen");
    let scene = fs::read(scene)?;
    let request = fs::read(request)?;
    let mut field = fs::read(field)?;
    if mode == Some("--rollout-profile") {
        return profile::run(&scene, &request, &field, std::path::Path::new(image));
    }
    if mode == Some("--rollout-delivery") {
        return delivery::run(&scene, &request, &field, std::path::Path::new(image));
    }
    if mode == Some("--standing-checkpoints") {
        return measure_checkpoints(scene_path, &request, serde_json::from_slice(&field)?, image, true);
    }
    if moving || matches!(mode, Some("--residency" | "--kernel-sweep" | "--checkpoint")) {
        let mut model: crate::rollout::Scene = serde_json::from_slice(&scene)?;
        model.validate()?;
        let fixture = model.moving_screen_fixture(serde_json::from_slice(&request)?, &field, mode == Some("--checkpoint"))?;
        if mode == Some("--residency") { return measure_residency(scene_path, &request, fixture, image); }
        if mode == Some("--checkpoint") { return measure_checkpoints(scene_path, &request, fixture, image, false); }
        field = serde_json::to_vec(&fixture)?;
    }
    let data = Dataset::load(&scene, &request, &field)?;
    let index = RoadIndex::new(&data.triangles).ok_or("invalid road geometry")?;
    let (grid, offsets, indices) = Grid::from_index(&index)?;
    let preimage_start = Instant::now();
    let _context = Context::open()?;
    unsafe { check(cuCtxSetLimit(0, 8192), "set rollout kernel stack limit")?; }
    let module = Module::load(&fs::read(image)?)?;
    observed_control_kernel(&module)?;
    let preview = data.config.preview_tracking;
    let kernel = rollout_kernel(&module, preview)?;
    let mut allocations = Vec::new();
    let host_batch = prepare_batch(&data, &grid, &offsets, &indices, None)?;
    let device_batch = prepare_batch(&data, &grid, &offsets, &indices, Some(&mut allocations))?;
    let input = DeviceBuffer::from_slice(&[device_batch])?;
    if mode == Some("--kernel-sweep") {
        return sweep_launches(&module, &input, data.profiles.len() * data.releases.len());
    }
    let setup_ms = preimage_start.elapsed().as_secs_f64() * 1000.;
    let workers = std::thread::available_parallelism().map_or(1, usize::from);
    let mut summaries = Vec::new();
    let mut unique_outcomes = Vec::new();
    let unique = data.profiles.len() * data.releases.len();
    let batches = [unique, 4 * unique, 16 * unique];
    let repeats = if moving { 3 } else { 9 };
    for &count in &batches[..if mode.is_some() { 1 } else { batches.len() }] {
        let mut expected = vec![Outcome::default(); count];
        let mut actual = expected.clone();
        let output = DeviceBuffer::allocate(size_of_val(actual.as_slice()))?;
        let cpu_ms = median_repeated_ms(repeats, || {
            let chunk_size = count.div_ceil(workers);
            std::thread::scope(|scope| {
                for (chunk, outcomes) in expected.chunks_mut(chunk_size).enumerate() {
                    let batch = &host_batch;
                    scope.spawn(move || {
                        for (i, outcome) in outcomes.iter_mut().enumerate() {
                                let case = chunk * chunk_size + i;
                                *outcome = unsafe {
                                    if preview { batch.run_case_with_tracking::<true>(case) } else { batch.run_case(case) }
                                };
                        }
                    });
                }
            });
            Ok(())
        })?;
        let gpu_ms = median_repeated_ms(repeats, || launch_kernel(kernel, input.address, output.address, count))?;
        let download_ms = median_ms(|| output.download(&mut actual))?;
        let mut largest_production_error_s: Option<f64> = None;
        let mut largest_gpu_error_s: f64 = 0.;
        let mut largest_end_position_error_m: f32 = 0.;
        let (mut mismatched_finishes, mut mismatched_gates, mut mismatched_tick) = (0, 0, 0);
        for (i, (cpu, gpu)) in expected.iter().zip(&actual).enumerate() {
            if let Some(reference) = data.times.get(i % unique) {
                let error = (cpu.time_s - reference).abs();
                largest_production_error_s = Some(largest_production_error_s.map_or(error, |old| old.max(error)));
            }
            if cpu.time_s > 0. && gpu.time_s > 0. {
                largest_gpu_error_s = largest_gpu_error_s.max((cpu.time_s - gpu.time_s).abs());
            }
            for axis in 0..3 {
                largest_end_position_error_m = largest_end_position_error_m.max((cpu.position[axis] - gpu.position[axis]).abs());
            }
            mismatched_finishes += usize::from((cpu.time_s > 0.) != (gpu.time_s > 0.));
            mismatched_gates += usize::from((cpu.gates, cpu.off_asphalt) != (gpu.gates, gpu.off_asphalt));
            mismatched_tick += usize::from(cpu.tick != gpu.tick);
            if count == unique && !moving {
                unique_outcomes.push(json!({
                    "profile": i / data.releases.len(), "release": i % data.releases.len(),
                    "cpu_finish_s": cpu.time_s, "gpu_finish_s": gpu.time_s,
                    "gpu_off_asphalt_tick": gpu.off_asphalt, "gpu_gates": gpu.gates,
                    "cpu_position": cpu.position, "gpu_position": gpu.position,
                }));
            }
        }
        summaries.push(json!({
            "cases": count, "cpu_ms": cpu_ms, "gpu_ms": gpu_ms, "readback_ms": download_ms,
            "max_cpu_to_production_s": largest_production_error_s, "max_gpu_to_cpu_s": largest_gpu_error_s,
            "max_end_position_component_error_m": largest_end_position_error_m,
            "mismatched_finishes": mismatched_finishes, "mismatched_gates": mismatched_gates,
            "mismatched_final_ticks": mismatched_tick,
        }));
    }
    println!("{}", serde_json::to_string_pretty(&json!({
        "unique_cases": unique, "setup_ms": setup_ms, "cpu_workers": workers, "batches": summaries,
        "outcomes": unique_outcomes, "moving_screen": moving,
    }))?);
    Ok(())
}
