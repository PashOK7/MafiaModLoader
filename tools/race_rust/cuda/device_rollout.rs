#[cfg_attr(not(target_arch = "nvptx64"), derive(Deserialize))]
#[repr(C)]
pub struct Settings {
    build_10: bool,
    keep_small: bool,
    rotation_centre: V3,
    chassis: Setup,
    engine: Power,
    wheels: [Wheel; WHEELS],
    mount64: [[f64; 3]; WHEELS],
    radius64: [f64; WHEELS],
    free64: [f64; WHEELS],
    driven: [bool; WHEELS],
    steered: [u8; WHEELS],
    rolling_ratio: f32,
    long_grip: f32,
    side_grip: f32,
    force_limit: f32,
    full_grip_sine: f32,
    steering: Steering,
    brakes: Option<Brakes>,
    secondary_controls: bool,
    #[serde(default)]
    wheel_spin: Option<[[f32; 2]; WHEELS]>,
    #[serde(default)]
    pub(crate) preview_tracking: bool,
    #[serde(default)]
    asphalt_only: bool,
    #[serde(default)]
    road_material_mask: Option<u64>,
}

struct Scene<'a> {
    settings: &'a Settings,
    curve: &'a [[f32; 2]],
    ratios: &'a [[f32; 2]],
    planes: &'a [[f32; 4]],
    triangles: &'a [Triangle],
    triangle_materials: &'a [u8],
    surfaces: &'a [Option<SurfaceMaterial>],
    material_side_reference: f32,
    road_index: Option<RoadIndex<'a>>,
}

impl core::ops::Deref for Scene<'_> {
    type Target = Settings;
    fn deref(&self) -> &Self::Target { self.settings }
}

struct Track<'a> {
    road: &'a [[f32; 5]],
    edges: &'a [[f32; 2]],
    wheels: [[f32; 2]; WHEELS],
    offset: f32,
    speed_offset: f32,
    shift_offset: f32,
    finish_index: Option<usize>,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Buffer {
    pub pointer: u64,
    pub len: usize,
}

impl Buffer {
    /// The buffer must point to initialized data on the processor reading it.
    unsafe fn read<T>(&self) -> &[T] {
        unsafe { core::slice::from_raw_parts(self.pointer as *const T, self.len) }
    }
}

#[repr(C)]
pub struct Batch {
    pub config: Buffer,
    pub curve: Buffer,
    pub ratios: Buffer,
    pub planes: Buffer,
    pub triangles: Buffer,
    pub offsets: Buffer,
    pub indices: Buffer,
    pub bounds: [i32; 4],
    pub road: Buffer,
    pub edges: Buffer,
    pub edits: Buffer,
    pub profiles: Buffer,
    pub releases: Buffer,
    pub gates: Buffer,
    pub shift_model: Buffer,
    pub wheels: [[f32; 2]; WHEELS],
    pub finish_index: usize,
    pub max_ticks: usize,
    pub triangle_materials: Buffer,
    pub surfaces: Buffer,
    pub material_side_reference: f32,
}

#[cfg_attr(not(target_arch = "nvptx64"), derive(Deserialize))]
pub struct Profile {
    #[cfg_attr(not(target_arch = "nvptx64"), serde(default))]
    road: VecOrUnused<[f32; 5]>,
    #[cfg_attr(not(target_arch = "nvptx64"), serde(default))]
    edges: VecOrUnused<[f32; 2]>,
    plan: VecOrUnused<RouteEdit>,
    launch: Option<Launch>,
    #[cfg_attr(not(target_arch = "nvptx64"), serde(default))]
    times_s: VecOrUnused<f64>,
}

#[cfg(not(target_arch = "nvptx64"))]
type VecOrUnused<T> = Vec<T>;
#[cfg(target_arch = "nvptx64")]
type VecOrUnused<T> = core::marker::PhantomData<T>;

#[repr(C)]
pub struct ProfileLayout {
    road_start: usize,
    road_count: usize,
    edit_start: usize,
    edit_count: usize,
    launch: Option<Launch>,
}

#[cfg_attr(not(target_arch = "nvptx64"), derive(Deserialize))]
pub struct Release {
    rng: [u32; WHEELS],
    state: Option<State>,
    initial_pedal: f32,
}

#[repr(C)]
#[cfg_attr(not(target_arch = "nvptx64"), derive(Deserialize))]
pub struct PreparedRelease {
    state: State,
    initial_pedal: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq)]
pub struct Outcome {
    pub time_s: f64,
    pub gates: u32,
    pub tick: u32,
    pub progress: f32,
    pub off_asphalt: u32,
    pub position: V3,
    pub(crate) tracking: super::fleet::TrackingError,
}

const CHECKPOINT_STRIDE: usize = 16;

#[repr(C)]
struct Checkpoint {
    state: State,
    memory: super::fleet::State,
    previous: [f32; 2],
    phase: f32,
    max_phase: f32,
    cursor: usize,
    coupling: f32,
    result: Outcome,
    split_s: f64,
}

#[repr(C)]
pub struct Prefix {
    pub count: usize,
    checkpoints: [core::mem::MaybeUninit<Checkpoint>; 12000 / CHECKPOINT_STRIDE + 1],
}

impl Prefix {
    fn record(&mut self, checkpoint: Checkpoint) {
        self.checkpoints[self.count].write(checkpoint);
        self.count += 1;
    }

    fn before(&self, phase: f32) -> Option<&Checkpoint> {
        let checkpoints = &self.checkpoints[..self.count];
        let count = checkpoints.partition_point(|checkpoint| unsafe { checkpoint.assume_init_ref() }.max_phase < phase);
        count.checked_sub(1).map(|index| unsafe { checkpoints[index].assume_init_ref() })
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct BranchOutcome {
    pub outcome: Outcome,
    pub skipped_ticks: u32,
}

#[repr(C)]
#[derive(Clone, Copy, PartialEq)]
pub struct GuardedOutcome {
    pub outcome: Outcome,
    pub wheel_minimum_m: [f32; WHEELS],
    pub split_s: f64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct ObservedSpeeds {
    pub(crate) split_m_s: f32,
    pub(crate) guard_m_s: f32,
}

impl Default for ObservedSpeeds {
    fn default() -> Self { Self { split_m_s: -1., guard_m_s: -1. } }
}

#[repr(C)]
pub(crate) struct JoinProbe {
    pub(crate) plane: Gate,
    pub(crate) preceding_gates: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct JoinMotion {
    pub(crate) position: [f32; 2],
    pub(crate) velocity: [f32; 2],
    pub(crate) speed_m_s: f32,
}

impl Default for JoinMotion {
    fn default() -> Self { Self { position: [0.; 2], velocity: [0.; 2], speed_m_s: -1. } }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct FlyingSpeedOutcome {
    pub result: GuardedOutcome,
    pub start_speed_m_s: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq)]
pub struct GateExit {
    pub position: [f32; 2],
    pub forward: [f32; 2],
    pub velocity: [f32; 2],
    pub yaw_rate: f32,
    pub gear: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct FlyingBranchOutcome {
    pub result: GuardedOutcome,
    pub skipped_ticks: u32,
}

impl Default for GuardedOutcome {
    fn default() -> Self {
        Self { outcome: Outcome::default(), wheel_minimum_m: [f32::INFINITY; WHEELS], split_s: -1. }
    }
}

struct ObservedPreview<'a> {
    driver: PreviewMemory,
    action: PreviewAction,
    transition: f32,
    trace: &'a mut [PreviewStep],
    speeds: Option<&'a mut ObservedSpeeds>,
    join: Option<(&'a JoinProbe, &'a mut JoinMotion)>,
}

impl Scene<'_> {
    fn drive<const MEASURE_WHEELS: bool, const FLYING: bool, const ADAPTIVE: bool>(&self, track: Track<'_>, edits: &[RouteEdit], launch: Option<Launch>,
             release: &PreparedRelease, gates: &[Gate], shift: &ShiftModel, horizon: usize,
             resume: Option<&Checkpoint>, mut capture: Option<&mut Prefix>,
             split_gate: u32, guarded: &mut GuardedOutcome, first_brake_tick: usize, tick_brake: &[f32],
             allowed_materials: u64, steering_flags: u32, start_speed: &mut f32, mut preview: Option<ObservedPreview<'_>>,
             exits: &mut [core::mem::MaybeUninit<GateExit>]) -> Outcome {
        let mut state = release.state.clone();
        let mut memory = track.start(state.position);
        if FLYING { memory.index = 0; }
        if ADAPTIVE { memory.raw_controls = steering_flags as i32; }
        memory.pedal = release.initial_pedal;
        let mut previous = [state.position[0], state.position[2]];
        let mut phase = super::fleet::fractional_index(track.road, memory.index, previous);
        let mut cursor = 0;
        let mut command_origin = 0;
        if let Some(observed) = &preview {
            memory.index = observed.driver.station as usize;
            memory.pedal = observed.driver.pedal;
            memory.ticks = observed.driver.command_tick as usize;
            phase = observed.driver.phase;
            cursor = edits.partition_point(|edit| edit.1 <= phase);
            command_origin = observed.driver.command_tick as usize;
        }
        let transition = preview.as_ref().map_or(0.75, |observed| observed.transition);
        let mut coupling = self.engine.clutch_target;
        let mut result = Outcome { time_s: -1., progress: phase, ..Outcome::default() };
        let mut max_phase = phase;
        if let Some(saved) = resume {
            state = saved.state.clone();
            memory = saved.memory;
            previous = saved.previous;
            phase = saved.phase;
            max_phase = saved.max_phase;
            cursor = saved.cursor;
            coupling = saved.coupling;
            result = saved.result;
            guarded.split_s = saved.split_s;
        }
        for tick in (result.tick as usize + 1)..=horizon {
            let command_tick = command_origin + tick - 1;
            if let Some(prefix) = capture.as_deref_mut().filter(|_| (tick - 1) % CHECKPOINT_STRIDE == 0) {
                prefix.record(Checkpoint {
                    state: state.clone(), memory, previous, phase, max_phase, cursor, coupling, result,
                    split_s: guarded.split_s,
                });
            }
            while edits.get(cursor).is_some_and(|edit| phase >= edit.1) { cursor += 1; }
            memory.line_bias = transition_value(edits, cursor, phase, transition, |edit| edit.7);
            let action = preview.as_ref().and_then(|observed| observed.action.at(tick - 1));
            if let Some(action) = action {
                memory.line_bias = (memory.line_bias + action.line_bias).clamp(-1., 1.);
            }
            let feedback = track.controls(&state, &self.steering, &mut memory, Some(shift), self.secondary_controls);
            phase = feedback.route_index;
            if capture.is_some() { max_phase = max_phase.max(phase); }
            while edits.get(cursor).is_some_and(|edit| phase >= edit.1) { cursor += 1; }
            let mut command = Command { ticks: 1, gas: feedback.gas, brake: feedback.brake, steer: feedback.steer,
                clutch: feedback.clutch, handbrake: false, gear: feedback.gear, line_bias: 0. };
            if let Some(edit) = edits.get(cursor).filter(|edit| phase >= edit.0) {
                let trim = transition_value(edits, cursor, phase, transition, |row| if row.2 >= 0. { row.5 } else { 0. });
                command.steer = (command.steer + trim).clamp(-1., 1.);
                if edit.2 >= 0. {
                    command.gas = edit.2;
                    command.brake = edit.3;
                    command.handbrake = edit.4;
                    command.clutch = edit.6;
                }
                if let Some(policy) = edit.9 {
                    policy.apply(&track.road, phase, &state, self, &mut command);
                }
                if let Some(target) = edit.8 {
                    target.apply(&mut command, shift, command_tick, &state);
                }
            }
            if let Some(launch) = launch { launch.apply(tick - 1, &mut command); }
            if let Some(action) = action {
                action.apply(&mut command);
                action.apply_gear(&mut command, shift, command_tick, &state);
            }
            if let Some(pressure) = (tick - 1).checked_sub(first_brake_tick).and_then(|index| tick_brake.get(index)) {
                command.brake = *pressure;
            }
            feedback.guard_pedals(&mut command.gas, &mut command.brake);
            if command.gear == super::fleet::AUTO_GEAR_AFTER_PEDALS {
                command.gear = super::fleet::physical_gear(shift, state.speed, (state.rpm / 60.) as f32,
                    state.clutch, state.selected as i32, state.gear as i32, command_tick,
                    command.gas, command.brake, command.handbrake);
            }
            let steer = if self.secondary_controls {
                super::fleet::analog_steer(command.steer, self.steering.linearity)
            } else { command.steer };
            let target = self.clutch_limit(command.clutch);
            let slew = DT * self.engine.clutch_release;
            coupling = if self.secondary_controls { target } else { coupling + (target - coupling).clamp(-slew, slew) };
            let gear = (command.gear > 0 && command.gear as usize != state.selected).then_some(command.gear as usize);
            let entry_speed = state.speed;
            let entry_velocity = state.velocity;
            self.step(&mut state, steer, gear, Some((&command, coupling)));
            let [x, _, z] = state.position;
            let here = super::fleet::fractional_index(track.road, memory.index, [x, z]);
            result.tick = tick as u32;
            result.progress = result.progress.max(here);
            if let Some(observed) = &mut preview {
                if let Some(step) = observed.trace.get_mut(tick - 1) {
                    *step = PreviewStep { xyz: state.position, speed: state.speed,
                        controls: [steer, command.gas, command.brake, command.clutch], selected_gear: state.selected as u32 };
                }
            }
            let finite_pose = x.is_finite() && z.is_finite();
            if shift.longitudinal.service_ramp > 0. && finite_pose {
                result.tracking.observe(track.road, track.edges, &track.wheels, &memory, previous, [x, z]);
            }
            let off_asphalt = !finite_pose || self.left_paved_route(&state.contacts)
                || allowed_materials != 0 && Scene::outside_road_materials(&state.contacts, allowed_materials);
            // The foreground guard measures clearance on the failing step too.
            if MEASURE_WHEELS && (!off_asphalt || preview.is_some() && finite_pose) {
                let (_, clearance) = track.wheel_snapshot(memory.index, &state);
                for (minimum, [left, right]) in guarded.wheel_minimum_m.iter_mut().zip(clearance) {
                    *minimum = minimum.min(left.min(right));
                }
            }
            if off_asphalt {
                result.off_asphalt = tick as u32;
                break;
            }
            if let Some((probe, motion)) = preview.as_mut().and_then(|row| row.join.as_mut())
                && motion.speed_m_s < 0. && result.gates == probe.preceding_gates
                && let Some(fraction) = probe.plane.crossing(previous, [x, z]) {
                let mix = |a: f32, b: f32| (f64::from(a) + fraction * (f64::from(b) - f64::from(a))) as f32;
                **motion = JoinMotion {
                    position: [mix(previous[0], x), mix(previous[1], z)],
                    velocity: [mix(entry_velocity[0], state.velocity[0]), mix(entry_velocity[2], state.velocity[2])],
                    speed_m_s: mix(entry_speed, state.speed),
                };
            }
            if let Some(fraction) = gates[result.gates as usize].crossing(previous, [x, z]) {
                if let Some(exit) = exits.get_mut(result.gates as usize) {
                    let [fx, _, fz] = state.axes[2];
                    let [vx, _, vz] = state.velocity;
                    exit.write(GateExit { position: [x, z], forward: [fx, fz], velocity: [vx, vz],
                        yaw_rate: state.angular[1], gear: state.gear as u32 });
                }
                result.gates += 1;
                let finished = result.gates as usize == gates.len();
                if (result.gates == split_gate || finished)
                    && let Some(speeds) = preview.as_mut().and_then(|row| row.speeds.as_deref_mut()) {
                    let crossing_speed = (f64::from(entry_speed)
                        + fraction * (f64::from(state.speed) - f64::from(entry_speed))) as f32;
                    if result.gates == split_gate { speeds.split_m_s = crossing_speed; }
                    if finished { speeds.guard_m_s = crossing_speed; }
                }
                if (MEASURE_WHEELS || FLYING) && result.gates == split_gate {
                    guarded.split_s = (tick as f64 - 1. + fraction) * STEP;
                    if FLYING {
                        *start_speed = (f64::from(entry_speed)
                            + fraction * (f64::from(state.speed) - f64::from(entry_speed))) as f32;
                    }
                }
                if finished {
                    result.time_s = (tick as f64 - 1. + fraction) * STEP;
                    break;
                }
            }
            previous = [x, z];
        }
        result.position = state.position;
        result
    }
}

impl Batch {
    /// Every buffer must be installed and all indices must be in bounds.
    pub unsafe fn run_case(&self, case: usize) -> Outcome {
        unsafe { self.run_case_with_tracking::<false>(case) }
    }

    pub unsafe fn run_case_with_tracking<const PREVIEW: bool>(&self, case: usize) -> Outcome {
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(case) };
        let allowed = if PREVIEW && scene.asphalt_only { scene.road_material_mask.unwrap_or(1 << 1) } else { 0 };
        scene.drive::<false, false, PREVIEW>(track, plan, launch, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, None,
                    0, &mut GuardedOutcome::default(), 0, &[], allowed, super::fleet::PREVIEW_TRACKING as u32, &mut 0., None, &mut [])
    }

    pub unsafe fn run_guarded(&self, case: usize, split_gate: u32) -> GuardedOutcome {
        unsafe { self.run_guarded_with_tracking::<false>(case, split_gate) }
    }

    pub unsafe fn run_guarded_with_tracking<const PREVIEW: bool>(&self, case: usize, split_gate: u32) -> GuardedOutcome {
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(case) };
        let allowed = if PREVIEW && scene.asphalt_only { scene.road_material_mask.unwrap_or(1 << 1) } else { 0 };
        let mut result = GuardedOutcome::default();
        result.outcome = scene.drive::<true, false, PREVIEW>(track, plan, launch, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, None,
                    split_gate, &mut result, 0, &[], allowed, super::fleet::PREVIEW_TRACKING as u32, &mut 0., None, &mut []);
        result
    }

    pub(crate) unsafe fn run_observed_preview(
        &self, case: usize, driver: PreviewMemory, action: PreviewAction, transition: f32, trace: &mut [PreviewStep],
        split_gate: u32, speeds: Option<&mut ObservedSpeeds>, join: Option<(&JoinProbe, &mut JoinMotion)>,
    ) -> GuardedOutcome {
        let (scene, track, plan, _, release) = unsafe { self.case_inputs(case) };
        let mut result = GuardedOutcome::default();
        let preview = ObservedPreview { driver, action, transition, trace, speeds, join };
        result.outcome = scene.drive::<true, false, true>(track, plan, None, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, None,
                    split_gate, &mut result, 0, &[], scene.road_material_mask.unwrap_or(1 << 1),
                    super::fleet::PREVIEW_TRACKING as u32, &mut 0., Some(preview), &mut []);
        result
    }

    pub unsafe fn run_flying(&self, case: usize, start_gate: u32) -> GuardedOutcome {
        unsafe { self.run_flying_with_brake(case, start_gate, 0, &[], 1 << 1) }
    }

    pub unsafe fn run_flying_with_brake(&self, case: usize, start_gate: u32, first_tick: usize,
                                       pressures: &[f32], allowed_materials: u64) -> GuardedOutcome {
        unsafe { self.run_flying_with_speed(case, start_gate, first_tick, pressures, allowed_materials) }.result
    }

    pub unsafe fn run_flying_with_speed(&self, case: usize, start_gate: u32, first_tick: usize,
                                       pressures: &[f32], allowed_materials: u64) -> FlyingSpeedOutcome {
        unsafe { self.run_flying_control::<false>(case, start_gate, first_tick, pressures, allowed_materials, 0, &mut []) }
    }

    pub unsafe fn run_flying_adaptive(&self, case: usize, start_gate: u32, allowed_materials: u64, steering_from: u32) -> FlyingSpeedOutcome {
        let flags = super::fleet::mml_fleet_adaptive_steering_flags(steering_from) as u32;
        unsafe { self.run_flying_configured(case, start_gate, allowed_materials, flags) }
    }

    pub unsafe fn run_flying_configured(&self, case: usize, start_gate: u32, allowed_materials: u64, flags: u32) -> FlyingSpeedOutcome {
        unsafe { self.run_flying_control::<true>(case, start_gate, 0, &[], allowed_materials, flags, &mut []) }
    }

    pub unsafe fn run_flying_with_exits(&self, case: usize, start_gate: u32, materials: u64, flags: u32,
                                        exits: &mut [core::mem::MaybeUninit<GateExit>]) -> FlyingSpeedOutcome {
        if flags == u32::MAX {
            unsafe { self.run_flying_control::<false>(case, start_gate, 0, &[], materials, 0, exits) }
        } else {
            unsafe { self.run_flying_control::<true>(case, start_gate, 0, &[], materials, flags, exits) }
        }
    }

    unsafe fn run_flying_control<const ADAPTIVE: bool>(&self, case: usize, start_gate: u32, first_tick: usize,
                                                      pressures: &[f32], allowed_materials: u64, steering_flags: u32,
                                                      exits: &mut [core::mem::MaybeUninit<GateExit>]) -> FlyingSpeedOutcome {
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(case) };
        let mut result = GuardedOutcome::default();
        let mut start_speed_m_s = 0.;
        result.outcome = scene.drive::<false, true, ADAPTIVE>(track, plan, launch, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, None,
                    start_gate, &mut result, first_tick, pressures, allowed_materials, steering_flags, &mut start_speed_m_s, None, exits);
        FlyingSpeedOutcome { result, start_speed_m_s }
    }

    pub unsafe fn capture_flying_prefix(&self, prefix: &mut Prefix, start_gate: u32, allowed: u64) {
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(0) };
        scene.drive::<false, true, false>(track, plan, launch, release, unsafe { self.gates.read() },
            &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, Some(prefix),
            start_gate, &mut GuardedOutcome::default(), 0, &[], allowed, 0, &mut 0., None, &mut []);
    }

    pub unsafe fn run_flying_branch(&self, case: usize, prefix: &Prefix, start_gate: u32, allowed: u64) -> FlyingBranchOutcome {
        let (_, base, anchor, anchor_launch, _) = unsafe { self.case_inputs(0) };
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(case) };
        let resume = if track.road.as_ptr() == base.road.as_ptr() && track.edges.as_ptr() == base.edges.as_ptr()
            && track.road.len() == base.road.len() && launch.is_none() && anchor_launch.is_none() {
            prefix.before(policy_boundary(anchor, plan))
        } else { None };
        let mut result = GuardedOutcome::default();
        let skipped_ticks = resume.map_or(0, |checkpoint| checkpoint.result.tick);
        result.outcome = scene.drive::<false, true, false>(track, plan, launch, release, unsafe { self.gates.read() },
            &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, resume, None,
            start_gate, &mut result, 0, &[], allowed, 0, &mut 0., None, &mut []);
        FlyingBranchOutcome { result, skipped_ticks }
    }

    pub unsafe fn capture_prefix(&self, prefix: &mut Prefix) {
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(0) };
        scene.drive::<false, false, false>(track, plan, launch, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, Some(prefix),
                    0, &mut GuardedOutcome::default(), 0, &[], 0, 0, &mut 0., None, &mut []);
    }

    pub unsafe fn run_branch(&self, case: usize, prefix: &Prefix) -> BranchOutcome {
        unsafe { self.run_standing_branch::<false>(case, prefix) }
    }

    pub unsafe fn capture_standing_prefix<const PREVIEW: bool>(&self, release_index: usize, prefix: &mut Prefix) {
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(release_index) };
        let allowed = if PREVIEW && scene.asphalt_only { scene.road_material_mask.unwrap_or(1 << 1) } else { 0 };
        scene.drive::<false, false, PREVIEW>(track, plan, launch, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, None, Some(prefix),
                    0, &mut GuardedOutcome::default(), 0, &[], allowed, super::fleet::PREVIEW_TRACKING as u32, &mut 0., None, &mut []);
    }

    pub unsafe fn run_standing_branch<const PREVIEW: bool>(&self, case: usize, prefix: &Prefix) -> BranchOutcome {
        let release_count = self.releases.len;
        let (_, base, anchor, anchor_launch, _) = unsafe { self.case_inputs(case % release_count) };
        let (scene, track, plan, launch, release) = unsafe { self.case_inputs(case + release_count) };
        let same_launch = match (anchor_launch, launch) {
            (None, None) => true,
            (Some(a), Some(b)) => a.hold_ticks == b.hold_ticks && a.release_ticks == b.release_ticks
                && [a.gas.to_bits(), a.hold_clutch.to_bits(), a.release_clutch.to_bits()]
                    == [b.gas.to_bits(), b.hold_clutch.to_bits(), b.release_clutch.to_bits()],
            _ => false,
        };
        let resume = if same_launch && core::ptr::eq(track.road, base.road) && core::ptr::eq(track.edges, base.edges) {
            prefix.before(policy_boundary(anchor, plan))
        } else { None };
        let skipped_ticks = resume.map_or(0, |checkpoint| checkpoint.result.tick);
        let allowed = if PREVIEW && scene.asphalt_only { scene.road_material_mask.unwrap_or(1 << 1) } else { 0 };
        let outcome = scene.drive::<false, false, PREVIEW>(track, plan, launch, release, unsafe { self.gates.read() },
                    &unsafe { self.shift_model.read::<ShiftModel>() }[0], self.max_ticks, resume, None,
                    0, &mut GuardedOutcome::default(), 0, &[], allowed, super::fleet::PREVIEW_TRACKING as u32, &mut 0., None, &mut []);
        BranchOutcome { outcome, skipped_ticks }
    }

    unsafe fn case_inputs(&self, case: usize) -> (Scene<'_>, Track<'_>, &[RouteEdit], Option<Launch>, &PreparedRelease) {
        let settings: &[Settings] = unsafe { self.config.read() };
        let road: &[[f32; 5]] = unsafe { self.road.read() };
        let edges: &[[f32; 2]] = unsafe { self.edges.read() };
        let edits: &[RouteEdit] = unsafe { self.edits.read() };
        let profiles: &[ProfileLayout] = unsafe { self.profiles.read() };
        let releases: &[PreparedRelease] = unsafe { self.releases.read() };
        let profile = &profiles[case / releases.len() % profiles.len()];
        let release = &releases[case % releases.len()];
        let stations = profile.road_start..profile.road_start + profile.road_count;
        let track = Track { road: &road[stations.clone()], edges: &edges[stations], wheels: self.wheels,
                            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(self.finish_index) };
        let scene = Scene {
            settings: &settings[0], curve: unsafe { self.curve.read() }, ratios: unsafe { self.ratios.read() },
            planes: unsafe { self.planes.read() }, triangles: unsafe { self.triangles.read() },
            triangle_materials: unsafe { self.triangle_materials.read() },
            surfaces: unsafe { self.surfaces.read() }, material_side_reference: self.material_side_reference,
            road_index: Some(RoadIndex { bounds: self.bounds, offsets: unsafe { self.offsets.read() },
                                        indices: unsafe { self.indices.read() } }),
        };
        (scene, track, &edits[profile.edit_start..profile.edit_start + profile.edit_count], profile.launch, release)
    }
}

#[cfg(not(target_arch = "nvptx64"))]
pub mod host {
    use super::*;

    #[derive(Deserialize)]
    struct SceneInput {
        #[serde(flatten)]
        config: Settings,
        curve: Vec<[f32; 2]>,
        ratios: Vec<[f32; 2]>,
        planes: Vec<[f32; 4]>,
        triangles: Vec<Triangle>,
        #[serde(default)]
        triangle_materials: Vec<u8>,
        #[serde(default)]
        surfaces: Vec<Option<SurfaceMaterial>>,
        #[serde(default = "unit_grip")]
        material_side_reference: f32,
        initial: State,
    }

    #[derive(Deserialize)]
    struct Request {
        geometry: Geometry,
        gates: Vec<Gate>,
        shift_model: ShiftModel,
        max_ticks: usize,
        wheel_streams: Vec<[u32; WHEELS]>,
        #[serde(default)]
        additional_releases: Vec<Release>,
        finish_index: Option<usize>,
    }

    #[derive(Deserialize)]
    struct Geometry {
        road: Vec<[f64; 5]>,
        wheels: [[f32; 2]; WHEELS],
    }

    #[derive(Deserialize)]
    struct Field {
        entrants: Vec<Profile>,
        #[serde(default)]
        shared_road: Vec<[f32; 5]>,
        #[serde(default)]
        shared_edges: Vec<[f32; 2]>,
        #[serde(default)]
        first_release: bool,
    }

    pub struct Dataset {
        pub config: Settings,
        pub curve: Vec<[f32; 2]>,
        pub ratios: Vec<[f32; 2]>,
        pub planes: Vec<[f32; 4]>,
        pub triangles: Vec<Triangle>,
        pub triangle_materials: Vec<u8>,
        pub(crate) surfaces: Vec<Option<SurfaceMaterial>>,
        pub material_side_reference: f32,
        pub road: Vec<[f32; 5]>,
        pub edges: Vec<[f32; 2]>,
        pub edits: Vec<RouteEdit>,
        pub profiles: Vec<ProfileLayout>,
        pub releases: Vec<PreparedRelease>,
        pub gates: Vec<Gate>,
        pub shift_model: ShiftModel,
        pub wheels: [[f32; 2]; WHEELS],
        pub finish_index: usize,
        pub max_ticks: usize,
        pub times: Vec<f64>,
        road_count: usize,
        first_release: bool,
    }

    impl Dataset {
        pub fn profiles_on_base_geometry(&self) -> usize {
            self.profiles.iter().filter(|profile| profile.road_start == 0).count()
        }

        pub fn lateral_grip(&self) -> f32 { self.config.side_grip }

        pub fn replace_lateral_grip(&mut self, grip: f32) -> f32 {
            core::mem::replace(&mut self.config.side_grip, grip)
        }

        pub fn load(scene: &[u8], request: &[u8], field: &[u8]) -> Result<Self, Box<dyn std::error::Error>> {
            let field: Field = serde_json::from_slice(field)?;
            let mut data = Self::load_static(scene, request, field.first_release)?;
            data.apply_field(field)?;
            Ok(data)
        }

        pub fn load_static(scene: &[u8], request: &[u8], first_release: bool) -> Result<Self, Box<dyn std::error::Error>> {
            let SceneInput { config, curve, ratios, planes, triangles, initial,
                triangle_materials, surfaces, material_side_reference } = serde_json::from_slice(scene)?;
            let Request { geometry, gates, shift_model, max_ticks, wheel_streams, additional_releases, finish_index } =
                serde_json::from_slice(request)?;
            if config.brakes.is_none() || gates.is_empty() || (wheel_streams.is_empty() && additional_releases.is_empty())
                || geometry.road.len() < 2 || max_ticks == 0 || max_ticks > 12000 ||
                finish_index.is_some_and(|index| index >= geometry.road.len()) ||
                planes.len() != triangles.len()
                || (!triangle_materials.is_empty() && (triangle_materials.len() != triangles.len()
                    || !material_side_reference.is_finite() || material_side_reference <= 0.
                    || triangle_materials.iter().any(|&m| surfaces.get(usize::from(m)).is_none_or(Option::is_none)))) {
                return Err("expected a calibrated cold racing field".into());
            }
            let [x, z] = gates.last().unwrap().centre_xz;
            let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
            let finish_index = finish_index.unwrap_or_else(|| geometry.road.iter().enumerate().min_by(|(_, a), (_, b)| {
                distance(a).total_cmp(&distance(b))
            }).unwrap().0);
            let mut releases: Vec<_> = wheel_streams.into_iter().map(|rng| Release { state: None, rng, initial_pedal: 0. })
                .chain(additional_releases).map(|release| {
                    let mut state = release.state.unwrap_or_else(|| initial.clone());
                    state.roughness.rng = release.rng;
                    PreparedRelease { state, initial_pedal: release.initial_pedal }
                }).collect();
            if first_release { releases.truncate(1); }
            Ok(Self {
                config, curve, ratios, planes, triangles, releases, gates, shift_model,
                triangle_materials, surfaces, material_side_reference,
                wheels: geometry.wheels, finish_index, max_ticks,
                road: Vec::new(), edges: Vec::new(), edits: Vec::new(), profiles: Vec::new(), times: Vec::new(),
                road_count: geometry.road.len(), first_release,
            })
        }

        pub fn update_field(&mut self, field: &[u8]) -> Result<bool, Box<dyn std::error::Error>> {
            self.apply_field(serde_json::from_slice(field)?)
        }

        pub fn update_trials<'a, T: Serialize + ?Sized + 'a>(
            &mut self,
            base: (&[[f32; 5]], &[[f32; 2]]),
            trials: impl IntoIterator<Item = (&'a [[f32; 5]], &'a [[f32; 2]], &'a T)>,
            launch: &impl Serialize,
        ) -> Result<bool, Box<dyn std::error::Error>> {
            let launch = serde_json::from_slice(&serde_json::to_vec(launch)?)?;
            let mut road = base.0.to_vec();
            let mut edges = base.1.to_vec();
            self.edits.clear();
            self.profiles.clear();
            self.times.clear();
            for (trial_road, trial_edges, plan) in trials {
                if trial_road.len() != self.road_count || trial_edges.len() != self.road_count {
                    return Err("trial dimensions do not match the request".into());
                }
                let plan: Vec<RouteEdit> = serde_json::from_slice(&serde_json::to_vec(plan)?)?;
                let road_start = if same_floats(base.0, trial_road) && same_floats(base.1, trial_edges) {
                    0
                } else {
                    let start = road.len();
                    road.extend_from_slice(trial_road);
                    edges.extend_from_slice(trial_edges);
                    start
                };
                self.profiles.push(ProfileLayout { road_start, road_count: self.road_count,
                    edit_start: self.edits.len(), edit_count: plan.len(), launch });
                self.edits.extend(plan);
            }
            Ok(self.replace_geometry(road, edges))
        }

        fn apply_field(&mut self, field: Field) -> Result<bool, Box<dyn std::error::Error>> {
            let Field { entrants, shared_road, shared_edges, first_release } = field;
            if entrants.is_empty() || first_release != self.first_release {
                return Err("expected candidates for the loaded releases".into());
            }
            let (mut road, mut edges) = (shared_road, shared_edges);
            let shared = !road.is_empty();
            if shared && (road.len() != self.road_count || edges.len() != road.len()) {
                return Err("shared profile dimensions do not match the request".into());
            }
            if entrants.iter().any(|profile| {
                (!shared && (profile.road.len() != self.road_count || profile.edges.len() != profile.road.len()))
                    || (!first_release && !profile.times_s.is_empty() && profile.times_s.len() != self.releases.len())
            }) {
                return Err("profile dimensions do not match the request".into());
            }
            self.edits.clear();
            self.profiles.clear();
            self.times.clear();
            for profile in entrants {
                self.profiles.push(ProfileLayout { road_start: if shared { 0 } else { road.len() },
                    road_count: self.road_count,
                    edit_start: self.edits.len(), edit_count: profile.plan.len(), launch: profile.launch });
                if !shared {
                    road.extend(profile.road);
                    edges.extend(profile.edges);
                }
                self.edits.extend(profile.plan);
                self.times.extend(profile.times_s);
            }
            Ok(self.replace_geometry(road, edges))
        }

        fn replace_geometry(&mut self, road: Vec<[f32; 5]>, edges: Vec<[f32; 2]>) -> bool {
            let changed = !same_floats(&self.road, &road) || !same_floats(&self.edges, &edges);
            self.road = road;
            self.edges = edges;
            changed
        }
    }

    fn same_floats<const N: usize>(a: &[[f32; N]], b: &[[f32; N]]) -> bool {
        a.len() == b.len() && a.iter().flatten().zip(b.iter().flatten()).all(|(a, b)| a.to_bits() == b.to_bits())
    }
}
