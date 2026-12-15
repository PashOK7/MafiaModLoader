//! Standalone dry-asphalt Bolt rollout. The capture format does not contain Python objects.
use crate::contacts::{RoadIndex, Triangle, tyre_with_brakes};
use crate::impulse::{Setup, Wheels, apply};
use crate::native_search::{Command, StraightFinish};
use crate::pose::{Axes, V3, ZERO, add, advance, scale, sub};
use crate::power::{Power, finish, prepare_with_pedal};
use crate::suspension::{Airborne, Previous, Wheel};
use serde::{Deserialize, Serialize};
use std::io::{self, Write};
use std::sync::{Arc, Mutex, OnceLock, mpsc};
use std::time::{Duration, Instant};

#[path = "cold_screen.rs"]
mod cold_screen;
pub use cold_screen::BudgetedColdRoute;
#[path = "aggressive.rs"]
mod aggressive;
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[path = "flying_search.rs"]
mod flying_search;
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub use flying_search::{FlyingAlternative, FlyingReleaseRepair, FlyingRibbon, FlyingSearchReport};
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[path = "joint_search.rs"]
mod joint_search;
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
pub use joint_search::JointSearchReport;
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[path = "rollout/confirmation_audit.rs"]
pub(crate) mod confirmation_audit;
#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[path = "tick_brake_search.rs"]
mod tick_brake_search;

const STEP: f64 = 0.016;
const DT: f32 = STEP as f32;
const WHEELS: usize = 4;

#[derive(Deserialize)]
pub struct Steering {
    top: f32,
    low: f32,
    high: f32,
    turn_low: f32,
    return_low: f32,
    turn_high: f32,
    return_high: f32,
    direct: bool,
    linearity: f32,
    split: f32,
}

impl Steering {
    fn fraction(&self, speed: f32) -> f32 {
        (1.0 - speed / self.top).max(0.0)
    }

    fn update(&self, angle: f32, mut command: f32, entry: f32, speed: f32) -> f32 {
        let lock = (self.low - self.high) * self.fraction(entry) + self.high;
        if self.direct {
            let magnitude = command.abs();
            command *= (1.0 - magnitude) * self.linearity + magnitude;
        }
        let target = command * lock;
        if self.direct {
            return target;
        }
        let returning = angle * target < 0.0 || target.abs() < angle.abs();
        let (low, high) = if returning {
            (self.return_low, self.return_high)
        } else {
            (self.turn_low, self.turn_high)
        };
        let travel = ((low - high) * self.fraction(speed) + high) * DT;
        let delta = target - angle;
        if delta.abs() <= travel {
            target
        } else {
            angle + travel.copysign(delta)
        }
    }
}

#[derive(Clone, Deserialize, Serialize)]
struct Contacts {
    ground: [V3; WHEELS],
    hubs: [V3; WHEELS],
    normals: [V3; WHEELS],
    rolling: [V3; WHEELS],
    velocity: [V3; WHEELS],
    travel: [V3; WHEELS],
    length: [f32; WHEELS],
    load: [f32; WHEELS],
    offset: [f32; WHEELS],
    #[serde(default = "initial_asphalt")]
    material: [u8; WHEELS],
}

fn initial_asphalt() -> [u8; WHEELS] { [1; WHEELS] }

#[repr(C)]
#[derive(Clone, Copy, Deserialize)]
struct SurfaceTyre {
    rolling: f32,
    longitudinal: f32,
    lateral: f32,
    force_cap: f32,
    full_grip: f32,
    locked: f32,
    #[serde(default)]
    spin_loss: [f32; 2],
}

#[repr(C)]
#[derive(Clone, Copy, Deserialize)]
pub(crate) struct SurfaceMaterial {
    tyres: [SurfaceTyre; WHEELS],
    // Minimum and maximum flat and bump distances, then bump amplitude.
    roughness: [f32; 5],
}

fn unit_grip() -> f32 { 1. }

#[derive(Clone, Deserialize, Serialize)]
struct Roughness {
    flat: [f32; WHEELS],
    bump: [f32; WHEELS],
    pending: [f32; WHEELS],
    travel: [f32; WHEELS],
    #[serde(default)]
    rng: [u32; WHEELS],
}

impl Roughness {
    fn draw(&mut self, i: usize, modulus: u32) -> f64 {
        self.rng[i] = self.rng[i].wrapping_mul(0x343fd).wrapping_add(0x269ec3);
        f64::from(((self.rng[i] >> 16) & 0x7fff) % modulus)
    }

    fn advance(&mut self, offsets: &mut [f32; WHEELS], distance: f32, material: [u8; WHEELS],
               surfaces: &[Option<SurfaceMaterial>]) {
        for (i, offset) in offsets.iter_mut().enumerate() {
            let known = self.flat[i].is_finite();
            let travelled = self.travel[i] + distance;
            let length = self.flat[i] + self.bump[i];
            let expired = known && travelled > length;
            let cycles = if expired && length > 0.0 {
                travelled / length
            } else {
                0.0
            };
            let wrapped = travelled - cycles.floor() * if expired { length } else { 0.0 };
            let bumped = if expired {
                length > 0.0 && wrapped >= self.flat[i]
            } else {
                travelled >= self.flat[i]
            };
            *offset = if known && bumped {
                self.pending[i]
            } else if known && !expired {
                *offset
            } else {
                0.0
            };
            self.travel[i] = if known && !expired { travelled } else { 0.0 };
            if expired || !known {
                if let Some(surface) = surfaces.get(usize::from(material[i])).and_then(Option::as_ref) {
                    let [flat_lo, flat_hi, bump_lo, bump_hi, amplitude] = surface.roughness;
                    let percent = f64::from(0.01_f32);
                    self.flat[i] = (f64::from(flat_lo) + f64::from(flat_hi - flat_lo) * (self.draw(i, 100) * percent)) as f32;
                    self.bump[i] = (f64::from(bump_lo) + f64::from(bump_hi - bump_lo) * (self.draw(i, 100) * percent)) as f32;
                    let raw = f64::from(amplitude) * ((self.draw(i, 200) - 100.) * percent);
                    self.pending[i] = raw.abs().max(f64::from(amplitude * 0.5))
                        .copysign(if raw == 0. { -1. } else { raw }) as f32;
                    continue;
                }
                self.flat[i] = (5.0 + 0.03 * self.draw(i, 100)) as f32;
                self.bump[i] = (0.3 + 0.077 * self.draw(i, 100)) as f32;
                let raw = 0.00012 * (self.draw(i, 200) - 100.0);
                self.pending[i] =
                    raw.abs()
                        .max(0.006)
                        .copysign(if raw == 0.0 { -1.0 } else { raw }) as f32;
            }
        }
    }
}

#[derive(Clone, Deserialize, Serialize)]
pub(crate) struct State {
    position: V3,
    centre: V3,
    axes: Axes,
    velocity: V3,
    angular: V3,
    steer: f32,
    speed: f32,
    #[serde(default)]
    previous_speed: Option<f32>,
    rpm: f64,
    gear: usize,
    selected: usize,
    clutch: f32,
    launching: bool,
    #[serde(default = "manual_gearbox_flags")]
    gearbox_flags: u32,
    latch: f32,
    wait: f64,
    lug: f64,
    brake: f64,
    #[serde(default)]
    parking_ramp: f32,
    #[serde(default)]
    wheel_locked: [bool; WHEELS],
    #[serde(default)]
    wheel_spinning: [bool; WHEELS],
    #[serde(default)]
    wheel_spin_ramp: [f32; WHEELS],
    #[serde(default)]
    wheel_bottomed: Option<[bool; WHEELS]>,
    contacts: Contacts,
    roughness: Roughness,
}

fn manual_gearbox_flags() -> u32 { 0x20 }

#[derive(Deserialize)]
struct Brakes {
    max_force: [f32; WHEELS],
    parking_wheels: [bool; WHEELS],
    parking_force: f32,
    parking_ramp: f32,
    service_ramp: f32,
    #[serde(default)]
    clutch_linearity: Option<f32>,
    #[serde(default)]
    launch_rearm_rps: Option<f32>,
    #[serde(default)]
    drive_cap_gear: Option<i32>,
    #[serde(default)]
    locked_grip: Option<[f32; WHEELS]>,
}

impl State {
    fn from_native_words(words: &[u32; 171], rng: [u32; WHEELS], spin_ramps: [f32; WHEELS], brakes: &Brakes, previous_brake: f32) -> Self {
        let f = |i: usize| f32::from_bits(words[i]);
        let vector = |i| [f(i), f(i + 1), f(i + 2)];
        let wheel = |i| 35 + 34 * i;
        let points = |offset| std::array::from_fn(|i| vector(wheel(i) + offset));
        let values = |offset| std::array::from_fn(|i| f(wheel(i) + offset));
        let flags = |i| words[wheel(i) + 24];
        Self {
            position: vector(0), velocity: vector(3), angular: vector(6), centre: vector(9),
            axes: [vector(15), vector(18), vector(12)],
            speed: f(21), previous_speed: None, rpm: f64::from(f(22)) * 60., steer: f(23),
            gear: words[27] as usize, selected: words[26] as usize,
            clutch: f(28), launching: words[30] & 4 != 0, gearbox_flags: words[30], latch: f(29).max(0.),
            wait: 0., lug: 0.,
            brake: if previous_brake > 0. {
                (f64::from(f(33)) / f64::from(previous_brake)).clamp(0., 1.) * f64::from(brakes.service_ramp)
            } else { 0. },
            parking_ramp: ((f64::from(f(34)) / f64::from(brakes.parking_force)).clamp(0., 1.) * f64::from(brakes.parking_ramp)) as f32,
            wheel_locked: std::array::from_fn(|i| flags(i) & 0x120 != 0),
            wheel_spinning: std::array::from_fn(|i| flags(i) & 0x80 != 0),
            wheel_spin_ramp: spin_ramps,
            wheel_bottomed: Some(std::array::from_fn(|i| flags(i) & 0x40 != 0)),
            contacts: Contacts {
                hubs: points(0), ground: points(3), normals: points(9), velocity: points(12),
                rolling: points(15), travel: points(18), load: values(21), length: values(22), offset: values(27),
                material: std::array::from_fn(|i| words[wheel(i) + 23] as u8),
            },
            roughness: Roughness { flat: values(25), bump: values(26), pending: values(28), travel: values(29), rng },
        }
    }
}

pub fn native_wheel_contacts(words: &[u32; 171]) -> [Option<V3>; WHEELS] {
    std::array::from_fn(|wheel| {
        let base = 35 + 34 * wheel;
        (words[base + 24] & 8 != 0 && f32::from_bits(words[base + 21]) > 0.).then(|| {
            std::array::from_fn(|axis| f32::from_bits(words[base + 3 + axis]))
        }).filter(|point| point.iter().all(|v| v.is_finite()))
    })
}

#[derive(Deserialize)]
pub struct NativeRouteObservation {
    pub tick: u32,
    pub phase: f32,
    pub speed_m_s: f32,
    pub words: Vec<u32>,
    rng: [u32; WHEELS],
    wheel_spin_ramps: [f32; WHEELS],
    previous_speed: Option<f32>,
    station: u32,
    pedal: f32,
    previous_brake: f32,
}

#[derive(Clone, Deserialize)]
struct Track {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    wheels: [[f32; 2]; WHEELS],
    offset: f32,
    #[serde(default)]
    speed_offset: f32,
    #[serde(default)]
    shift_offset: f32,
    finish_index: Option<usize>,
}

impl Track {
    fn wheel_clearance(&self, hint: usize, [x, _, z]: V3) -> [f32; 2] {
        let last = self.road.len() - 1;
        // A wheel can be on an adjacent segment while the chassis is still on this one.
        let (index, fraction, _) = (hint.saturating_sub(4)..=(hint + 4).min(last - 1))
            .map(|index| {
                let [ax, az, ..] = self.road[index];
                let [bx, bz, ..] = self.road[index + 1];
                let [dx, dz] = [bx - ax, bz - az];
                let along = (x - ax) * dx + (z - az) * dz;
                let length_sq = (dx * dx + dz * dz).max(0.001);
                // Most nearby segments project to an endpoint. Only an
                // interior projection needs the exact floating-point division.
                let fraction = if along < 0. { 0. }
                    else if along >= length_sq && length_sq.is_finite() { 1. }
                    else { (along / length_sq).clamp(0., 1.) };
                let distance = (x - ax - dx * fraction).powi(2) + (z - az - dz * fraction).powi(2);
                (index, fraction, distance)
            })
            .min_by(|a, b| a.2.total_cmp(&b.2))
            .expect("validated track");
        let interpolate = |a, b| a + (b - a) * fraction;
        let [ax, az, nax, naz, _] = self.road[index];
        let [bx, bz, nbx, nbz, _] = self.road[index + 1];
        let lateral = (x - interpolate(ax, bx)) * interpolate(nax, nbx)
            + (z - interpolate(az, bz)) * interpolate(naz, nbz);
        let [al, ar] = self.edges[index];
        let [bl, br] = self.edges[index + 1];
        [lateral - interpolate(al, bl), interpolate(ar, br) - lateral]
    }

    fn start(&self, [x, _, z]: V3) -> crate::fleet::State {
        let distance = |row: &[f32; 5]| (x - row[0]).powi(2) + (z - row[1]).powi(2);
        let index = self
            .road
            .iter()
            .enumerate()
            .min_by(|a, b| distance(a.1).total_cmp(&distance(b.1)))
            .expect("validated track")
            .0;
        crate::fleet::State {
            index,
            finish: self.finish_index.unwrap_or(self.road.len() - 1),
            offset: self.offset,
            speed_offset: self.speed_offset,
            shift_offset: self.shift_offset,
            shift_ticks: 0,
            target_gear: 0,
            ticks: 0,
            raw_controls: 0,
            pedal: 0.,
            line_bias: 0.,
        }
    }

    fn wheel_snapshot(&self, hint: usize, state: &State) -> ([V3; WHEELS], [[f32; 2]; WHEELS]) {
        let positions = core::array::from_fn(|wheel| {
            if state.contacts.load[wheel] > 0. { state.contacts.ground[wheel] }
            else { state.contacts.hubs[wheel] }
        });
        (positions, positions.map(|position| self.wheel_clearance(hint, position)))
    }

    fn controls(
        &self,
        body: &State,
        steering: &Steering,
        state: &mut crate::fleet::State,
        shift: Option<&crate::fleet::ShiftModel>,
        direct_brake: bool,
    ) -> crate::fleet::Command {
        self.controls_with_edge_forecast(body, steering, state, shift, direct_brake, None)
    }

    #[inline]
    fn controls_with_edge_forecast(
        &self, body: &State, steering: &Steering, state: &mut crate::fleet::State,
        shift: Option<&crate::fleet::ShiftModel>, direct_brake: bool,
        forecast: Option<&mut crate::fleet::EdgeForecast>,
    ) -> crate::fleet::Command {
        let planar = |[x, _, z]: V3| [x, z];
        let car = crate::fleet::Vehicle {
            pos: planar(body.position),
            forward: planar(body.axes[2]),
            velocity: planar(body.velocity),
            speed: body.speed,
            yaw_rate: body.angular[1],
            wheel_angle: body.steer,
            lock: (steering.low - steering.high) * steering.fraction(body.speed) + steering.high,
            rps: (body.rpm / 60.) as f32,
            clutch: body.clutch,
            gear: body.selected as i32,
            effective_gear: body.gear as i32,
        };
        if let Some(forecast) = forecast {
            crate::fleet::feedback_with_edge_forecast(&self.road, &self.edges, &self.wheels, &car,
                state, shift, direct_brake, Some(forecast))
        } else {
            crate::fleet::feedback(&self.road, &self.edges, &self.wheels, &car, state, shift, direct_brake)
        }
    }
}

#[cfg(test)]
#[test]
fn wheel_clearance_uses_the_wheels_segment_and_interpolates_the_edge() {
    let track = Track {
        road: (0..8).map(|z| [0., z as f32, 1., 0., 30.]).collect(),
        edges: (0..8).map(|z| [-4. + z as f32 * 0.5, 4.]).collect(),
        wheels: [[0.; 2]; WHEELS], offset: 0., speed_offset: 0., shift_offset: 0., finish_index: None,
    };
    assert_eq!(track.wheel_clearance(2, [-2.5, 20., 3.5]), [-0.25, 6.5]);
    assert_eq!(track.wheel_clearance(7, [3., 0., 7.]), [3.5, 1.]);
}

#[test]
fn observation_preserves_wheel_roughness_streams_and_reads_old_scenes() {
    let zero = [0.; WHEELS];
    let legacy = serde_json::json!({"flat": zero, "bump": zero, "pending": zero, "travel": zero});
    let mut roughness: Roughness = serde_json::from_value(legacy).unwrap();
    assert_eq!(roughness.rng, [0; WHEELS]);
    roughness.rng = [1, 983, u32::MAX, 9753];
    let mut observed: Roughness = serde_json::from_value(serde_json::to_value(&roughness).unwrap()).unwrap();
    assert_eq!(observed.rng, roughness.rng);
    for wheel in 0..WHEELS {
        assert_eq!(observed.draw(wheel, 256), roughness.draw(wheel, 256));
    }
    assert_eq!(observed.rng, roughness.rng);
}

#[test]
fn speed_brake_release_preserves_legacy_stability_and_is_independent_of_throttle() {
    let legacy = serde_json::json!({"onset_deg": 5., "full_deg": 10., "steering": 0.5, "throttle_cut": 0.25});
    let mut rule: EditFeedback = serde_json::from_value(legacy.clone()).unwrap();
    assert!(rule.valid());
    assert_eq!(serde_json::to_value(rule).unwrap(), legacy);
    let brake_release = crate::fleet::BrakeRelease::new(8., 12., 0.6);
    assert!(brake_release.valid());
    rule.brake_release = Some(brake_release);
    let encoded = serde_json::to_value(rule).unwrap();
    assert!(serde_json::from_value::<EditFeedback>(encoded).unwrap() == rule);
    assert_eq!([0., 8., 10., 12., 16.].map(|speed| brake_release.pressure_at(speed)), [0., 0., 0.3, 0.6, 0.6]);
}

#[derive(Deserialize)]
pub struct Scene {
    version: u32,
    #[serde(default)]
    asphalt_only: bool,
    #[serde(default)]
    road_material_mask: Option<u64>,
    build_10: bool,
    keep_small: bool,
    rotation_centre: V3,
    chassis: Setup,
    engine: Power,
    curve: Vec<[f32; 2]>,
    ratios: Vec<[f32; 2]>,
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
    #[serde(default)]
    brakes: Option<Brakes>,
    #[serde(default)]
    secondary_controls: bool,
    #[serde(default)]
    adaptive_steering: bool,
    #[serde(default)]
    adaptive_steering_from: u32,
    #[serde(default)]
    preview_tracking: bool,
    #[serde(default)]
    wheel_spin: Option<[[f32; 2]; WHEELS]>,
    #[serde(default)]
    track: Option<Track>,
    planes: Vec<[f32; 4]>,
    triangles: Vec<Triangle>,
    #[serde(default)]
    triangle_materials: Vec<u8>,
    #[serde(default)]
    surfaces: Vec<Option<SurfaceMaterial>>,
    #[serde(default = "unit_grip")]
    material_side_reference: f32,
    #[serde(skip)]
    road_index: Option<RoadIndex>,
    initial: State,
    // Per-edge [x, z, dx, dz, squared length, length, starting station].
    segments: Vec<[f64; 7]>,
    finish: f32,
    finish_point: [f64; 2],
    pub controls: Vec<f64>,
    pub shifts: Vec<usize>,
    pub seed: u32,
    #[serde(default)]
    roughness_rng: Option<[u32; WHEELS]>,
    pub reference: String,
}

#[derive(Deserialize)]
pub struct ActionAudit {
    commands: Vec<Command>,
    states: Vec<State>,
    #[serde(default)]
    wheel_streams: Option<Vec<[u32; WHEELS]>>,
    #[serde(default = "one_tick")]
    reanchor_ticks: usize,
    #[serde(default)]
    anchor: AuditAnchor,
}

#[derive(Default, Deserialize)]
#[serde(rename_all = "snake_case")]
enum AuditAnchor {
    #[default]
    None,
    WheelRoughness,
    WheelContacts,
    BodyPose,
}

fn one_tick() -> usize { 1 }

fn enable_corner_search() -> bool { true }

#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]
pub struct RouteEdit(
    f32, f32, f32, f32, bool, f32, f32, #[serde(default)] f32,
    #[serde(default)] Option<GearRequest>, #[serde(default)] Option<EditFeedback>,
);

#[derive(Clone, Copy, Default, Deserialize, Serialize, PartialEq)]
struct EditFeedback {
    #[serde(flatten)]
    stability: Option<crate::fleet::Stability>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    brake_release: Option<crate::fleet::BrakeRelease>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    drift: Option<crate::fleet::DriftControl>,
}

impl From<crate::fleet::Stability> for EditFeedback {
    fn from(stability: crate::fleet::Stability) -> Self {
        Self { stability: Some(stability), ..Self::default() }
    }
}

impl EditFeedback {
    fn valid(self) -> bool {
        (self.stability.is_some() || self.brake_release.is_some() || self.drift.is_some())
            && !(self.stability.is_some() && self.drift.is_some())
            && self.stability.is_none_or(|policy| policy.valid())
            && self.brake_release.is_none_or(|policy| policy.valid())
            && self.drift.is_none_or(|policy| policy.valid())
    }

    fn apply(self, road: &[[f32; 5]], phase: f32, state: &State, scene: &Scene, command: &mut Command) {
        if self.stability.is_some() || self.drift.is_some() {
            let steering = &scene.steering;
            let [fx, _, fz] = state.axes[2];
            let [vx, _, vz] = state.velocity;
            let lock = (steering.low - steering.high) * steering.fraction(state.speed) + steering.high;
            if let Some(policy) = self.drift {
                command.steer = policy.steering(road, phase, [fx, fz], [vx, vz], state.angular[1], lock, command.steer);
            } else if let Some(policy) = self.stability {
                policy.apply([fx, fz], [vx, vz], lock, &mut command.steer, &mut command.gas);
            }
        }
        if let Some(policy) = self.brake_release {
            command.brake = scene.spatial_brake_pressure(policy, state);
        }
    }
}

fn valid_route_edits(plan: &[RouteEdit], maximum: f32, gear_count: usize, max_ticks: usize) -> bool {
    plan.windows(2).all(|pair| pair[0].1 <= pair[1].0) && plan.iter().all(|edit| {
        (0. ..edit.1).contains(&edit.0) && edit.1 <= maximum
            && (edit.2 == -1. && (edit.8.is_some() || edit.9.is_some()) || (0. ..=1.).contains(&edit.2))
            && [edit.3, edit.6].iter().all(|x| (0. ..=1.).contains(x))
            && edit.8.is_none_or(|gear| gear.valid(gear_count, max_ticks))
            && edit.9.is_none_or(|policy| policy.valid())
            && [edit.5, edit.7].iter().all(|x| (-1. ..=1.).contains(x))
    })
}

#[derive(Clone, Copy, Deserialize, Serialize, PartialEq)]
#[serde(untagged)]
enum GearRequest {
    Spatial(u8),
    Timed { gear: u8, tick: u32 },
    ClutchDownshift { clutch_downshift: u8, hold_open: bool },
}

impl GearRequest {
    fn tick_only(self) -> bool {
        matches!(self, Self::Timed { .. } | Self::Spatial(0))
    }

    fn at(self, tick: usize) -> u8 {
        match self {
            Self::Spatial(gear) => gear,
            Self::Timed { gear, tick: first } if tick >= first as usize => gear,
            Self::Timed { .. } => 0,
            Self::ClutchDownshift { clutch_downshift, .. } => clutch_downshift,
        }
    }

    fn valid(self, gear_count: usize, max_ticks: usize) -> bool {
        usize::from(self.at(usize::MAX)) <= gear_count && match self {
            Self::Spatial(_) => true,
            Self::Timed { gear, tick } => gear > 0 && (tick as usize) < max_ticks,
            Self::ClutchDownshift { clutch_downshift, .. } => clutch_downshift > 0,
        }
    }

    fn apply(self, command: &mut Command, model: &crate::fleet::ShiftModel, tick: usize, state: &State) {
        let target = usize::from(self.at(tick));
        if let Self::ClutchDownshift { hold_open, .. } = self {
            let car = crate::fleet::Vehicle { pos: [0.; 2], forward: [0.; 2], velocity: [0.; 2], speed: state.speed,
                yaw_rate: 0., wheel_angle: 0., lock: 0., rps: (state.rpm / 60.) as f32, clutch: state.clutch,
                gear: state.selected as i32, effective_gear: state.gear as i32 };
            command.gear = crate::fleet::clutch_downshift(model, target, hold_open, &car, tick,
                &mut command.gas, &mut command.brake, &mut command.clutch);
        } else if model.gear_available(target, tick) {
            command.gear = crate::fleet::scheduled_gear(model, target, state.selected as i32, state.gear as i32,
                (state.rpm / 60.) as f32, state.clutch);
        }
    }
}

#[derive(Deserialize)]
struct ShiftWindow {
    start: f32,
    end: f32,
    from: u8,
    to: u8,
    first_request: f32,
    last_request: f32,
}

#[derive(Deserialize)]
pub struct ShiftScan {
    #[serde(flatten)]
    route: WholeRoute,
    windows: Vec<ShiftWindow>,
    wheel_streams: Vec<[u32; WHEELS]>,
    samples: usize,
}

#[derive(Serialize)]
pub struct ShiftScanResult {
    plan: Vec<RouteEdit>,
    request_phases: Vec<f32>,
    times_s: Vec<Option<f64>>,
}

fn overlay_shift(plan: &[RouteEdit], start: f32, end: f32, gear: u8) -> Vec<RouteEdit> {
    overlay_route(plan, &[RouteEdit(start, end, -1., 0., false, 0., 0., 0., Some(GearRequest::Spatial(gear)), None)])
}

#[derive(Clone, Deserialize)]
pub struct WholeRoute {
    gates: Vec<crate::route_bound::Gate>,
    #[serde(default)]
    split_limit: Option<SplitLimit>,
    #[serde(default)]
    measure_wheel_clearance: bool,
    max_ticks: usize,
    shift_model: crate::fleet::ShiftModel,
    plans: Vec<Vec<RouteEdit>>,
    #[serde(default)]
    launches: Vec<Option<Launch>>,
    trace_policy: Option<usize>,
    #[serde(default)]
    initial_pedal: f32,
    #[serde(default)]
    steering_transition: f32,
    #[serde(default)]
    tick_brake: Option<TickBrake>,
}

#[derive(Clone, Deserialize, Serialize)]
pub struct TickBrake {
    pub first_tick: usize,
    pub pressures: Vec<f32>,
}

impl TickBrake {
    fn valid(&self, horizon: usize) -> bool {
        !self.pressures.is_empty() && self.first_tick <= horizon
            && self.pressures.len() <= horizon - self.first_tick
            && self.pressures.iter().all(|pressure| (0. ..=1.).contains(pressure))
    }
}

#[derive(Clone, Copy, Deserialize, Serialize)]
struct SplitLimit {
    gate: usize,
    max_s: f64,
    #[serde(default)]
    enforce: bool,
}

impl SplitLimit {
    fn valid(self, gates: usize, max_ticks: usize) -> bool {
        (1..=gates).contains(&self.gate) && self.max_s.is_finite()
            && self.max_s > 0. && (!self.enforce || self.max_s < max_ticks as f64 * STEP)
    }

    fn missed(self, gate: usize, time: f64) -> bool {
        self.enforce && self.gate == gate && time >= self.max_s
    }
}

#[cfg(test)]
#[test]
fn protected_split_is_strict_and_local_to_its_gate() {
    let limit = SplitLimit { gate: 2, max_s: 32., enforce: true };
    assert!(limit.valid(3, 6000));
    assert!(limit.valid(2, 6000));
    assert!(!limit.valid(1, 6000));
    assert!(!limit.missed(2, 31.999));
    assert!(limit.missed(2, 32.));
    assert!(!limit.missed(3, 32.));
    assert!(!SplitLimit { enforce: false, ..limit }.missed(2, 32.));
}

#[repr(C)]
#[derive(Clone, Copy, Default, Deserialize, PartialEq, Serialize)]
pub struct PreviewAction {
    #[serde(default)]
    line_bias: f32,
    #[serde(default)]
    steer: f32,
    #[serde(default)]
    lift: f32,
    #[serde(default)]
    brake: f32,
    #[serde(default)]
    clutch: f32,
    #[serde(default)]
    handbrake: bool,
    #[serde(default)]
    hold_ticks: u8,
    #[serde(default)]
    gear: u8,
    #[serde(default)]
    release_handbrake: bool,
}

impl PreviewAction {
    fn valid(self, horizon: usize) -> bool {
        usize::from(self.hold_ticks) <= horizon
            && [self.line_bias, self.steer, self.lift].iter().all(|v| (-1. ..=1.).contains(v))
            && [self.brake, self.clutch].iter().all(|v| (-1. ..=1.).contains(v))
            && !(self.handbrake && self.release_handbrake)
    }

    fn at(self, tick: usize) -> Option<Self> {
        (self.hold_ticks == 0 || tick < usize::from(self.hold_ticks)).then_some(self)
    }

    fn apply(self, command: &mut Command) {
        command.steer = (command.steer + self.steer).clamp(-1., 1.);
        command.gas = (command.gas - self.lift).clamp(0., 1.);
        command.brake = (command.brake + self.brake).clamp(0., 1.);
        command.clutch = (command.clutch + self.clutch).clamp(0., 1.);
        command.handbrake = (command.handbrake || self.handbrake) && !self.release_handbrake;
    }

    fn apply_gear(self, command: &mut Command, shift: &crate::fleet::ShiftModel, tick: usize, state: &State) {
        let target = usize::from(self.gear);
        if target != 0 && target <= shift.gear_count && shift.gear_available(target, tick) {
            command.gear = crate::fleet::scheduled_gear(shift, target, state.selected as i32,
                state.gear as i32, (state.rpm / 60.) as f32, state.clutch);
        }
    }
}

#[test]
fn live_actions_release_and_apply_independent_controls() {
    let mut command = Command { ticks: 1, gas: 0.4, brake: 0.6, steer: 0., clutch: 0.75,
        handbrake: true, gear: -2, line_bias: 0. };
    let release = PreviewAction { lift: -0.3, brake: -0.35, clutch: -0.5,
        release_handbrake: true, hold_ticks: 2, ..PreviewAction::default() };
    assert!(release.valid(2) && release.at(2).is_none());
    release.apply(&mut command);
    assert!((command.gas - 0.7).abs() < 1e-6);
    assert!((command.brake - 0.25).abs() < 1e-6);
    assert_eq!((command.clutch, command.handbrake), (0.25, false));
    assert!(!PreviewAction { handbrake: true, ..release }.valid(2));
    assert_eq!(std::mem::size_of::<PreviewAction>(), 24);
    assert_eq!(std::mem::size_of::<PreviewMemory>(), 28);
}

#[derive(Deserialize)]
pub struct RoutePreview {
    #[serde(flatten)]
    route: WholeRoute,
    snapshots: Vec<RouteRelease>,
    actions: Vec<PreviewAction>,
    #[serde(default)]
    linear_ray_scan: bool,
    #[serde(default)]
    recover_only: bool,
}

#[derive(Serialize)]
pub struct PreviewChoice {
    selected: Option<usize>,
    forecasts: Vec<RouteEvaluation>,
    baseline_us: f64,
    batch_us: f64,
}

#[repr(C)]
#[derive(Clone, Copy, Deserialize, Serialize)]
pub struct PreviewMemory {
    phase: f32,
    brake_ramp: f32,
    pedal: f32,
    previous_brake: f32,
    station: u32,
    cursor: u32,
    #[serde(default)]
    command_tick: u32,
}

impl PreviewMemory {
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(crate) fn at_tick(mut self, tick: u32) -> Self {
        self.command_tick = tick;
        self
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default, Serialize)]
pub(crate) struct PreviewStep {
    pub(crate) xyz: V3,
    pub(crate) controls: [f32; 4],
    pub(crate) speed: f32,
    pub(crate) selected_gear: u32,
}

#[repr(C)]
pub struct PreviewDecision {
    action: PreviewAction,
    selected: i32,
    warning: u32,
    clearance: f32,
    compute_us: f32,
    source_tick: u32,
    source_age_ms: f32,
}

#[path = "native_cuda_probe.rs"]
mod native_cuda_probe;

#[derive(Deserialize)]
struct LivePreviewConfig {
    scene: Scene,
    #[serde(flatten)]
    route: WholeRoute,
    actions: Vec<PreviewAction>,
    #[serde(default)]
    steering_transitions: Option<Vec<f32>>,
    #[serde(default)]
    adaptive_search: bool,
    #[serde(default)]
    recovery_recheck_ticks: Option<usize>,
    #[serde(default)]
    guarded_recovery: bool,
    #[serde(default)]
    probe_stalled_planner: bool,
    cuda_probe: Option<native_cuda_probe::Config>,
}

pub struct LivePreview {
    model: Arc<PreviewModel>,
    search: Option<PreviewSearch>,
}

struct PreviewModel {
    scene: Scene,
    route: WholeRoute,
    steering_transitions: Vec<f32>,
    actions: Vec<PreviewAction>,
    recovery_recheck_ticks: Option<usize>,
    guarded_recovery: bool,
    probe_stalled_planner: bool,
}

struct PreviewRequest {
    lane: usize,
    policy: usize,
    snapshot: RouteRelease,
    native: ([u32; 171], [f32; WHEELS]),
    captured: Instant,
    tick: u32,
}

struct PreviewProposal {
    driver: PreviewMemory,
    captured: Instant,
    action: PreviewAction,
    tick: u32,
    policy: usize,
}

const PROPOSAL_MAX_AGE: Duration = Duration::from_millis(250);
const GUARD_TICKS: usize = 16;
const ADAPTIVE_HORIZON: usize = 160;
pub const LIVE_RECOVERY_HORIZON_TICKS: usize = 96;

fn flying_exploration() -> (u64, f32) {
    let seed = std::env::var("MML_FLYING_SEARCH_SEED").ok()
        .and_then(|value| value.parse().ok()).unwrap_or(0);
    let temperature = std::env::var("MML_FLYING_SEARCH_TEMPERATURE").ok()
        .and_then(|value| value.parse::<f32>().ok())
        .filter(|value| (0.45..=1.8).contains(value)).unwrap_or(1.);
    (seed, temperature)
}

fn adaptive_gain(candidate: &RouteEvaluation, incumbent: &RouteEvaluation) -> Option<f32> {
    let lost_road = incumbent.first_off_asphalt.is_some() || incumbent.min_clearance_m.is_none_or(|m| m < 0.);
    let clearance = incumbent.min_clearance_m.unwrap_or(0.).clamp(0.15, 0.40);
    if candidate.first_off_asphalt.is_some() || candidate.min_clearance_m.is_none_or(|m| m < clearance) {
        return None;
    }
    let gain = candidate.progress_index - incumbent.progress_index;
    (lost_road || gain > 0.03).then_some(gain)
}

fn progressive_recovery(actions: &[PreviewAction], forecasts: &[RouteEvaluation], recheck_ticks: usize) -> Option<usize> {
    let first_unsafe = |row: &RouteEvaluation| row.first_off_asphalt.into_iter().chain(row.first_outside_edges).min();
    let baseline_failure = first_unsafe(forecasts.first()?)?;
    forecasts.iter().zip(actions).enumerate().skip(1).filter_map(|(id, (row, action))| {
        let failure = first_unsafe(row)?;
        let hold = usize::from(action.hold_ticks);
        // The driver resumes on the first scheduled preview at or after the hold ends.
        let next_check = hold.div_ceil(recheck_ticks) * recheck_ticks;
        (hold > 0 && failure > baseline_failure && failure > next_check
            && row.min_clearance_m.is_some())
            .then_some((id, failure, row.progress_index))
    }).max_by(|a, b| a.1.cmp(&b.1).then(a.2.total_cmp(&b.2)).then(b.0.cmp(&a.0))).map(|row| row.0)
}

#[cfg(test)]
#[test]
fn recovery_waits_for_a_definite_legal_interval_before_the_next_check() {
    let forecast = |failure, outside| RouteEvaluation {
        time_s: None, start_crossing_s: None, start_crossing_speed_m_s: None, progress_index: 12.,
        tick: failure, first_off_asphalt: Some(failure), peak_sideslip_deg: 0., gates_crossed: 0,
        split_time_s: None, missed_split_s: None, trace: None, first_outside_edges: outside,
        min_clearance_m: Some(if outside.is_some() { -0.1 } else { 0.1 }), wheel_minimum_m: None, tracking: None,
    };
    let action = PreviewAction { hold_ticks: 12, ..PreviewAction::default() };
    let actions = [PreviewAction::default(), action, action, action];
    let mut candidates = [forecast(40, Some(18)), forecast(20, None), forecast(34, Some(19)), forecast(30, Some(25))];
    candidates[0].first_off_asphalt = None;
    assert_eq!(progressive_recovery(&actions, &candidates, 8), Some(3));
    assert_eq!(progressive_recovery(&actions, &candidates, 26), None);
    let close = [forecast(12, None), forecast(16, None), forecast(17, None)];
    assert_eq!(progressive_recovery(&actions, &close, 8), Some(2));
    assert_eq!(progressive_recovery(&actions, &close, 9), None);
}

struct PreviewSearch {
    requests: Option<mpsc::SyncSender<PreviewRequest>>,
    proposals: Arc<Mutex<[Option<PreviewProposal>; 16]>>,
    worker: Option<std::thread::JoinHandle<()>>,
    cuda: Option<Arc<native_cuda_probe::Status>>,
}

impl PreviewSearch {
    fn start(model: Arc<PreviewModel>) -> io::Result<Self> {
        let (sender, receiver) = mpsc::sync_channel::<PreviewRequest>(1);
        let proposals = Arc::new(Mutex::new(std::array::from_fn(|_| None)));
        let ready = Arc::clone(&proposals);
        let worker = std::thread::Builder::new().name("race-preview".into()).spawn(move || {
            while let Ok(request) = receiver.recv() {
                let Some(driver) = request.snapshot.driver else { continue; };
                if request.captured.elapsed() > PROPOSAL_MAX_AGE { continue; }
                let hold = model.route.max_ticks.min(10) as u8;
                let mut actions = model.actions.clone();
                for action in &mut actions[1..] {
                    if action.hold_ticks == 0 { action.hold_ticks = hold; }
                }
                for line_bias in [-0.25, 0., 0.25] {
                    for (lift, brake, clutch, handbrake) in [
                        (0., 0., 0., false), (0.4, 0.25, 0., false),
                        (1., 0.6, 0.5, false), (0., 0., 0.45, false), (0.5, 0., 0., true),
                        (-0.25, 0.20, 0., false), (-0.25, -0.5, -0.5, false),
                    ] {
                        let action = PreviewAction { line_bias, lift, brake, clutch, handbrake,
                            hold_ticks: if handbrake { hold.min(4) } else { hold }, ..PreviewAction::default() };
                        actions.push(action);
                    }
                }
                actions.push(PreviewAction { release_handbrake: true, hold_ticks: hold, ..PreviewAction::default() });
                if let Some(state) = &request.snapshot.state {
                    for gear in [state.gear.saturating_sub(1), state.gear + 1] {
                        if gear > 0 && gear <= model.route.shift_model.gear_count {
                            actions.push(PreviewAction { gear: gear as u8, hold_ticks: hold, ..PreviewAction::default() });
                        }
                    }
                }
                let policy = request.policy;
                let route = &model.route;
                let plan = &route.plans[policy];
                let transition = model.steering_transitions[policy];
                let Ok(quick) = model.scene.preview_at(route, plan, (&actions, transition, route.max_ticks),
                    &request.snapshot, false) else { continue; };
                let mut ranked: Vec<_> = quick.forecasts.iter().enumerate().skip(1)
                    .filter_map(|(i, candidate)| adaptive_gain(candidate, &quick.forecasts[0]).map(|gain| (i, gain)))
                    .collect();
                ranked.sort_by(|a, b| b.1.total_cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
                if ranked.is_empty() || request.captured.elapsed() > PROPOSAL_MAX_AGE { continue; }
                let shortlist: Vec<_> = std::iter::once(PreviewAction::default())
                    .chain(ranked.iter().take(3).map(|&(i, _)| actions[i]))
                    .collect();
                if let Ok(long) = model.scene.preview_at(route, plan, (&shortlist, transition, ADAPTIVE_HORIZON),
                    &request.snapshot, false)
                    && let Some((index, _)) = long.forecasts.iter().enumerate().skip(1)
                        .filter_map(|(i, candidate)| adaptive_gain(candidate, &long.forecasts[0]).map(|gain| (i, gain)))
                        .max_by(|a, b| a.1.total_cmp(&b.1).then_with(|| b.0.cmp(&a.0)))
                    && request.captured.elapsed() <= PROPOSAL_MAX_AGE
                    && let Ok(mut slots) = ready.lock()
                {
                    slots[request.lane] = Some(PreviewProposal { driver, captured: request.captured, action: shortlist[index],
                        tick: request.tick, policy });
                }
            }
        })?;
        Ok(Self { requests: Some(sender), proposals, worker: Some(worker), cuda: None })
    }

    fn submit(&self, request: PreviewRequest) {
        let Some(queue) = &self.requests else { return; };
        if self.cuda.as_ref().is_some_and(|state| !state.reserve()) { return; }
        if queue.try_send(request).is_err() && let Some(state) = &self.cuda {
            state.finish();
        }
    }
}

impl Drop for PreviewSearch {
    fn drop(&mut self) {
        self.requests.take();
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

/// # Safety
/// The configuration pointer names `len` readable JSON bytes for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_preview_new(config: *const u8, len: usize) -> *mut LivePreview {
    if config.is_null() || len == 0 {
        return std::ptr::null_mut();
    }
    let Ok(LivePreviewConfig { mut scene, route, actions, steering_transitions, adaptive_search, recovery_recheck_ticks,
        guarded_recovery, probe_stalled_planner, cuda_probe }) =
        serde_json::from_slice(unsafe { std::slice::from_raw_parts(config, len) })
    else { return std::ptr::null_mut(); };
    let steering_transitions =
        steering_transitions.unwrap_or_else(|| vec![route.steering_transition; route.plans.len()]);
    let max_preview_ticks = if recovery_recheck_ticks.is_some() { LIVE_RECOVERY_HORIZON_TICKS } else { 64 };
    if scene.validate().is_err() || scene.track.is_none() || scene.brakes.is_none()
        || !scene.secondary_controls || scene.build_10 || !(1..=16).contains(&route.plans.len())
        || steering_transitions.len() != route.plans.len()
        || steering_transitions.iter().any(|v| !(0. ..=1.).contains(v))
        || !(1..=max_preview_ticks).contains(&route.max_ticks)
        || !(1..=16).contains(&actions.len()) || actions[0] != PreviewAction::default()
        || actions.iter().any(|a| !a.valid(route.max_ticks) || usize::from(a.gear) > route.shift_model.gear_count)
        || recovery_recheck_ticks.is_some_and(|ticks| adaptive_search || ticks == 0 || ticks >= route.max_ticks)
        || guarded_recovery && (!adaptive_search || route.max_ticks < GUARD_TICKS || !scene.asphalt_only)
        || probe_stalled_planner && !guarded_recovery
        || cuda_probe.as_ref().is_some_and(|config| !guarded_recovery || probe_stalled_planner
            || route.plans.len() != 1 || config.gate >= route.gates.len() || route.max_ticks != GUARD_TICKS)
    {
        return std::ptr::null_mut();
    }
    scene.road_index = RoadIndex::new(&scene.triangles);
    let model = Arc::new(PreviewModel { scene, route, steering_transitions, actions, recovery_recheck_ticks,
        guarded_recovery, probe_stalled_planner });
    let search = if let Some(config) = cuda_probe {
        let Ok(search) = native_cuda_probe::start(Arc::clone(&model), config) else { return std::ptr::null_mut(); };
        Some(search)
    } else if adaptive_search {
        let Ok(search) = PreviewSearch::start(Arc::clone(&model)) else { return std::ptr::null_mut(); };
        Some(search)
    } else {
        None
    };
    Box::into_raw(Box::new(LivePreview { model, search }))
}

/// # Safety
/// The instance was returned by `mml_fleet_preview_new` and is released once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_preview_drop(preview: *mut LivePreview) {
    if !preview.is_null() {
        drop(unsafe { Box::from_raw(preview) });
    }
}

/// # Safety
/// The fixture supplies its 171-word end-of-tick snapshot and matching wheel
/// stream, tyre spin ramps, previous native speed and driver memory.
/// The output does not alias those inputs.
/// Returns 2 when an adaptive poll has no candidate and no forecast is due.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_fleet_preview_step(
    preview: *const LivePreview, lane: usize, policy: usize, words: *const [u32; 171], rng: *const [u32; WHEELS],
    spin_ramps: *const [f32; WHEELS], previous_speed: f32, driver: *const PreviewMemory,
    decision: *mut PreviewDecision, submit: u8, tick: u32,
) -> u8 {
    let (Some(preview), Some(words), Some(rng), Some(spin_ramps), Some(driver), Some(decision)) =
        (unsafe { (preview.as_ref(), words.as_ref(), rng.as_ref(), spin_ramps.as_ref(), driver.as_ref(), decision.as_mut()) })
    else { return 0; };
    let started = Instant::now();
    if lane >= 16 || !previous_speed.is_finite() || previous_speed < 0. { return 0; }
    let model = &preview.model;
    let Some(plan) = model.route.plans.get(policy) else { return 0; };
    let cuda = preview.search.as_ref().and_then(|search| search.cuda.as_ref());
    let arrival = preview.search.as_ref().and_then(|search| search.proposals.try_lock().ok())
        .and_then(|mut proposals| proposals[lane].take());
    let proposal = arrival.as_ref().filter(|proposal| proposal.captured.elapsed() <= PROPOSAL_MAX_AGE
            && proposal.policy == policy
            && (!model.guarded_recovery || tick.checked_sub(proposal.tick).is_some_and(|age| age <= GUARD_TICKS as u32))
            && (0. ..=1.5).contains(&(driver.phase - proposal.driver.phase)));
    if proposal.is_none() && submit == 0 && !model.guarded_recovery { return 2; }
    let Some(brakes) = &model.scene.brakes else { return 0; };
    let gear = words[27] as usize;
    let selected = words[26] as usize;
    if gear == 0 || gear >= model.scene.ratios.len() || selected == 0 || selected >= model.scene.ratios.len() {
        return 0;
    }
    let mut state = State::from_native_words(words, *rng, *spin_ramps, brakes, driver.previous_brake);
    state.previous_speed = Some(previous_speed);
    let driver = PreviewMemory { command_tick: tick, ..*driver };
    let release = RouteRelease { rng: *rng, state: Some(state), initial_pedal: driver.pedal, driver: Some(driver) };
    if model.guarded_recovery {
        let Ok(mut result) = guarded_native_decision(model, policy, plan, &release, proposal, cuda.is_some(), started, tick)
            else { return 0; };
        if let Some(state) = cuda {
            result.warning |= state.flags();
            if let Some(received) = &arrival {
                if proposal.is_none() {
                    result.warning |= 16;
                    result.source_tick = received.tick;
                    result.source_age_ms = received.captured.elapsed().as_secs_f32() * 1e3;
                }
                if result.selected == 16 {
                    state.applied();
                    result.warning |= 64;
                }
            }
        }
        *decision = result;
        if !model.probe_stalled_planner && submit != 0 && let Some(search) = &preview.search {
            search.submit(PreviewRequest { lane, policy, snapshot: release, native: (*words, *spin_ramps),
                captured: started, tick });
        }
        return 1;
    }
    let local_actions = [PreviewAction::default(), proposal.as_ref().map_or_else(PreviewAction::default, |p| p.action)];
    let (actions, recover_only) = if preview.search.is_some() {
        (&local_actions[..1 + usize::from(proposal.is_some())], false)
    } else {
        (model.actions.as_slice(), true)
    };
    let Ok(choice) = model.scene.preview_at(
        &model.route, plan, (actions, model.steering_transitions[policy], model.route.max_ticks), &release, recover_only,
    )
    else { return 0; };
    let baseline = &choice.forecasts[0];
    let progressive = if choice.selected.is_none() {
        model.recovery_recheck_ticks.and_then(|ticks| progressive_recovery(actions, &choice.forecasts, ticks))
    } else { None };
    let selected = if let Some(search) = &preview.search {
        if submit != 0 {
            search.submit(PreviewRequest { lane, policy, snapshot: release, native: (*words, *spin_ramps),
                captured: started, tick });
        }
        choice.forecasts.get(1).filter(|forecast| adaptive_gain(forecast, baseline).is_some()).map(|_| 1)
    } else {
        choice.selected.or(progressive)
    };
    let warning = baseline.first_off_asphalt.is_some() || baseline.min_clearance_m.is_none_or(|m| m < 0.);
    *decision = PreviewDecision {
        action: selected.map_or_else(PreviewAction::default, |i| actions[i]),
        selected: selected.map_or(-1, |i| if preview.search.is_some() { 16 } else { i as i32 }),
        warning: u32::from(warning) | (u32::from(progressive.is_some()) << 1),
        clearance: baseline.min_clearance_m.unwrap_or(f32::NEG_INFINITY),
        compute_us: started.elapsed().as_secs_f32() * 1e6,
        source_tick: proposal.as_ref().map_or(tick, |row| row.tick),
        source_age_ms: proposal.map_or(0., |row| row.captured.elapsed().as_secs_f32() * 1e3),
    };
    1
}

fn guarded_native_decision(
    model: &PreviewModel, policy: usize, plan: &Vec<RouteEdit>, release: &RouteRelease,
    proposal: Option<&PreviewProposal>, cuda_probe: bool, started: Instant, tick: u32,
) -> Result<PreviewDecision, &'static str> {
    let scene = &model.scene;
    let route = &model.route;
    let transition = model.steering_transitions[policy];
    let baseline = PreviewAction::default();
    let mut actions = [baseline; 2];
    if let Some(proposal) = proposal { actions[1] = proposal.action; }
    let forecast = scene.preview_at(route, plan,
        (&actions[..1 + usize::from(proposal.is_some())], transition, GUARD_TICKS), release, false)?;
    let safe = |row: &RouteEvaluation| row.first_off_asphalt.is_none()
        && row.min_clearance_m.is_some_and(|m| m.is_finite() && m > 0.);
    let base = &forecast.forecasts[0];
    let confirmed = forecast.forecasts.get(1).filter(|row| safe(row) && (cuda_probe || adaptive_gain(row, base).is_some()));
    let mut action = baseline;
    let mut selected = -1;
    let mut source_tick = tick;
    let mut warning = u32::from(!safe(base)) | 4;
    let mut clearance = base.min_clearance_m;

    if let Some(row) = confirmed && !model.probe_stalled_planner {
        selected = 16;
        action = actions[1];
        clearance = row.min_clearance_m;
        source_tick = proposal.map_or(tick, |row| row.tick);
    } else if model.probe_stalled_planner || !safe(base) {
        // Keep lateral feedback active while shedding speed with the service brake.
        // The game repeats this check before issuing another correction.
        let brake_actions = [0.25, 0.55, 0.85].map(|brake| PreviewAction {
            lift: 1., brake, hold_ticks: GUARD_TICKS as u8, ..baseline
        });
        let mut candidates = [baseline; 4];
        candidates[1..].copy_from_slice(&brake_actions);
        let checked = scene.preview_at(route, plan, (&candidates, transition, GUARD_TICKS), release, false)?;
        if let Some((id, row)) = checked.forecasts.iter().enumerate().skip(1).filter(|(_, row)| safe(row))
            .max_by(|a, b| a.1.min_clearance_m.unwrap().total_cmp(&b.1.min_clearance_m.unwrap()).then(b.0.cmp(&a.0)))
        {
            selected = 17 + id as i32;
            action = candidates[id];
            clearance = row.min_clearance_m;
        } else {
            warning |= 8;
        }
    }
    if selected > 0 { action.hold_ticks = 1; }
    Ok(PreviewDecision { action, selected, warning, clearance: clearance.unwrap_or(f32::NEG_INFINITY),
        compute_us: started.elapsed().as_secs_f32() * 1e6, source_tick,
        source_age_ms: proposal.map_or(0., |row| row.captured.elapsed().as_secs_f32() * 1e3) })
}

#[derive(Clone, Copy, Deserialize, Serialize)]
struct Launch {
    hold_ticks: usize,
    hold_clutch: f32,
    release_ticks: usize,
    release_clutch: f32,
    gas: f32,
}

impl Launch {
    fn valid(self, max_ticks: usize) -> bool {
        self.hold_ticks.checked_add(self.release_ticks).is_some_and(|end| end <= max_ticks)
            && [self.hold_clutch, self.release_clutch, self.gas].iter().all(|x| (0. ..=1.).contains(x))
    }

    fn apply(self, elapsed: usize, command: &mut Command) {
        let clutch = if elapsed < self.hold_ticks {
            self.hold_clutch
        } else if elapsed - self.hold_ticks < self.release_ticks {
            self.release_clutch
        } else {
            return;
        };
        command.clutch = clutch;
        command.gas = self.gas;
        command.brake = 0.;
        command.handbrake = false;
    }

    fn key(self) -> (usize, usize, u32, u32, u32) {
        (self.hold_ticks, self.release_ticks, self.hold_clutch.to_bits(),
         self.release_clutch.to_bits(), self.gas.to_bits())
    }
}

#[cfg(test)]
#[test]
fn timed_launch_changes_clutch_without_waiting_for_progress() {
    let launch = Launch { hold_ticks: 24, hold_clutch: 1., release_ticks: 16, release_clutch: 0.2, gas: 1. };
    let base = Command {
        ticks: 1, gas: 0.3, brake: 0.1, steer: 0.05, clutch: 0.4, handbrake: true, gear: -2, line_bias: 0.,
    };
    let mut controls = base;
    launch.apply(23, &mut controls);
    assert_eq!((controls.gas, controls.clutch, controls.brake, controls.handbrake), (1., 1., 0., false));
    launch.apply(24, &mut controls);
    assert_eq!(controls.clutch, 0.2);
    let mut after_release = base;
    launch.apply(40, &mut after_release);
    assert!(after_release == base);
}

#[derive(Deserialize)]
pub struct LaunchSearch {
    #[serde(flatten)]
    route: WholeRoute,
    wheel_streams: Vec<[u32; WHEELS]>,
}

#[derive(Serialize)]
pub struct LaunchResult {
    launch: Option<Launch>,
    first_gate_s: f64,
    times_s: Vec<Option<f64>>,
}

#[derive(Serialize)]
pub struct LaunchReport {
    tested: usize,
    seconds: f64,
    finalists: Vec<LaunchResult>,
}

#[derive(Deserialize)]
pub struct RouteRefinement {
    #[serde(flatten)]
    route: WholeRoute,
    #[serde(default)]
    windows: Vec<Vec<RouteEdit>>,
    #[serde(default)]
    automatic_windows: bool,
    #[serde(default)]
    shape_braking: bool,
    wheel_streams: Vec<[u32; WHEELS]>,
    #[serde(default)]
    additional_releases: Vec<RouteRelease>,
    paired_reference: Option<Vec<RouteEdit>>,
    #[serde(default)]
    blend_windows: Vec<[usize; 2]>,
    beam: usize,
    depth: usize,
}

#[derive(Deserialize)]
pub struct RouteImprovement {
    #[serde(flatten)]
    refinement: RouteRefinement,
    rounds: usize,
}

#[derive(Deserialize)]
pub struct CornerSearch {
    #[serde(flatten)]
    route: WholeRoute,
    wheel_streams: Vec<[u32; WHEELS]>,
    #[serde(default)]
    additional_releases: Vec<RouteRelease>,
    #[serde(default)]
    steering: bool,
}

#[derive(Serialize)]
pub struct CornerReport {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    plan: Vec<RouteEdit>,
    times_s: Vec<f64>,
    sectors: Vec<CornerSector>,
    elapsed_s: f64,
}

#[derive(Serialize)]
struct CornerSector {
    phases: [f32; 2],
    proposals: usize,
    gain_s: f64,
    steering: bool,
}

#[derive(Clone, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ColdRoute {
    geometry: crate::fleet::ProfileInput,
    gates: Vec<crate::route_bound::Gate>,
    #[serde(default)]
    split_limit: Option<SplitLimit>,
    shift_model: crate::fleet::ShiftModel,
    max_ticks: usize,
    wheel_streams: Vec<[u32; WHEELS]>,
    #[serde(default)]
    additional_releases: Vec<RouteRelease>,
    rounds: usize,
    beam: usize,
    depth: usize,
    #[serde(default = "one_tick")]
    starts: usize,
    #[serde(default = "enable_corner_search")]
    corner_search: bool,
    #[serde(default)]
    gate_windows: Option<[usize; 2]>,
    #[serde(default)]
    gate_window_seed: Option<GateWindowSeed>,
    #[serde(default)]
    gate_window_clearance_m: Option<f32>,
    #[serde(default)]
    cold_nominal_refine: bool,
    #[serde(default)]
    record_replan_window: Option<[usize; 3]>,
    #[serde(default)]
    record_replan_ribbon: Option<RecordRibbon>,
    #[serde(default)]
    record_replan_controls: bool,
}

#[derive(Clone, Deserialize)]
struct RecordRibbon {
    edges: Vec<[f64; 2]>,
    #[serde(default)]
    surface: Vec<[f64; 2]>,
}

#[derive(Clone, Deserialize)]
struct GateWindowSeed {
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    plan: Vec<RouteEdit>,
    launch: Option<Launch>,
}

#[derive(Default, Serialize)]
pub struct ColdRouteReport {
    profiles_tested: usize,
    #[serde(skip_serializing_if = "Option::is_none")]
    draft_gates: Option<usize>,
    profile_s: f64,
    start_times_s: Vec<Vec<f64>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    alternate_start_s: Option<f64>,
    #[serde(skip)]
    alternate_track: Option<Track>,
    seed_times_s: Vec<f64>,
    launch: Option<Launch>,
    launch_s: f64,
    speed_s: f64,
    speed_times_s: Vec<f64>,
    line_s: f64,
    line_times_s: Vec<f64>,
    polish_s: f64,
    moving_controls: MovingControlsReport,
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    plan: Vec<RouteEdit>,
    rounds: Vec<ImprovementRound>,
    times_s: Vec<f64>,
    elapsed_s: f64,
    corner_sectors: Vec<CornerSector>,
}

#[derive(Default, Serialize)]
struct MovingControlsReport {
    // Clutch, handbrake, and the two together.
    tested: [usize; 3],
    accepted: Vec<RouteEdit>,
    seconds: f64,
}

#[derive(Serialize)]
pub struct ColdEntrant {
    temperature: f32,
    seed: u64,
    proposals: usize,
    uphill_accepted: usize,
    distinct: bool,
    road: Vec<[f32; 5]>,
    edges: Vec<[f32; 2]>,
    launch: Option<Launch>,
    plan: Vec<RouteEdit>,
    times_s: Vec<f64>,
}

#[derive(Serialize)]
pub struct ImprovementRound {
    elapsed_s: f64,
    incumbent: RefinedRoute,
    accepted: Option<RefinedRoute>,
}

#[derive(Clone, Deserialize)]
struct RouteRelease {
    rng: [u32; WHEELS],
    state: Option<State>,
    initial_pedal: f32,
    #[serde(default)]
    driver: Option<PreviewMemory>,
}

#[derive(Clone, Serialize)]
pub struct RefinedRoute {
    windows: Vec<usize>,
    plan: Vec<RouteEdit>,
    times_s: Vec<Option<f64>>,
    progress: Vec<f32>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    paired_gains_s: Vec<Option<f64>>,
}

impl RefinedRoute {
    fn compare(&self, other: &Self) -> std::cmp::Ordering {
        let failures = |result: &Self| result.times_s.iter().filter(|time| time.is_none()).count();
        let worst_time = |result: &Self| result.times_s.iter().flatten().copied().fold(0.0_f64, f64::max);
        let worst_progress = |result: &Self| result.progress.iter().copied().fold(f32::INFINITY, f32::min);
        let worst_gain = |result: &Self| result.paired_gains_s.iter().flatten().copied()
            .min_by(f64::total_cmp).unwrap_or(f64::NEG_INFINITY);
        failures(self).cmp(&failures(other))
            .then_with(|| {
                if failures(self) > 0 {
                    worst_progress(other).total_cmp(&worst_progress(self))
                } else {
                    worst_gain(other).total_cmp(&worst_gain(self))
                        .then_with(|| worst_time(self).total_cmp(&worst_time(other)))
                }
            })
            .then_with(|| self.windows.cmp(&other.windows))
    }
}

#[cfg(test)]
#[test]
fn refinement_prefers_a_gain_on_every_matched_release() {
    let result = |times, gains| RefinedRoute {
        windows: vec![0], plan: vec![], times_s: times, progress: vec![1., 1.], paired_gains_s: gains,
    };
    let consistent = result(vec![Some(39.), Some(43.5)], vec![Some(1.), Some(1.5)]);
    let faster_on_slow_release = result(vec![Some(40.2), Some(43.)], vec![Some(-0.2), Some(2.)]);
    let failed = result(vec![None, Some(41.)], vec![None, Some(4.)]);
    assert!(consistent.compare(&faster_on_slow_release).is_lt());
    assert!(consistent.compare(&failed).is_lt());
}

fn overlay_route(base: &[RouteEdit], edits: &[RouteEdit]) -> Vec<RouteEdit> {
    let mut bounds: Vec<_> = base.iter().chain(edits).flat_map(|edit| [edit.0, edit.1]).collect();
    bounds.sort_by(f32::total_cmp);
    bounds.dedup();
    let mut cursors = [0, 0];
    let mut result: Vec<RouteEdit> = Vec::with_capacity(base.len() + edits.len());
    for pair in bounds.windows(2) {
        let [start, end] = [pair[0], pair[1]];
        let [current, change] = std::array::from_fn(|i| {
            let rows = [base, edits][i];
            while rows.get(cursors[i]).is_some_and(|edit| start >= edit.1) { cursors[i] += 1; }
            rows.get(cursors[i]).copied().filter(|edit| start >= edit.0)
        });
        let Some(mut edit) = change.filter(|row| row.2 >= 0.).or(current).or(change) else { continue; };
        edit.8 = change.and_then(|row| row.8).or(current.and_then(|row| row.8));
        let previous = current.and_then(|row| row.9);
        let replacement = change.and_then(|row| row.9);
        let steering = replacement.filter(|rules| rules.stability.is_some() || rules.drift.is_some())
            .or(previous).unwrap_or_default();
        let brake_release = replacement.and_then(|rules| rules.brake_release).or_else(|| {
            // A new explicit pedal pair owns the service brake on this span.
            // A gear or stability edit alone leaves the previous pedal rule active.
            if change.is_some_and(|row| row.2 >= 0.) { None }
            else { previous.and_then(|rules| rules.brake_release) }
        });
        edit.9 = (steering.stability.is_some() || steering.drift.is_some() || brake_release.is_some())
            .then_some(EditFeedback { brake_release, ..steering });
        if let Some(last) = result.last_mut() {
            if last.1 == start {
                edit.0 = last.0;
                edit.1 = last.1;
                if *last == edit {
                    last.1 = end;
                    continue;
                }
            }
        }
        edit.0 = start;
        edit.1 = end;
        result.push(edit);
    }
    result
}

fn worst_finish(times: &[f64]) -> f64 {
    times.iter().copied().fold(0., f64::max)
}

fn change_track_window(track: &mut Track, start: usize, original: &[([f32; 5], [f32; 2])], edit: [f32; 2]) {
    let span = (original.len() - 1) as f32;
    let left_wheel = track.wheels.iter().map(|wheel| wheel[1]).fold(0., f32::min);
    let right_wheel = track.wheels.iter().map(|wheel| wheel[1]).fold(0., f32::max);
    for (i, &(mut row, mut edge)) in original.iter().enumerate() {
        let taper = (4. * (i as f32 / span).min(1. - i as f32 / span)).min(1.);
        let lateral = (edit[0] * taper).max((edge[0] - left_wheel + 0.05).min(0.))
            .min((edge[1] - right_wheel - 0.05).max(0.));
        row[0] += row[2] * lateral;
        row[1] += row[3] * lateral;
        row[4] = (row[4] + edit[1] * taper).max(0.);
        edge[0] -= lateral;
        edge[1] -= lateral;
        track.road[start + i] = row;
        track.edges[start + i] = edge;
    }
}

fn corner_curve(values: [f32; 5], fraction: f32) -> f32 {
    let slot = fraction * 4.;
    let index = (slot.floor() as usize).min(3);
    let t = slot - index as f32;
    let weight = t * t * (3. - 2. * t);
    values[index] + (values[index + 1] - values[index]) * weight
}

fn apply_corner_profile(track: &mut Track, start: usize, original: &[([f32; 5], [f32; 2])], params: [f32; 6],
                        knots: Option<[f32; 5]>) {
    let span = (original.len() - 1) as f32;
    let left = track.wheels.iter().map(|w| w[1]).fold(0., f32::min);
    let right = track.wheels.iter().map(|w| w[1]).fold(0., f32::max);
    for (i, &(mut row, edge)) in original.iter().enumerate() {
        let t = knots.map_or(i as f32 / span, |knots| {
            let phase = (start + i) as f32;
            let k = knots.partition_point(|&knot| knot <= phase).saturating_sub(1).min(3);
            let t = ((phase - knots[k]) / (knots[k + 1] - knots[k])).clamp(0., 1.);
            (k as f32 + t) * 0.25
        });
        let lateral = corner_curve([0., params[0], params[1], params[2], 0.], t)
            .max((edge[0] - left).min(0.)).min((edge[1] - right).max(0.));
        row[0] += row[2] * lateral;
        row[1] += row[3] * lateral;
        row[4] = (row[4] + corner_curve([0., params[3], params[4], params[5], 0.], t)).max(0.);
        track.road[start + i] = row;
        track.edges[start + i] = edge.map(|v| v - lateral);
    }
}

fn corner_sectors(trace: &[RouteTrace]) -> Vec<[f32; 2]> {
    let braking = |row: &RouteTrace| (row.speed > 2. && row.brake_command > 0.02)
        || (row.speed > 12. && (row.gas_command < 0.85 || row.edge_speed > 0.07));
    let mut sectors = Vec::<([f32; 2], f32, f32)>::new();
    for run in trace.chunk_by(|a, b| braking(a) == braking(b)) {
        if run.len() < 8 || !braking(&run[0]) { continue; }
        let from = run[0].command_phase;
        let to = run.last().unwrap().phase;
        let min_speed = run.iter().map(|r| r.speed).fold(run[0].speed, f32::min);
        if let Some((span, _, lowest)) = sectors.last_mut()
            && from - span[1] <= 6.
        {
            span[1] = to;
            *lowest = lowest.min(min_speed);
        } else {
            sectors.push(([from, to], run[0].speed, min_speed));
        }
    }
    sectors.sort_by(|a, b| (b.1 - b.2).total_cmp(&(a.1 - a.2)));
    sectors.into_iter().filter(|(span, _, _)| span[1] - span[0] >= 2.).map(|row| row.0).collect()
}

#[cfg(any(test, all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
fn pedals_for_force(force: f64, drive: f64, service: f64, overlap: f64) -> [f64; 2] {
    let drive = drive.max(0.01);
    let service = service.max(0.01);
    let gas = (force / drive).clamp(0., 1.);
    let brake = (-force / service).clamp(0., 1.);
    let common = ((1. - gas) * drive).min((1. - brake) * service) * overlap;
    [(gas + common / drive).min(1.), (brake + common / service).min(1.)]
}

#[test]
fn overlap_preserves_the_requested_net_wheel_force() {
    for force in [-7., -4., 0., 2., 4.] {
        let [gas, brake] = pedals_for_force(force, 4., 7., 0.7);
        assert!((gas * 4. - brake * 7. - force).abs() < 1e-12);
        assert!((0. ..=1.).contains(&gas) && (0. ..=1.).contains(&brake));
        if force > -7. && force < 4. { assert!(gas > 0. && brake > 0.); }
    }
}

fn automatic_route_windows(trace: &[RouteTrace], finish: f32, failed: bool, shape_braking: bool) -> Vec<Vec<RouteEdit>> {
    let needs_search = |row: &RouteTrace| row.gas_command < 0.94 || row.brake_command > 0.03
        || row.edge_steer.abs() > 0.02 || row.edge_speed > 0.03;
    let mut spans: Vec<_> = trace.chunk_by(|a, b| needs_search(a) == needs_search(b))
        .filter(|rows| rows.len() >= 6 && needs_search(&rows[0]))
        .map(|rows| (rows[0].command_phase, rows.last().unwrap().phase))
        .filter(|&(start, end)| start > 2. && end > start)
        .collect();
    if failed && trace.len() >= 6 {
        spans.insert(0, (trace[trace.len().saturating_sub(42)].command_phase, trace.last().unwrap().phase));
    }
    let mut windows = Vec::new();
    if shape_braking {
        let mut corners: Vec<_> = spans.iter().copied().collect();
        corners.sort_by(|(a, b), (c, d)| (d - c).total_cmp(&(b - a)));
        for (from, to) in corners.into_iter().take(8) {
            let start = (from - 1.5).max(0.);
            let end = (to + 3.).min(finish);
            let length = to - from;
            if end - to < 0.1 || length < 0.5 { continue; }
            for entry in [0.45, 0.72, 0.95] {
                let split = from + entry * length;
                for (line, pressure) in [(-0.32, 0.50), (0., 0.33), (0.32, 0.50), (0., 0.67)] {
                    let release = (split + 0.34 * length).min(end - 0.05);
                    for gas in [0., 0.35, 0.75] {
                        let line = if gas > 0. && line == 0. { if entry < 0.7 { -0.20 } else { 0.20 } } else { line };
                        windows.push(vec![
                            RouteEdit(start, split, 1., 0., false, 0., 0., line, None, None),
                            RouteEdit(split, release, gas, pressure, false, 0., 0., line, None, None),
                            RouteEdit(release, end, 1., 0., false, 0., 0., -line * 0.5, None, None),
                        ]);
                    }
                }
            }
            for line in [-0.4, -0.2, 0., 0.2, 0.4] {
                windows.push(vec![RouteEdit(start, end, 1., 0., false, 0., 0., line, None, None)]);
            }
            if let Some(gear) = trace.iter().find(|row| row.command_phase >= from).map(|row| row.gear)
                && gear > 1
            {
                for entry in [0.35, 0.65, 0.9] {
                    let request = from + entry * length;
                    let release = (request + 0.42 * length).min(end);
                    let lower = (gear - 1) as u8;
                    windows.push(vec![RouteEdit(request, release, -1., 0., false, 0., 0., 0., Some(GearRequest::Spatial(lower)), None)]);
                }
            }
        }
    }
    for (start, end) in spans {
        let middle = (start + end) * 0.5;
        for (a, b) in [(start, end), (start, middle), (middle, end), (start - 2., start + 1.), (start - 1., end + 1.)] {
            let (a, b) = (a.max(0.), b.min(finish));
            if b - a < 0.1 { continue; }
            for (gas, brake, steer, clutch, line, handbrake) in [
                (1., 0., 0., 0., 0., false), (0.7, 0., 0., 0., 0., false),
                (0., 0.15, 0., 0., 0., false), (0., 0.35, 0., 0., 0., false),
                (0., 0.60, 0., 0., 0., false), (1., 0., 0., 0., -0.20, false),
                (1., 0., 0., 0., 0.20, false), (1., 0., -0.025, 0., 0., false),
                (1., 0., 0.025, 0., 0., false), (1., 0., 0., 0.4, 0., false),
                (0., 0.35, 0., 0.8, 0., false), (0., 0.2, 0., 0., 0., true),
                (0.85, 0., -0.015, 0., -0.20, false), (0.85, 0., 0.015, 0., 0.20, false),
            ] {
                windows.push(vec![RouteEdit(a, b, gas, brake, handbrake, steer, clutch, line, None, None)]);
                if windows.len() == 512 { return windows; }
            }
        }
    }
    windows
}

fn moving_control_pulses(trace: &[RouteTrace], after_launch: usize, phase: usize) -> [Vec<RouteEdit>; 3] {
    let mut pulses: [Vec<RouteEdit>; 3] = Default::default();
    let braking = |row: &RouteTrace| row.speed > 8. && row.brake_command > 0.03;
    let mut last_brake_entry = None;
    for (i, pair) in trace.windows(2).enumerate() {
        let [previous, current] = [&pair[0], &pair[1]];
        let entering = !braking(previous) && braking(current);
        let leaving = braking(previous) && !braking(current);
        if entering { last_brake_entry = Some(i); }
        let established_braking = leaving && last_brake_entry.is_some_and(|start| i - start >= 6);
        let shift = current.gear != previous.gear;
        if !(entering || established_braking || shift) { continue; }
        let dither = if phase == 0 { 0 } else { phase.div_ceil(2) as isize * if phase % 2 == 0 { 1 } else { -1 } };
        for offset in [-12, -4, 0, 6, 14].map(|offset| offset + dither) {
            let Some(start) = (i + 1).checked_add_signed(offset) else { continue; };
            let Some(state) = trace.get(start).filter(|row| start >= after_launch && row.speed > 5.) else { continue; };
            for ticks in [3, 6, 12, 16].map(|ticks| ticks + phase % 3) {
                let Some(end) = trace.get(start + ticks) else { continue; };
                let (a, b) = (state.command_phase, end.command_phase);
                if b <= a { continue; }
                let entry = |gas, brake, handbrake, steer, clutch|
                    RouteEdit(a, b, gas, brake, handbrake, steer, clutch, 0., None, None);
                if established_braking || shift {
                    for clutch in [0.25, 0.55, 1.] {
                        pulses[0].push(entry(1., 0., false, 0., clutch));
                    }
                }
                if entering && ticks < 16 {
                    if phase != 0 {
                        for brake in [0.50, 0.575, 0.65, 1.] {
                            pulses[1].push(entry(0., brake, false, 0., 0.));
                        }
                    }
                    for (gas, brake) in [(0., 0.), (0., 0.2), (1., 0.)] {
                        for steer in [-0.04, 0., 0.04] {
                            pulses[1].push(entry(gas, brake, true, steer, 0.));
                        }
                    }
                    for (gas, steer) in [(0., 0.), (1., -0.04), (1., 0.), (1., 0.04)] {
                        pulses[2].push(entry(gas, 0., true, steer, 1.));
                    }
                }
            }
        }
    }
    for family in &mut pulses {
        family.sort_by(|a, b| [a.0, a.1, a.2, a.3, a.5, a.6].into_iter()
            .zip([b.0, b.1, b.2, b.3, b.5, b.6])
            .map(|(a, b)| a.total_cmp(&b)).find(|&order| order.is_ne()).unwrap_or(std::cmp::Ordering::Equal));
        family.dedup();
    }
    pulses
}

fn compatible_windows(mut left: &[RouteEdit], mut right: &[RouteEdit]) -> bool {
    while let (Some(a), Some(b)) = (left.first(), right.first()) {
        if a.0 < b.1 && b.0 < a.1 && (a.2 >= 0. && b.2 >= 0. || a.8.is_some() && b.8.is_some()
            || a.9.is_some() && b.9.is_some()) {
            return false;
        }
        if a.1 <= b.1 { left = &left[1..]; } else { right = &right[1..]; }
    }
    true
}

fn transition_value(
    edits: &[RouteEdit], cursor: usize, phase: f32, strength: f32,
    value: impl Fn(&RouteEdit) -> f32,
) -> f32 {
    let Some(edit) = edits.get(cursor).filter(|edit| phase >= edit.0) else { return 0.; };
    let current = value(edit);
    if strength == 0. || transition_gap(edit) {
        return current;
    }
    let (mut first, mut last) = (cursor, cursor);
    while first > 0 && joined_transition(&edits[first - 1], &edits[first]) { first -= 1; }
    while last + 1 < edits.len() && joined_transition(&edits[last], &edits[last + 1]) { last += 1; }
    let (start, end) = (edits[first].0, edits[last].1);
    let previous = first.checked_sub(1).and_then(|i| edits.get(i)).filter(|prev| prev.1 == start && !transition_gap(prev));
    let next = edits.get(last + 1).filter(|next| next.0 == end && !transition_gap(next));
    crate::fleet::mml_fleet_steering_transition(
        phase, start, end, strength, previous.map_or(-current, &value), current, next.map_or(-current, value),
    )
}

fn transition_gap(row: &RouteEdit) -> bool {
    row.8.is_some_and(GearRequest::tick_only) && row.2 < 0. && row.7 == 0. && row.9.is_none()
}

fn joined_transition(a: &RouteEdit, b: &RouteEdit) -> bool {
    a.1 == b.0 && (a.8.is_some_and(GearRequest::tick_only) || b.8.is_some_and(GearRequest::tick_only))
        && !transition_gap(a) && !transition_gap(b) && [a.2, a.3, a.5, a.6, a.7] == [b.2, b.3, b.5, b.6, b.7]
        && a.4 == b.4 && a.9 == b.9
}

fn policy_boundary(incumbent: &[RouteEdit], candidate: &[RouteEdit]) -> f32 {
    let diff = |a: f32, b: f32| a.to_bits() ^ b.to_bits();
    let same = incumbent.iter().zip(candidate).take_while(|(a, b)| {
        let controls = diff(a.0, b.0) | diff(a.1, b.1) | diff(a.2, b.2)
            | diff(a.3, b.3) | diff(a.5, b.5) | diff(a.6, b.6) | diff(a.7, b.7);
        controls == 0 && a.4 == b.4 && a.8 == b.8 && a.9 == b.9
    }).count();
    let old = incumbent.get(same).map_or(f32::INFINITY, |edit| edit.0);
    let new = candidate.get(same).map_or(f32::INFINITY, |edit| edit.0);
    let first = old.min(new);
    // A changed neighbor can alter the entire joined predecessor span.
    let Some(mut previous) = same.checked_sub(1).filter(|&i| incumbent[i].1 == first) else { return first; };
    while previous > 0 && joined_transition(&incumbent[previous - 1], &incumbent[previous]) {
        previous -= 1;
    }
    incumbent[previous].0
}

fn blend_route_window(base: &[RouteEdit], window: &[RouteEdit], strength: f32) -> Vec<RouteEdit> {
    let mut result = Vec::new();
    let weight = f64::from(strength);
    let blend = |old: f32, new: f32| (f64::from(old) * (1. - weight) + f64::from(new) * weight) as f32;
    for &change in window {
        let mut start = change.0;
        let span = |first, last| {
            let mut part = change;
            (part.0, part.1) = (first, last);
            part
        };
        let first_overlap = base.partition_point(|old| old.1 <= change.0);
        for old in base[first_overlap..].iter().take_while(|old| old.0 < change.1) {
            let first = old.0.max(start);
            let last = old.1.min(change.1);
            if start < first {
                result.push(span(start, first));
            }
            let mut part = span(first, last);
            if old.2 >= 0. && change.2 >= 0. {
                part.2 = blend(old.2, change.2);
                part.3 = blend(old.3, change.3);
                part.4 = if strength < 0.5 { old.4 } else { change.4 };
                part.5 = blend(old.5, change.5);
                part.6 = blend(old.6, change.6);
                part.7 = blend(old.7, change.7);
            }
            result.push(part);
            start = last;
        }
        if start < change.1 {
            result.push(span(start, change.1));
        }
    }
    result
}

#[cfg(test)]
#[test]
fn policy_boundary_rewinds_to_the_start_of_a_joined_transition() {
    let edit = |start, end, tick| RouteEdit(start, end, 1., 0., false, 0., 0., 0.3,
        Some(GearRequest::Timed { gear: 2, tick }), None);
    let incumbent = [edit(10., 11., 23), edit(11., 12., 24), edit(12., 13., 25)];
    let mut candidate = incumbent;
    candidate[2].7 = 0.6;
    assert_eq!(policy_boundary(&incumbent, &candidate), 10.);
    assert_ne!(transition_value(&incumbent, 0, 10.1, 0.75, |edit| edit.7),
               transition_value(&candidate, 0, 10.1, 0.75, |edit| edit.7));
}

#[cfg(test)]
#[test]
fn partial_edits_keep_the_interval_and_independent_channels() {
    let second = Some(GearRequest::Spatial(2));
    let base = [RouteEdit(2., 4., 0., 0.5, false, 0., 0., 0., second, None)];
    let change = [RouteEdit(1., 3., 1., 0., true, 0.5, 0., -0.5, None, None)];
    let plan = overlay_route(&base, &blend_route_window(&base, &change, 0.25));
    assert_eq!(plan.len(), 3);
    assert!(plan[0] == RouteEdit(1., 2., 1., 0., true, 0.5, 0., -0.5, None, None));
    assert!(plan[1] == RouteEdit(2., 3., 0.25, 0.375, false, 0.125, 0., -0.125, second, None));
    assert!(plan[2] == RouteEdit(3., 4., 0., 0.5, false, 0., 0., 0., second, None));
}

#[cfg(test)]
#[test]
fn route_overrides_span_multiple_incumbent_segments() {
    let edit = |start, end, gas| RouteEdit(start, end, gas, 0., false, 0., 0., 0., None, None);
    let base = [edit(1., 3., 0.4), edit(5., 8., 0.7)];
    let overrides = [edit(0., 0.5, 1.), edit(2., 6., 1.), edit(7., 9., 0.)];
    let plan = overlay_route(&base, &overrides);
    let gas: Vec<_> = plan.iter().map(|row| (row.0, row.1, row.2)).collect();
    assert_eq!(gas, [(0., 0.5, 1.), (1., 2., 0.4), (2., 6., 1.), (6., 7., 0.7), (7., 9., 0.)]);
}

#[cfg(test)]
#[test]
fn gear_windows_keep_existing_pedals_and_survive_refinement() {
    let base = [RouteEdit(2., 4., 0.6, 0., false, 0.1, 0., 0., None, None)];
    let gear = overlay_shift(&base, 1., 3., 2);
    let values = |rows: &[RouteEdit]| rows.iter().map(|row| (row.0, row.1, row.2, row.8.map(|gear| gear.at(0)))).collect::<Vec<_>>();
    assert_eq!(values(&gear), [(1., 2., -1., Some(2)), (2., 3., 0.6, Some(2)), (3., 4., 0.6, None)]);
    let refinement = [RouteEdit(1., 3., 0.9, 0., false, 0.1, 0., 0., None, None)];
    let combined = overlay_route(&gear, &refinement);
    assert_eq!(values(&combined), [(1., 3., 0.9, Some(2)), (3., 4., 0.6, None)]);
    assert!(compatible_windows(&gear[..1], &refinement));
    assert!(!compatible_windows(&gear, &refinement));
    assert!(!compatible_windows(&gear[..1], &gear[..1]));
}

#[test]
fn pedal_replacement_clears_the_old_brake_rule_on_its_span() {
    let rule = crate::fleet::BrakeRelease::new(15., 25., 0.6);
    let stability = crate::fleet::Stability { onset_deg: 6., full_deg: 17., steering: 0.2, throttle_cut: 0. };
    let feedback = Some(EditFeedback { stability: Some(stability), brake_release: Some(rule), ..Default::default() });
    let gear = Some(GearRequest::Spatial(2));
    let base = [RouteEdit(1., 5., 0., 0., false, 0., 0., 0., gear, feedback)];
    let power = RouteEdit(2., 4., 1., 0., false, 0., 0., 0., None, None);
    let plan = overlay_route(&base, &[power]);
    assert_eq!(plan.len(), 3);
    assert!(plan[0].9 == feedback && plan[2].9 == feedback);
    assert!(plan[1].9 == Some(stability.into()) && plan[1].8 == gear);
    assert_eq!([plan[1].2, plan[1].3], [1., 0.]);

    let shift = RouteEdit(2., 4., -1., 0., false, 0., 0., 0., Some(GearRequest::Spatial(3)), None);
    assert!(overlay_route(&base, &[shift])[1].9 == feedback);
    let simultaneous = RouteEdit(2., 4., 0.7, 0., false, 0., 0., 0., None,
        Some(EditFeedback { brake_release: Some(rule), ..Default::default() }));
    let mixed = overlay_route(&base, &[simultaneous]);
    assert_eq!(mixed[1].2, 0.7);
    assert!(mixed[1].9 == feedback);
}

#[cfg(test)]
#[test]
fn time_gate_survives_spatial_pedal_overlays() {
    let gear = GearRequest::Timed { gear: 2, tick: 120 };
    let timed = [RouteEdit(1., 4., -1., 0., false, 0., 0., 0., Some(gear), None)];
    let pedals = [RouteEdit(2., 3., 0., 0.8, false, 0., 0., 0., None, None)];
    let plan = overlay_route(&timed, &pedals);
    assert_eq!(plan.len(), 3);
    for row in plan {
        let gear = row.8.unwrap();
        assert_eq!([gear.at(119), gear.at(120), gear.at(121)], [0, 2, 2]);
        assert!(gear.valid(3, 121));
        assert!(!gear.valid(3, 120));
    }

    let pedals = [RouteEdit(2., 5., 0., 0.8, false, 0.25, 0., 0., None, None)];
    let plan = overlay_route(&pedals, &timed);
    for phase in [1.75, 2., 2.25, 3., 3.9, 4.2, 4.95] {
        let steer = |rows: &[RouteEdit]| {
            let cursor = rows.partition_point(|row| row.1 <= phase);
            transition_value(rows, cursor, phase, 0.75, |row| row.5)
        };
        assert_eq!(steer(&pedals), steer(&plan));
    }
}

#[derive(Serialize)]
pub struct RouteEvaluation {
    time_s: Option<f64>,
    #[serde(skip)]
    start_crossing_s: Option<f64>,
    #[serde(skip)]
    start_crossing_speed_m_s: Option<f64>,
    progress_index: f32,
    tick: usize,
    first_off_asphalt: Option<usize>,
    peak_sideslip_deg: f32,
    gates_crossed: usize,
    #[serde(skip_serializing_if = "Option::is_none")]
    split_time_s: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    missed_split_s: Option<f64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    trace: Option<Vec<RouteTrace>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    min_clearance_m: Option<f32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    first_outside_edges: Option<usize>,
    #[serde(skip_serializing_if = "Option::is_none")]
    wheel_minimum_m: Option<[f32; WHEELS]>,
    #[serde(skip_serializing_if = "Option::is_none")]
    tracking: Option<crate::fleet::TrackingScore>,
}

#[derive(Clone)]
struct PolicyCheckpoint {
    state: State,
    memory: crate::fleet::State,
    previous: [f32; 2],
    phase: f32,
    max_phase: f32,
    cursor: usize,
    coupling: f32,
    tick: usize,
    progress: f32,
    peak_slip: f32,
    gates: usize,
    wheel_minimum_m: Option<[f32; WHEELS]>,
    tracking: crate::fleet::TrackingError,
}

enum PolicyReplay<'a> {
    Full,
    Timed(usize),
    Capture(&'a mut Vec<PolicyCheckpoint>),
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    CaptureAfterGate(usize, &'a mut Option<PolicyCheckpoint>),
    Continue(&'a [RouteEdit], &'a [PolicyCheckpoint]),
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    Observed(&'a PolicyCheckpoint),
}

enum CheckpointCapture<'a> {
    Stride(&'a mut Vec<PolicyCheckpoint>),
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    AfterGate(usize, &'a mut Option<PolicyCheckpoint>),
}

impl CheckpointCapture<'_> {
    fn wants(&self, tick: usize, gates: usize) -> bool {
        match self {
            Self::Stride(_) => tick.is_multiple_of(16),
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            Self::AfterGate(gate, snapshot) => gates > *gate && snapshot.is_none(),
        }
    }

    fn save(&mut self, checkpoint: PolicyCheckpoint) {
        match self {
            Self::Stride(snapshots) => snapshots.push(checkpoint),
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            Self::AfterGate(_, snapshot) => **snapshot = Some(checkpoint),
        }
    }
}

#[derive(Serialize)]
#[cfg_attr(test, derive(Default))]
struct RouteTrace {
    position: [f32; 2],
    elevation: f32,
    body_axes: Axes,
    wheel_positions: [V3; WHEELS],
    wheel_loaded: [bool; WHEELS],
    forward: [f32; 2],
    velocity: [f32; 2],
    yaw_rate: f32,
    phase: f32,
    command_phase: f32,
    line_bias: f32,
    speed: f32,
    rpm: f64,
    gear: usize,
    selected_gear: usize,
    steer: f32,
    clutch: f32,
    steer_command: f32,
    edge_steer: f32,
    edge_speed: f32,
    #[serde(skip_serializing_if = "Option::is_none")]
    edge_projection: Option<crate::fleet::EdgeForecast>,
    #[serde(skip_serializing_if = "Option::is_none")]
    edge_pedal_request: Option<[f32; 2]>,
    gas_command: f32,
    brake_command: f32,
    clutch_command: f32,
    handbrake: bool,
    wheel_clearance_m: [[f32; 2]; WHEELS],
}

#[derive(Deserialize)]
struct WheelWitness {
    phase: f32,
    wheels: [V3; WHEELS],
}

#[derive(Deserialize)]
struct WheelForecast {
    phase: f32,
    wheel_clearance_m: [[f32; 2]; WHEELS],
}

#[derive(Deserialize)]
pub struct WheelAudit {
    native: Vec<WheelWitness>,
    forecast: Vec<WheelForecast>,
}

#[derive(Deserialize, Serialize)]
pub struct WheelMatch {
    phase: f32,
    native_m: [[f32; 2]; WHEELS],
    forecast_m: Option<[[f32; 2]; WHEELS]>,
}

#[derive(Serialize)]
pub struct AuditStep {
    position: V3,
    velocity: V3,
    angular: V3,
    forward: V3,
    axes: Axes,
    rpm: f64,
    clutch: f32,
    gear: usize,
    selected: usize,
    gearbox_flags: u32,
    steer: f32,
    load: [f32; WHEELS],
    wheel_velocity: [V3; WHEELS],
    wheel_direction: [V3; WHEELS],
    ground: [V3; WHEELS],
    wheel_hub: [V3; WHEELS],
    wheel_normal: [V3; WHEELS],
    wheel_length: [f32; WHEELS],
    wheel_material: [u8; WHEELS],
    wheel_bottomed: Option<[bool; WHEELS]>,
    wheel_spinning: [bool; WHEELS],
    wheel_spin_ramp: [f32; WHEELS],
    roughness_travel: [f32; WHEELS],
    roughness_offset: [f32; WHEELS],
}

impl From<&State> for AuditStep {
    fn from(state: &State) -> Self {
        Self {
            position: state.position,
            velocity: state.velocity,
            angular: state.angular,
            forward: state.axes[2],
            axes: state.axes,
            rpm: state.rpm,
            clutch: state.clutch,
            gear: state.gear,
            selected: state.selected,
            gearbox_flags: state.gearbox_flags,
            steer: state.steer,
            load: state.contacts.load,
            wheel_velocity: state.contacts.velocity,
            wheel_direction: state.contacts.rolling,
            ground: state.contacts.ground,
            wheel_hub: state.contacts.hubs,
            wheel_normal: state.contacts.normals,
            wheel_length: state.contacts.length,
            wheel_material: state.contacts.material,
            wheel_bottomed: state.wheel_bottomed,
            wheel_spinning: state.wheel_spinning,
            wheel_spin_ramp: state.wheel_spin_ramp,
            roughness_travel: state.roughness.travel,
            roughness_offset: state.contacts.offset,
        }
    }
}

impl Scene {
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub fn from_calibrated_bytes(encoded: &[u8]) -> Result<Self, Box<dyn std::error::Error>> {
        let mut scene: Self = serde_json::from_slice(encoded)?;
        scene.validate()?;
        scene.road_index = RoadIndex::new(&scene.triangles);
        Ok(scene)
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(crate) fn cuda_observation(
        &self, words: &[u32; 171], rng: [u32; WHEELS], spin_ramps: [f32; WHEELS],
        previous_speed: Option<f32>, driver: PreviewMemory, plans: &[Vec<RouteEdit>],
    ) -> Result<serde_json::Value, Box<dyn std::error::Error>> {
        let state = self.observed_state(words, rng, spin_ramps, previous_speed, driver, plans)?;
        Ok(serde_json::json!({"state": state, "initial_pedal": driver.pedal}))
    }

    fn observed_state(
        &self, words: &[u32; 171], rng: [u32; WHEELS], spin_ramps: [f32; WHEELS],
        previous_speed: Option<f32>, driver: PreviewMemory, plans: &[Vec<RouteEdit>],
    ) -> Result<State, Box<dyn std::error::Error>> {
        let brakes = self.brakes.as_ref().ok_or("missing brake calibration")?;
        let mut state = State::from_native_words(words, rng, spin_ramps, brakes, driver.previous_brake);
        state.previous_speed = previous_speed;
        self.validate_observed_state(&state, driver, plans)?;
        Ok(state)
    }

    fn validate_observed_state(&self, state: &State, driver: PreviewMemory, plans: &[Vec<RouteEdit>])
        -> Result<(), Box<dyn std::error::Error>> {
        let track = self.track.as_ref().ok_or("missing surveyed track")?;
        if !self.asphalt_only || !self.preview_tracking || !self.secondary_controls
            || self.adaptive_steering || driver.station as usize >= track.road.len()
            || !(0. ..track.road.len() as f32).contains(&driver.phase)
            || !(-1. ..=1.).contains(&driver.pedal) || !(0. ..=1.).contains(&driver.previous_brake)
            || state.wheel_spin_ramp.iter().any(|ramp| !ramp.is_finite())
            || plans.iter().any(|plan| !valid_route_edits(plan, (track.road.len() - 1) as f32,
                self.ratios.len() - 1, usize::MAX))
        {
            return Err("unsupported live preview state or policy".into());
        }
        if !(1..self.ratios.len()).contains(&state.gear) || !(1..self.ratios.len()).contains(&state.selected)
            || state.position.into_iter().chain(state.velocity).chain(state.angular).chain(state.axes.into_iter().flatten())
                .any(|value| !value.is_finite())
            || !state.speed.is_finite() || state.speed < 0.
            || state.previous_speed.is_some_and(|speed| !speed.is_finite() || speed < 0.)
        {
            return Err("invalid moving observation".into());
        }
        let station = driver.station as usize;
        let [x, z, ..] = track.road[station];
        let distance = |i: usize| (track.road[i][0] - x).hypot(track.road[i][1] - z);
        let reach = track.edges[station][0].abs().max(track.edges[station][1].abs())
            + distance(station.saturating_sub(2)) + distance((station + 2).min(track.road.len() - 1));
        if (driver.phase - station as f32).abs() > 2. || (state.position[0] - x).hypot(state.position[2] - z) > reach {
            return Err("observed tracking station does not match the vehicle pose".into());
        }
        Ok(())
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(crate) fn cuda_guard_reference(
        &self, packed: &serde_json::Value, driver: PreviewMemory, actions: &[PreviewAction],
        plan: &[RouteEdit], gate: crate::route_bound::Gate, shift: &crate::fleet::ShiftModel, horizon: usize, transition: f32,
    ) -> Result<Vec<(Vec<PreviewStep>, Option<usize>, Option<f32>)>, Box<dyn std::error::Error>> {
        let state: State = serde_json::from_value(packed["state"].clone())?;
        let release = RouteRelease { rng: state.roughness.rng, state: Some(state), initial_pedal: driver.pedal, driver: Some(driver) };
        let request = WholeRoute { gates: vec![gate], split_limit: None, max_ticks: horizon,
            measure_wheel_clearance: true, shift_model: shift.clone(), plans: vec![], launches: vec![],
            trace_policy: None, initial_pedal: driver.pedal, steering_transition: transition, tick_brake: None };
        let plans = [plan.to_vec()];
        actions.iter().map(|action| {
            let rows = self.evaluate_policy_batch(&request, &plans, &[], Some(0), Some(&release),
                Some((std::slice::from_ref(action), transition, horizon)), None)?;
            let row = rows.into_iter().next().ok_or("missing CPU guard trace")?;
            let steps = row.trace.unwrap_or_default().into_iter().map(|sample| PreviewStep {
                xyz: [sample.position[0], sample.elevation, sample.position[1]], speed: sample.speed,
                controls: [sample.steer_command, sample.gas_command, sample.brake_command, sample.clutch_command],
                selected_gear: sample.selected_gear as u32,
            }).collect();
            Ok((steps, row.first_off_asphalt, row.min_clearance_m))
        }).collect()
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub(crate) fn valid_cuda_guard(driver: PreviewMemory, plan: &[RouteEdit], actions: &[PreviewAction],
                                  horizon: usize, transition: f32, gear_count: usize) -> bool {
        (0. ..=1.).contains(&transition) && driver.cursor as usize <= plan.len()
            && driver.brake_ramp.is_finite()
            && actions.iter().all(|action| action.valid(horizon) && usize::from(action.gear) <= gear_count)
    }

    pub fn from_native_capture(
        mut setup: serde_json::Value, words: &[u32; 171], seed: u32, spin_ramps: [f32; WHEELS],
    ) -> Result<(Self, Vec<u8>), Box<dyn std::error::Error>> {
        let brakes: Brakes = serde_json::from_value(setup["brakes"].clone())?;
        let rng = std::array::from_fn(|i| seed.wrapping_add((i as u32).wrapping_mul(0x9e3779b9)));
        let state = State::from_native_words(words, rng, spin_ramps, &brakes, 0.);
        setup["initial"] = serde_json::to_value(state)?;
        setup["roughness_rng"] = serde_json::to_value(rng)?;
        setup["seed"] = seed.into();
        let encoded = serde_json::to_vec(&setup)?;
        let mut scene: Self = serde_json::from_value(setup)?;
        scene.validate()?;
        scene.road_index = RoadIndex::new(&scene.triangles);
        Ok((scene, encoded))
    }
}

fn length(squared: f32) -> f32 {
    if squared < 1e-8 { 0.0 } else { squared.sqrt() }
}

impl Scene {
    fn clutch_limit(&self, pedal: f32) -> f32 {
        let input = 1. - pedal;
        match self.brakes.as_ref().and_then(|brakes| brakes.clutch_linearity) {
            Some(linearity) if self.secondary_controls => (linearity * pedal + input) * input,
            _ => input,
        }
    }

    pub fn evaluate_route(&self, request: WholeRoute) -> Result<Vec<RouteEvaluation>, &'static str> {
        self.evaluate_policies(&request, &request.plans, &request.launches, request.trace_policy, None)
    }

    fn loaded_pace_grip(&self) -> crate::fleet_speed::LoadedGrip {
        let weight = f64::from(self.chassis.gravity[1].abs());
        let load = self.initial.contacts.load.map(|load| f64::from(load.max(0.)));
        let total = load.iter().sum::<f64>();
        let static_load = if total > 0. { load.map(|load| weight * load / total) } else { [weight * 0.25; 4] };
        let arms = self.wheels.each_ref().map(|wheel| f64::from(wheel.mount[2]));
        let rear = arms.into_iter().fold(f64::INFINITY, f64::min);
        let front = arms.into_iter().fold(f64::NEG_INFINITY, f64::max);
        let distribution = |z: f64| ((z - rear) / (front - rear).max(0.1)).clamp(0., 1.);
        let front_share = arms.map(distribution);
        let front_weight = front_share.iter().sum::<f64>().max(0.1);
        let rear_weight = (4. - front_weight).max(0.1);
        let aero_load = std::array::from_fn(|i| {
            let front = front_share[i] / front_weight;
            let rear = (1. - front_share[i]) / rear_weight;
            self.chassis.downforce_per_density.iter().zip(&self.chassis.aero_points).map(|(&coefficient, point)| {
                let fraction = distribution(f64::from(point[2]));
                f64::from(coefficient * crate::impulse::AIR_DENSITY) * (front * fraction + rear * (1. - fraction))
            }).sum()
        });
        let tyres = self.surfaces.get(1).and_then(Option::as_ref).map_or(
            [[f64::from(self.side_grip), f64::from(self.long_grip), f64::from(self.force_limit)]; 4],
            |surface| surface.tyres.map(|t| [f64::from(t.lateral), f64::from(t.longitudinal), f64::from(t.force_cap)]),
        );
        crate::fleet_speed::LoadedGrip { mass: f64::from(self.chassis.mass), static_load, aero_load, tyres }
    }

    pub fn longitudinal_model(&self) -> Result<crate::fleet::LongitudinalModel, &'static str> {
        let brakes = self.brakes.as_ref().ok_or("longitudinal feedback requires measured brakes")?;
        let grip = self.loaded_pace_grip();
        let model = crate::fleet::LongitudinalModel {
            wheels: std::array::from_fn(|i| {
                let [lateral, longitudinal, cap] = grip.tyres[i];
                [grip.static_load[i] / grip.mass, grip.aero_load[i] / grip.mass, lateral,
                    longitudinal, cap / grip.mass, f64::from(brakes.max_force[i]) / grip.mass].map(|x| x as f32)
            }),
            service_ramp: brakes.service_ramp,
            energy_preview: false,
        };
        if model.valid() { Ok(model) } else { Err("invalid calibrated longitudinal grip or brake force") }
    }

    pub fn evaluate_route_from_start(&self, request: WholeRoute) -> Result<Vec<RouteEvaluation>, &'static str> {
        let release = RouteRelease { rng: self.state().roughness.rng, state: None,
            initial_pedal: request.initial_pedal,
            driver: Some(PreviewMemory { phase: 0., brake_ramp: 0., pedal: request.initial_pedal,
                previous_brake: 0., station: 0, cursor: 0, command_tick: 0 }) };
        self.evaluate_policies(&request, &request.plans, &request.launches, request.trace_policy, Some(&release))
    }

    pub fn evaluate_route_from_observation(&self, mut request: WholeRoute, observation: &NativeRouteObservation,
                                           next_gate: usize) -> Result<RouteEvaluation, Box<dyn std::error::Error>> {
        if next_gate >= request.gates.len() || request.plans.len() != 1
            || request.tick_brake.is_some() || !request.launches.is_empty() {
            return Err("a rolling observation needs one spatial continuation and a remaining scoring gate".into());
        }
        let words = observation.words.as_slice().try_into().map_err(|_| "invalid moving capture size")?;
        let driver = PreviewMemory {
            phase: observation.phase, brake_ramp: 0., pedal: observation.pedal, previous_brake: observation.previous_brake,
            station: observation.station, cursor: request.plans[0].partition_point(|edit| edit.1 <= observation.phase) as u32,
            command_tick: observation.tick,
        };
        let state = self.observed_state(words, observation.rng, observation.wheel_spin_ramps,
            observation.previous_speed, driver, &request.plans)?;
        request.gates.drain(..next_gate);
        let release = RouteRelease { rng: observation.rng, state: Some(state), initial_pedal: driver.pedal,
            driver: Some(driver) };
        self.evaluate_policies(&request, &request.plans, &[], Some(0), Some(&release))?
            .into_iter().next().ok_or_else(|| "missing rolling observation trace".into())
    }

    fn evaluate_policies(
        &self,
        request: &WholeRoute,
        plans: &[Vec<RouteEdit>],
        launches: &[Option<Launch>],
        trace_policy: Option<usize>,
        release: Option<&RouteRelease>,
    ) -> Result<Vec<RouteEvaluation>, &'static str> {
        self.evaluate_policy_batch(request, plans, launches, trace_policy, release, None, None)
    }

    fn evaluate_policy_batch(
        &self,
        request: &WholeRoute,
        plans: &[Vec<RouteEdit>],
        launches: &[Option<Launch>],
        trace_policy: Option<usize>,
        release: Option<&RouteRelease>,
        preview: Option<(&[PreviewAction], f32, usize)>,
        candidate_track: Option<&Track>,
    ) -> Result<Vec<RouteEvaluation>, &'static str> {
        self.evaluate_policy_replay(request, plans, launches, trace_policy, release, preview, candidate_track, PolicyReplay::Full)
    }

    fn evaluate_policy_replay(
        &self, request: &WholeRoute, plans: &[Vec<RouteEdit>], launches: &[Option<Launch>],
        trace_policy: Option<usize>, release: Option<&RouteRelease>, preview: Option<(&[PreviewAction], f32, usize)>,
        candidate_track: Option<&Track>, replay: PolicyReplay<'_>,
    ) -> Result<Vec<RouteEvaluation>, &'static str> {
        let track = candidate_track.or(self.track.as_ref()).ok_or("whole-route simulation requires the surveyed track")?;
        if self.brakes.is_none() { return Err("whole-route simulation requires brake calibration"); }
        let maximum = (track.road.len() - 1) as f32;
        let scoring_gate = match &replay { PolicyReplay::Timed(gate) => Some(*gate), _ => None };
        let (transition, horizon) = preview.map_or((request.steering_transition, request.max_ticks),
            |(_, transition, horizon)| (transition, horizon));
        if request.gates.is_empty() || request.gates.iter().any(|gate| !gate.valid()) || !(1..=12000).contains(&request.max_ticks)
            || request.split_limit.is_some_and(|limit| !limit.valid(request.gates.len(), request.max_ticks))
            || plans.is_empty() || plans.len() > 32 || !request.shift_model.compatible(self.ratios.len())
            || (!launches.is_empty() && launches.len() != plans.len())
            || launches.iter().flatten().any(|launch| !launch.valid(request.max_ticks))
            || !(-1. ..=1.).contains(&request.initial_pedal)
            || !(0. ..=1.).contains(&transition)
            || request.tick_brake.as_ref().is_some_and(|brake| !brake.valid(request.max_ticks))
            || trace_policy.is_some_and(|index| index >= plans.len())
            || plans.iter().any(|plan| !valid_route_edits(plan, maximum, request.shift_model.gear_count,
                if preview.is_some() && release.is_some() {
                    usize::MAX
                } else { request.max_ticks }))
        {
            return Err("invalid full-route policy");
        }
        let run = |edits: &[RouteEdit], launch: Option<Launch>, trace: bool, action: Option<PreviewAction>,
                   resume: Option<&PolicyCheckpoint>, mut capture: Option<CheckpointCapture<'_>>| {
            let mut state = release.and_then(|release| release.state.clone()).unwrap_or_else(|| self.state());
            let initial_pedal = release.map_or(request.initial_pedal, |release| {
                state.roughness.rng = release.rng;
                release.initial_pedal
            });
            let mut memory = track.start(state.position);
            if self.adaptive_steering {
                memory.raw_controls = crate::fleet::mml_fleet_adaptive_steering_flags(self.adaptive_steering_from);
            }
            if self.preview_tracking { memory.raw_controls |= crate::fleet::PREVIEW_TRACKING; }
            memory.pedal = initial_pedal;
            let mut phase = crate::fleet::fractional_index(&track.road, memory.index, [state.position[0], state.position[2]]);
            let mut previous = [state.position[0], state.position[2]];
            let mut cursor = 0;
            let mut command_origin = 0;
            if let Some(driver) = release.and_then(|r| r.driver) {
                memory.index = driver.station as usize;
                memory.pedal = driver.pedal;
                memory.ticks = driver.command_tick as usize;
                phase = driver.phase;
                // A moving observation may have been produced by a different action list.
                // Rebase its cursor on the current edits, as the CUDA preview does.
                cursor = edits.partition_point(|edit| edit.1 <= phase);
                command_origin = driver.command_tick as usize;
            }
            let mut coupling = self.engine.clutch_target;
            let mut report = RouteEvaluation {time_s: None, start_crossing_s: None, start_crossing_speed_m_s: None,
                progress_index: phase, tick: 0,
                first_off_asphalt: None, peak_sideslip_deg: 0., gates_crossed: 0, split_time_s: None, missed_split_s: None,
                trace: trace.then(|| Vec::with_capacity(request.max_ticks)), min_clearance_m: None,
                first_outside_edges: None, wheel_minimum_m: None, tracking: None};
            let measure_tracking = request.shift_model.longitudinal.service_ramp > 0.;
            let mut tracking = crate::fleet::TrackingError::default();
            let mut max_phase = phase;
            if let Some(saved) = resume {
                state = saved.state.clone();
                memory = saved.memory;
                previous = saved.previous;
                phase = saved.phase;
                max_phase = saved.max_phase;
                cursor = saved.cursor;
                coupling = saved.coupling;
                report.tick = saved.tick;
                report.progress_index = saved.progress;
                report.peak_sideslip_deg = saved.peak_slip;
                report.gates_crossed = saved.gates;
                report.wheel_minimum_m = saved.wheel_minimum_m;
                tracking = saved.tracking;
            }
            for tick in report.tick + 1..=horizon {
                let command_tick = command_origin + tick - 1;
                if let Some(prefix) = capture.as_mut().filter(|prefix| prefix.wants(report.tick, report.gates_crossed)) {
                    prefix.save(PolicyCheckpoint {
                        state: state.clone(), memory, previous, phase, max_phase, cursor,
                        coupling, tick: report.tick, progress: report.progress_index,
                        peak_slip: report.peak_sideslip_deg, gates: report.gates_crossed,
                        wheel_minimum_m: report.wheel_minimum_m,
                        tracking,
                    });
                }
                while edits.get(cursor).is_some_and(|edit| phase >= edit.1) { cursor += 1; }
                memory.line_bias = transition_value(edits, cursor, phase, transition, |edit| edit.7);
                let current_action = action.and_then(|a| a.at(tick - 1));
                if let Some(action) = current_action {
                    memory.line_bias = (memory.line_bias + action.line_bias).clamp(-1., 1.);
                }
                let mut forecast = [None; 2];
                let audit = report.trace.is_some().then_some(&mut forecast);
                let feedback = track.controls_with_edge_forecast(&state, &self.steering, &mut memory,
                    Some(&request.shift_model), self.secondary_controls, audit);
                phase = feedback.route_index;
                if capture.is_some() { max_phase = max_phase.max(phase); }
                while edits.get(cursor).is_some_and(|edit| phase >= edit.1) { cursor += 1; }
                let mut command = Command { ticks: 1, gas: feedback.gas, brake: feedback.brake, steer: feedback.steer,
                    clutch: feedback.clutch, handbrake: false, gear: feedback.gear, line_bias: 0. };
                if let Some(edit) = edits.get(cursor).filter(|edit| phase >= edit.0) {
                    let trim = transition_value(edits, cursor, phase, transition,
                        |row| if row.2 >= 0. { row.5 } else { 0. });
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
                        target.apply(&mut command, &request.shift_model, command_tick, &state);
                    }
                }
                if let Some(launch) = launch {
                    launch.apply(tick - 1, &mut command);
                }
                if let Some(action) = current_action {
                    action.apply(&mut command);
                    action.apply_gear(&mut command, &request.shift_model, command_tick, &state);
                }
                if let Some(pressure) = request.tick_brake.as_ref().and_then(|brake| {
                    (tick - 1).checked_sub(brake.first_tick).and_then(|index| brake.pressures.get(index))
                }) {
                    command.brake = *pressure;
                }
                let requested_pedals = [command.gas, command.brake];
                let edge_limited = feedback.guard_pedals(&mut command.gas, &mut command.brake);
                let edge_speed = edge_limited.max(feedback.edge_speed);
                if command.gear == crate::fleet::AUTO_GEAR_AFTER_PEDALS {
                    command.gear = crate::fleet::physical_gear(&request.shift_model, state.speed, (state.rpm / 60.) as f32,
                        state.clutch, state.selected as i32, state.gear as i32, command_tick,
                        command.gas, command.brake, command.handbrake);
                }
                let steer = if self.secondary_controls { crate::fleet::analog_steer(command.steer, self.steering.linearity) } else { command.steer };
                let target = self.clutch_limit(command.clutch);
                let slew = DT * self.engine.clutch_release;
                coupling = if self.secondary_controls { target } else { coupling + (target - coupling).clamp(-slew, slew) };
                let gear = (command.gear > 0 && command.gear as usize != state.selected).then_some(command.gear as usize);
                let before_speed = state.speed;
                self.step(&mut state, steer, gear, Some((&command, coupling)));
                let [x, _, z] = state.position;
                let [fx, _, fz] = state.axes[2];
                let [vx, _, vz] = state.velocity;
                let here = crate::fleet::fractional_index(&track.road, memory.index, [x, z]);
                report.tick = tick;
                report.progress_index = report.progress_index.max(here);
                if measure_tracking && x.is_finite() && z.is_finite() {
                    tracking.observe(&track.road, &track.edges, &track.wheels, &memory, previous, [x, z]);
                }
                if (request.measure_wheel_clearance || action.is_some() || report.trace.is_some())
                    && x.is_finite() && z.is_finite() {
                    let (wheel_positions, wheel_clearance_m) = track.wheel_snapshot(memory.index, &state);
                    if request.measure_wheel_clearance {
                        let minima = report.wheel_minimum_m.get_or_insert([f32::INFINITY; WHEELS]);
                        for (minimum, [left, right]) in minima.iter_mut().zip(wheel_clearance_m) {
                            *minimum = minimum.min(left.min(right));
                        }
                    }
                    if action.is_some() {
                        let clearance = wheel_clearance_m.into_iter().flatten().fold(f32::INFINITY, f32::min);
                        if clearance.is_finite() {
                            report.min_clearance_m = Some(report.min_clearance_m.map_or(clearance, |old| old.min(clearance)));
                            if clearance < 0. {
                                report.first_outside_edges.get_or_insert(tick);
                            }
                        }
                    }
                    if let Some(trace) = &mut report.trace {
                        trace.push(RouteTrace { position: [x, z], elevation: state.position[1], body_axes: state.axes, wheel_positions,
                        wheel_loaded: state.contacts.load.map(|load| load > 0.),
                        forward: [fx, fz], velocity: [vx, vz],
                        yaw_rate: state.angular[1], phase: here, command_phase: phase, line_bias: memory.line_bias,
                        speed: state.speed, rpm: state.rpm,
                        gear: state.gear, selected_gear: state.selected,
                        steer: state.steer, clutch: state.clutch, steer_command: steer,
                        edge_steer: feedback.edge_steer, edge_speed,
                        edge_projection: forecast.iter().any(Option::is_some).then_some(forecast),
                        edge_pedal_request: (edge_limited > 0.).then_some(requested_pedals),
                        gas_command: command.gas,
                        brake_command: command.brake, clutch_command: command.clutch, handbrake: command.handbrake,
                            wheel_clearance_m });
                    }
                }
                if state.speed > 2. {
                    let slip = (vx * fz - vz * fx).atan2(vx * fx + vz * fz).abs().to_degrees();
                    report.peak_sideslip_deg = report.peak_sideslip_deg.max(slip);
                }
                if !x.is_finite() || !z.is_finite() || self.left_paved_route(&state.contacts)
                    || self.asphalt_only && Self::outside_road_materials(&state.contacts,
                        self.road_material_mask.unwrap_or(1 << 1)) {
                    report.first_off_asphalt = Some(tick);
                    break;
                }
                if let Some(fraction) = request.gates[report.gates_crossed].crossing(previous, [x, z]) {
                    let time = (tick as f64 - 1. + fraction) * STEP;
                    if scoring_gate == Some(report.gates_crossed) {
                        report.start_crossing_s = Some(time);
                        report.start_crossing_speed_m_s = Some(f64::from(before_speed)
                            + fraction * (f64::from(state.speed) - f64::from(before_speed)));
                    }
                    report.gates_crossed += 1;
                    if request.split_limit.is_some_and(|limit| limit.gate == report.gates_crossed) {
                        report.split_time_s = Some(time);
                    }
                    if request.split_limit.is_some_and(|limit| limit.missed(report.gates_crossed, time)) {
                        report.missed_split_s = Some(time);
                        break;
                    }
                    if report.gates_crossed == request.gates.len() {
                        report.time_s = Some(time);
                        break;
                    }
                }
                previous = [x, z];
            }
            report.tracking = measure_tracking.then(|| tracking.score());
            report
        };
        if let Some((actions, _, _)) = preview {
            return Ok(actions.iter().enumerate().map(|(i, &action)| {
                run(&plans[0], None, trace_policy == Some(i), Some(action), None, None)
            }).collect());
        }
        cold_screen::count_cpu(plans.len());
        let resumes = match replay {
            PolicyReplay::Full | PolicyReplay::Timed(_) => Vec::new(),
            PolicyReplay::Capture(snapshots) => return Ok(vec![run(&plans[0], launches.first().copied().flatten(),
                trace_policy == Some(0), None, None, Some(CheckpointCapture::Stride(snapshots)))]),
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            PolicyReplay::CaptureAfterGate(gate, snapshot) => return Ok(vec![run(&plans[0], None,
                trace_policy == Some(0), None, None, Some(CheckpointCapture::AfterGate(gate, snapshot)))]),
            #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
            PolicyReplay::Observed(observed) => {
                if observed.tick >= horizon || observed.gates >= request.gates.len() || preview.is_some()
                    || launches.iter().any(Option::is_some) || request.tick_brake.is_some() {
                    return Err("invalid observed continuation state");
                }
                return Ok(plans.iter().enumerate().map(|(i, edits)| {
                    let mut state = observed.clone();
                    state.cursor = edits.partition_point(|edit| edit.1 <= state.phase);
                    state.wheel_minimum_m = None;
                    state.peak_slip = 0.;
                    run(edits, None, trace_policy == Some(i), None, Some(&state), None)
                }).collect());
            }
            PolicyReplay::Continue(incumbent, snapshots) => {
                let resumes: Vec<_> = plans.iter().map(|plan| {
                    let boundary = policy_boundary(incumbent, plan);
                    let end = snapshots.partition_point(|saved| saved.max_phase < boundary);
                    end.checked_sub(1).map(|index| &snapshots[index])
                }).collect();
                cold_screen::count_skipped_cpu_ticks(resumes.iter().flatten().map(|snapshot| snapshot.tick).sum());
                resumes
            }
        };
        let evaluate = |i: usize| run(plans[i].as_slice(), launches.get(i).copied().flatten(), trace_policy == Some(i),
            None, resumes.get(i).copied().flatten(), None);
        if plans.len() == 1 {
            return Ok(vec![evaluate(0)]);
        }
        static CORES: OnceLock<usize> = OnceLock::new();
        let workers = *CORES.get_or_init(|| std::thread::available_parallelism().map_or(1, usize::from));
        let chunk = plans.len().div_ceil(workers);
        Ok(std::thread::scope(|scope| {
            let jobs: Vec<_> = (0..plans.len()).step_by(chunk).map(|start| {
                let end = (start + chunk).min(plans.len());
                let evaluate = &evaluate;
                scope.spawn(move || (start..end).map(evaluate).collect::<Vec<_>>())
            }).collect();
            jobs.into_iter().flat_map(|job| job.join().expect("whole-route worker")).collect()
        }))
    }

    pub fn preview_route(&mut self, request: RoutePreview) -> Result<Vec<PreviewChoice>, &'static str> {
        let RoutePreview { route, snapshots, actions, linear_ray_scan, recover_only } = request;
        if !(1..=64).contains(&route.max_ticks) || route.plans.len() != 1
            || !(1..=16).contains(&actions.len()) || actions[0] != PreviewAction::default()
            || !(1..=128).contains(&snapshots.len()) || snapshots.iter().any(|sample| {
                sample.state.as_ref().is_none_or(|s| s.gear == 0 || s.gear >= self.ratios.len()
                    || s.selected == 0 || s.selected >= self.ratios.len())
                    || !(-1. ..=1.).contains(&sample.initial_pedal)
            }) || actions.iter().any(|a| !a.valid(route.max_ticks) || usize::from(a.gear) > route.shift_model.gear_count)
        {
            return Err("invalid short route preview");
        }
        self.road_index = if linear_ray_scan { None } else { RoadIndex::new(&self.triangles) };
        snapshots.iter().map(|snapshot| self.preview_at(
            &route, &route.plans[0], (&actions, route.steering_transition, route.max_ticks), snapshot, recover_only,
        )).collect()
    }

    fn preview_at(
        &self, route: &WholeRoute, plan: &Vec<RouteEdit>, (actions, transition, horizon): (&[PreviewAction], f32, usize),
        snapshot: &RouteRelease, recover_only: bool,
    ) -> Result<PreviewChoice, &'static str> {
        if let Some(driver) = snapshot.driver {
            let slots = self.track.as_ref().map_or(0, |track| track.road.len());
            if driver.station as usize >= slots || driver.cursor as usize > plan.len()
                || !(0. ..slots as f32).contains(&driver.phase)
                || !(-1. ..=1.).contains(&driver.pedal)
                || !driver.brake_ramp.is_finite()
            {
                return Err("invalid native driver memory");
            }
        }
        let safe = |row: &RouteEvaluation| {
            row.first_off_asphalt.is_none() && row.min_clearance_m.is_some_and(|clearance| clearance >= 0.)
        };
        let started = std::time::Instant::now();
        let plans = std::slice::from_ref(plan);
        let mut forecasts = self.evaluate_policy_batch(
            route, plans, &[], None, Some(snapshot), Some((&actions[..1], transition, horizon)), None,
        )?;
        let baseline_us = started.elapsed().as_secs_f64() * 1e6;
        if actions.len() > 1 && (!recover_only || !safe(&forecasts[0])) {
            forecasts.extend(self.evaluate_policy_batch(
                route, plans, &[], None, Some(snapshot), Some((&actions[1..], transition, horizon)), None,
            )?);
        }
        let batch_us = started.elapsed().as_secs_f64() * 1e6;
        let selected = forecasts.iter().enumerate().filter(|(_, row)| safe(row))
            .max_by(|(i, a), (j, b)| a.progress_index.total_cmp(&b.progress_index).then_with(|| j.cmp(i)))
            .map(|(index, _)| index);
        Ok(PreviewChoice { selected, forecasts, baseline_us, batch_us })
    }

    fn has_asphalt_under(&self, hub: V3) -> bool {
        let up = [0., 1., 0.];
        let (ground, _) = match &self.road_index {
            Some(index) => index.hit(hub, up, 2., &self.planes, &self.triangles),
            None => crate::contacts::road_hit(hub, up, 2., &self.planes, &self.triangles),
        };
        ground[0].is_finite()
    }

    fn outside_road_materials(contacts: &Contacts, allowed: u64) -> bool {
        contacts.load.iter().zip(contacts.material).any(|(&load, material)| {
            load > 0. && (material >= 64 || allowed & (1u64 << material) == 0)
        })
    }

    fn left_paved_route(&self, contacts: &Contacts) -> bool {
        // The contact mesh now contains both pavement and grass. The native
        // race observer uses contact material 5 to detect grass per wheel.
        contacts.hubs.iter().zip(contacts.load).zip(contacts.material).any(|((&hub, load), material)| {
            (load > 0. && material == 5) || (load <= 0. && !self.has_asphalt_under(hub))
        })
    }

    pub fn audit_wheel_clearance(&self, audit: WheelAudit) -> Result<Vec<WheelMatch>, &'static str> {
        let track = self.track.as_ref().ok_or("wheel clearance requires the surveyed track")?;
        let phases = 0. ..track.road.len() as f32;
        if audit.native.iter().any(|sample| !phases.contains(&sample.phase)
            || !sample.wheels.iter().flatten().all(|value| value.is_finite()))
            || audit.forecast.iter().any(|sample| !phases.contains(&sample.phase)
                || !sample.wheel_clearance_m.iter().flatten().all(|value| value.is_finite())) {
            return Err("invalid wheel clearance witness");
        }
        let mut forward = Vec::<WheelForecast>::with_capacity(audit.forecast.len());
        for sample in audit.forecast {
            if forward.last().is_none_or(|previous| previous.phase < sample.phase) {
                forward.push(sample);
            }
        }
        Ok(audit.native.iter().map(|sample| {
            let native_m = sample.wheels.map(|wheel| track.wheel_clearance(sample.phase as usize, wheel));
            let index = forward.partition_point(|row| row.phase < sample.phase);
            let forecast_m = forward.get(index).and_then(|upper| {
                if upper.phase == sample.phase {
                    return Some(upper.wheel_clearance_m);
                }
                let lower = forward.get(index.checked_sub(1)?)?;
                let fraction = (sample.phase - lower.phase) / (upper.phase - lower.phase);
                Some(std::array::from_fn(|wheel| std::array::from_fn(|side| {
                    let start = lower.wheel_clearance_m[wheel][side];
                    start + (upper.wheel_clearance_m[wheel][side] - start) * fraction
                })))
            });
            WheelMatch { phase: sample.phase, native_m, forecast_m }
        }).collect())
    }

    pub fn cold_route(&mut self, request: ColdRoute) -> Result<ColdRouteReport, &'static str> {
        let ColdRoute { geometry, gates, split_limit, shift_model, max_ticks, wheel_streams, additional_releases,
            rounds, beam, depth, starts, corner_search, gate_windows, cold_nominal_refine, .. } = request;
        if gates.len() < 2 || !(1..=8).contains(&wheel_streams.len()) || !(1..=12).contains(&rounds)
            || !(1..=4).contains(&starts) || !(-0.1..=0.1).contains(&self.initial.speed) {
            return Err("cold search needs a stationary release, surveyed track, launch and finish gates and wheel streams");
        }
        if wheel_streams.len() + additional_releases.len() > 12 || additional_releases.iter().any(|release| {
            release.driver.is_some() || release.initial_pedal != 0. || release.state.as_ref().is_none_or(|state| {
                !(-0.1..=0.1).contains(&state.speed) || state.gear == 0 || state.gear >= self.ratios.len()
                    || state.selected == 0 || state.selected >= self.ratios.len()
            })
        }) {
            return Err("cold search accepts only stationary additional releases and at most twelve scenarios");
        }
        let started = Instant::now();
        self.road_index = RoadIndex::new(&self.triangles);
        let [x, z] = gates.last().unwrap().centre_xz;
        let finish_index = geometry.road.iter().enumerate().min_by(|(_, a), (_, b)| {
            let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
            distance(a).total_cmp(&distance(b))
        }).map(|(index, _)| index).ok_or("empty road survey")?;
        let wheels = geometry.wheels.map(|row| row.map(|v| v as f32));
        let route = WholeRoute {
            gates, split_limit, measure_wheel_clearance: false, max_ticks, shift_model,
            plans: vec![Vec::new()], launches: vec![None],
            trace_policy: None, initial_pedal: 0., steering_transition: 0.75, tick_brake: None,
        };
        let releases: Vec<_> = wheel_streams.iter().map(|&rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(additional_releases.iter().cloned()).collect();
        let make_track = |profile: &crate::fleet::Profile| Track {
            road: profile.road.iter().map(|row| row.map(|v| v as f32)).collect(),
            edges: profile.edges.iter().map(|row| row.map(|v| v as f32)).collect(),
            wheels, offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(finish_index),
        };
        let mut seeds = Vec::new();
        let mut draft: Option<(usize, f32, Vec<[f32; 5]>, Vec<[f32; 2]>)> = None;
        let mut profiles_tested = 0;
        let mut alternate_profiles = Vec::new();
        let (profile_groups, gpu_ordered): (_, bool) =
            if gate_windows.is_some() && cold_screen::active() {
                let gravity = f64::from(self.chassis.gravity[1].abs() / self.chassis.mass);
                let drive = (!cold_nominal_refine && route.shift_model.compatible(self.ratios.len()))
                    .then(|| route.shift_model.seed_drive());
                let (mut profiles, alternatives) = crate::fleet::cold_gate_profiles(
                    &geometry, f64::from(self.side_grip) * gravity, f64::from(self.long_grip) * gravity, drive.as_ref())?;
                alternate_profiles = alternatives;
                let geometry_trials: Vec<_> = profiles.iter().map(|profile| (make_track(profile), Vec::new())).collect();
                let gpu = cold_screen::screen_seed_geometry(&geometry_trials)?;
                let gpu_ordered = gpu.as_ref().is_some_and(|scores| scores.iter().any(Option::is_some));
                if let Some(scores) = gpu.filter(|_| gpu_ordered) {
                    let mut ranked: Vec<_> = profiles.into_iter().zip(scores).collect();
                    ranked.sort_by(|a, b| a.1.unwrap_or(f64::INFINITY).total_cmp(&b.1.unwrap_or(f64::INFINITY)));
                    profiles = ranked.into_iter().map(|row| row.0).collect();
                }
                (Some(profiles), gpu_ordered)
            } else {
                (None, false)
            };
        let mut initial = profile_groups.into_iter().map(Ok);
        let mut regular = geometry.cold_candidates().map(crate::fleet::profile_candidates);
        let profile_groups: &mut dyn Iterator<Item = Result<Vec<crate::fleet::Profile>, &'static str>> =
            if gate_windows.is_some() && cold_screen::active() { &mut initial } else { &mut regular };
        'profiles: for group in profile_groups {
            for profile in group? {
                if !cold_screen::has_budget_ms(250) { break 'profiles; }
                profiles_tested += 1;
                self.track = Some(make_track(&profile));
                if gate_windows.is_some() {
                    let mut times = Vec::with_capacity(releases.len());
                    let mut gates = route.gates.len();
                    let mut progress = f32::INFINITY;
                    for release in &releases {
                        let rows = self.evaluate_policies(&route, &route.plans, &route.launches, None, Some(release))?;
                        let row = &rows[0];
                        gates = gates.min(row.gates_crossed);
                        progress = progress.min(row.progress_index);
                        if let Some(time) = row.time_s { times.push(time); }
                    }
                    if times.len() == releases.len() {
                        seeds.push((times, profile));
                        if gpu_ordered && seeds.len() >= (starts * 4).max(8) { break 'profiles; }
                    } else if draft.as_ref().is_none_or(|row| gates > row.0 || gates == row.0 && progress > row.1) {
                        let track = self.track.as_ref().unwrap();
                        draft = Some((gates, progress, track.road.clone(), track.edges.clone()));
                    }
                } else if let Some(times) = self.cold_times(&route, &releases, None)? {
                    seeds.push((times, profile));
                }
            }
        }
        let profile_s = started.elapsed().as_secs_f64();
        seeds.sort_by(|(a, _), (b, _)| worst_finish(a).total_cmp(&worst_finish(b)));
        let mut selected = Vec::<crate::fleet::Profile>::new();
        let mut start_times_s = Vec::new();
        let mut best: Option<ColdRouteReport> = None;
        for (times, profile) in seeds {
            if best.is_some() && !cold_screen::has_budget_ms(1200) { break; }
            // Compare the centreline and speed schedule sparsely to avoid spending a
            // full solve on two nominal ranks yielding essentially the same seed.
            if selected.iter().any(|old| {
                old.road.iter().zip(&profile.road).step_by(8).all(|(a, b)| {
                    (a[0] - b[0]).hypot(a[1] - b[1]) < 0.35 && (a[4] - b[4]).abs() < 1.75
                })
            }) { continue; }
            self.track = Some(make_track(&profile));
            selected.push(profile);
            let refinement = RouteRefinement {
                route: route.clone(), windows: Vec::new(), automatic_windows: true, shape_braking: true,
                wheel_streams: wheel_streams.clone(), additional_releases: additional_releases.clone(),
                paired_reference: None, blend_windows: Vec::new(), beam, depth,
            };
            let trial = self.optimize_cold_seed(refinement, &releases, rounds, times, corner_search)?;
            start_times_s.push(trial.times_s.clone());
            if best.as_ref().is_none_or(|old| worst_finish(&trial.times_s) < worst_finish(&old.times_s)) {
                best = Some(trial);
            }
            if selected.len() == starts { break; }
        }
        let mut best = match (best, draft) {
            (Some(report), _) => report,
            (None, Some((gates, _, road, edges))) => ColdRouteReport {
                draft_gates: Some(gates), road, edges, ..Default::default()
            },
            (None, None) => return Err("no cold profile completed all releases"),
        };
        if let Some([width, stride]) = gate_windows.filter(|_| !alternate_profiles.is_empty()) {
            let mut prefix = route.clone();
            let count = if best.times_s.is_empty() { stride } else { width };
            prefix.gates.truncate(count);
            prefix.split_limit = route.split_limit.filter(|limit| limit.gate <= count);
            prefix.launches[0] = best.launch;
            let mut alternatives = Vec::new();
            for profile in alternate_profiles {
                let track = make_track(&profile);
                let rows = self.evaluate_policy_batch(&prefix, &prefix.plans, &prefix.launches,
                    None, releases.first(), None, Some(&track))?;
                if let Some(time) = rows[0].time_s {
                    alternatives.push((time, track));
                }
            }
            if let Some((time, track)) = alternatives.into_iter().min_by(|a, b| a.0.total_cmp(&b.0)) {
                best.alternate_start_s = Some(time);
                best.alternate_track = Some(track);
            }
        }
        best.profiles_tested = profiles_tested;
        best.profile_s = profile_s;
        best.start_times_s = start_times_s;
        best.elapsed_s = started.elapsed().as_secs_f64();
        Ok(best)
    }

    pub fn cold_entrant(&mut self, request: &ColdRoute, base: &ColdRouteReport, temperature: f32,
                        seed: u64, proposals: usize) -> Result<ColdEntrant, &'static str> {
        if !(0. ..=1.).contains(&temperature) || !(1..=8192).contains(&proposals) {
            return Err("cold field needs a temperature from zero to one and 1 to 8192 proposals");
        }
        let mut entrant = ColdEntrant {
            temperature, seed, proposals: 0, uphill_accepted: 0, distinct: false,
            road: base.road.clone(), edges: base.edges.clone(), launch: base.launch,
            plan: base.plan.clone(), times_s: base.times_s.clone(),
        };
        if temperature == 0. { return Ok(entrant); }
        let [x, z] = request.gates.last().ok_or("missing cold finish")?.centre_xz;
        let finish = request.geometry.road.iter().enumerate().min_by(|(_, a), (_, b)| {
            let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
            distance(a).total_cmp(&distance(b))
        }).map(|(i, _)| i).filter(|&i| i >= 12).ok_or("cold field needs at least twelve stations")?;
        self.road_index = RoadIndex::new(&self.triangles);
        let mut current = Track {
            road: entrant.road.clone(), edges: entrant.edges.clone(), finish_index: Some(finish),
            wheels: request.geometry.wheels.map(|row| row.map(|v| v as f32)),
            offset: 0., speed_offset: 0., shift_offset: 0.,
        };
        let anchor = current.clone();
        let route = WholeRoute {
            gates: request.gates.clone(), split_limit: request.split_limit, measure_wheel_clearance: false,
            max_ticks: request.max_ticks, shift_model: request.shift_model.clone(),
            plans: vec![base.plan.clone()], launches: vec![base.launch], trace_policy: None,
            initial_pedal: 0., steering_transition: 0.75, tick_brake: None,
        };
        let releases: Vec<_> = request.wheel_streams.iter().map(|&rng| RouteRelease {
            rng, state: None, initial_pedal: 0., driver: None,
        }).chain(request.additional_releases.iter().cloned()).collect();
        let mut current_time = base.times_s[0];
        let mut finalists = Vec::<(f64, Track)>::new();
        let mut rng = seed;
        let mut sample = || {
            rng = rng.wrapping_add(0x9e3779b97f4a7c15);
            let mut bits = rng;
            bits = (bits ^ (bits >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
            bits = (bits ^ (bits >> 27)).wrapping_mul(0x94d049bb133111eb);
            ((bits ^ (bits >> 31)) >> 40) as f32 / 16777216.
        };
        for proposal in 0..proposals {
            let cooling = 1. - 0.9 * proposal as f32 / proposals as f32;
            let amplitude = (0.15 + temperature) * cooling;
            let width = (8 + (sample() * 42.) as usize).min(finish);
            let start = ((sample() * (finish - width + 1) as f32) as usize).min(finish - width);
            let mut track = current.clone();
            let original: Vec<_> = (start..=start + width).map(|i| (track.road[i], track.edges[i])).collect();
            change_track_window(&mut track, start, &original,
                [(2. * sample() - 1.) * 1.5 * amplitude, (2. * sample() - 1.) * 14. * amplitude]);
            let draw = f64::from(sample());
            self.track = Some(track);
            entrant.proposals += 1;
            let result = self.evaluate_policies(&route, &route.plans, &route.launches, None, releases.first())?;
            let Some(time) = result[0].time_s else { continue; };
            let track = self.track.take().unwrap();
            let uphill = time - current_time;
            if uphill <= 0. || draw < (-uphill / f64::from(0.18 * temperature * cooling)).exp() {
                entrant.uphill_accepted += usize::from(uphill > 0.);
                current = track.clone();
                current_time = time;
            }
            if track.road == base.road || finalists.iter().any(|(_, old)| old.road == track.road) { continue; }
            if finalists.len() < 16 || time < finalists.last().unwrap().0 {
                finalists.push((time, track));
                finalists.sort_by(|a, b| a.0.total_cmp(&b.0));
                finalists.truncate(16);
            }
        }
        for (_, track) in finalists {
            self.track = Some(track);
            let Some(times) = self.cold_times(&route, &releases, None)? else { continue; };
            if times != base.times_s && (!entrant.distinct || worst_finish(&times) < worst_finish(&entrant.times_s)) {
                let track = self.track.take().unwrap();
                entrant.road = track.road;
                entrant.edges = track.edges;
                entrant.times_s = times;
                entrant.distinct = true;
            }
        }
        if !entrant.distinct {
            // First-release leaders can all fail on another release. Keep a
            // balanced reserve by checking small changes from the cold anchor.
            let mut clean = 0;
            for _ in 0..64 {
                let width = (12 + (sample() * 20.) as usize).min(finish);
                let start = (sample() * (finish - width + 1) as f32) as usize;
                let mut track = anchor.clone();
                let original: Vec<_> = (start..=start + width).map(|i| (track.road[i], track.edges[i])).collect();
                let amplitude = 0.14 + temperature * 0.24;
                change_track_window(&mut track, start, &original,
                    [(2. * sample() - 1.) * amplitude, (2. * sample() - 1.) * 9. * amplitude]);
                self.track = Some(track);
                entrant.proposals += 1;
                let Some(times) = self.cold_times(&route, &releases, None)? else { continue; };
                if times == base.times_s { continue; }
                if !entrant.distinct || worst_finish(&times) < worst_finish(&entrant.times_s) {
                    let track = self.track.take().unwrap();
                    entrant.road = track.road;
                    entrant.edges = track.edges;
                    entrant.times_s = times;
                    entrant.distinct = true;
                }
                clean += 1;
                if clean == 4 { break; }
            }
        }
        Ok(entrant)
    }

    fn optimize_cold_seed(&mut self, mut refinement: RouteRefinement, releases: &[RouteRelease], rounds: usize,
        seed_times_s: Vec<f64>, corner_search: bool)
        -> Result<ColdRouteReport, &'static str>
    {
        let (mut route, winner, launch_s) = if cold_screen::has_budget_ms(4500) {
            let (route, launches) = self.evaluate_launches(refinement.route, releases)?;
            let winner = launches.finalists.into_iter().filter_map(|trial| {
                trial.times_s.into_iter().collect::<Option<Vec<_>>>().map(|times| (times, trial.launch))
            }).min_by(|(a, _), (b, _)| worst_finish(a).total_cmp(&worst_finish(b)))
                .ok_or("no cold launch completed all releases")?;
            (route, winner, launches.seconds)
        } else {
            (refinement.route, (seed_times_s.clone(), None), 0.)
        };
        route.launches[0] = winner.1;
        let speed_started = Instant::now();
        let speed_times_s = self.tune_cold_track(&route, releases, winner.0,
            &[64, 32, 16], &[[0., 2.], [0., 5.], [0., 10.], [0., -2.]])?;
        let speed_s = speed_started.elapsed().as_secs_f64();
        let line_started = Instant::now();
        let line_times_s = self.tune_cold_track(&route, releases, speed_times_s.clone(),
            &[56, 28, 14], &[[-0.35, 0.], [0.35, 0.], [-0.8, 0.], [0.8, 0.],
                [-0.55, 3.], [0.55, 3.], [0., 4.]])?;
        let line_s = line_started.elapsed().as_secs_f64();
        let launch = winner.1;
        refinement.route = route;
        let report = self.improve_refinement(&mut refinement, rounds)?;
        let times = if let Some(finished) = report.last() {
            let best = finished.accepted.as_ref().unwrap_or(&finished.incumbent);
            best.times_s.iter().copied().collect::<Option<_>>().ok_or("cold plan missed a finish")?
        } else {
            line_times_s.clone()
        };
        let polish_started = Instant::now();
        let times_s = self.tune_cold_track(&refinement.route, releases, times,
            &[52, 24], &[[0., 5.], [0., 9.], [-0.6, 5.], [0.6, 5.], [-0.35, 0.], [0.35, 0.]])?;
        let polish_s = polish_started.elapsed().as_secs_f64();
        let (times_s, moving_controls) = self.tune_moving_controls(&mut refinement.route, releases, times_s)?;
        let (times_s, corner_sectors) = if corner_search {
            let (mut times, mut sectors) = self.explore_corners(&mut refinement.route, releases, times_s, false)?;
            for _ in 0..2 {
                let before = worst_finish(&times);
                let (next, pass) = self.explore_corners(&mut refinement.route, releases, times, true)?;
                times = next;
                sectors.extend(pass);
                if worst_finish(&times) >= before { break; }
            }
            (times, sectors)
        } else {
            (times_s, Vec::new())
        };
        let track = self.track.as_ref().unwrap();
        Ok(ColdRouteReport {
            profiles_tested: 0, draft_gates: None, profile_s: 0., start_times_s: Vec::new(), seed_times_s, launch, launch_s,
            alternate_start_s: None, alternate_track: None,
            speed_s, speed_times_s, line_s, line_times_s, road: track.road.clone(), edges: track.edges.clone(),
            polish_s, moving_controls, plan: refinement.route.plans.remove(0), times_s,
            rounds: report, elapsed_s: 0., corner_sectors,
        })
    }

    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    pub fn moving_screen_fixture(&mut self, request: ColdRoute, field: &[u8], verify_cpu_prefix: bool)
        -> Result<serde_json::Value, Box<dyn std::error::Error>>
    {
        let field: serde_json::Value = serde_json::from_slice(field)?;
        let base = &field["baseline"];
        let road: Vec<[f32; 5]> = serde_json::from_value(base["road"].clone())?;
        let edges: Vec<[f32; 2]> = serde_json::from_value(base["edges"].clone())?;
        let report = base["rounds"].as_array().and_then(|r| r.last()).ok_or("missing cold refinement round")?;
        let policy = if report["accepted"].is_null() { &report["incumbent"] } else { &report["accepted"] };
        let plan: Vec<RouteEdit> = serde_json::from_value(policy["plan"].clone())?;
        let launch: Option<Launch> = serde_json::from_value(base["launch"].clone())?;
        let [x, z] = request.gates.last().ok_or("missing final gate")?.centre_xz;
        let distance = |row: &[f64; 5]| (row[0] - x).powi(2) + (row[1] - z).powi(2);
        let finish_index = request.geometry.road.iter().enumerate().min_by(|(_, a), (_, b)| {
            distance(a).total_cmp(&distance(b))
        }).ok_or("missing road")?.0;
        if road.len() != request.geometry.road.len() || edges.len() != road.len() {
            return Err("cold baseline road dimensions differ from the survey".into());
        }
        self.road_index = RoadIndex::new(&self.triangles);
        self.track = Some(Track { road: road.clone(), edges: edges.clone(),
            wheels: request.geometry.wheels.map(|w| w.map(|v| v as f32)), finish_index: Some(finish_index),
            offset: 0., speed_offset: 0., shift_offset: 0. });
        let route = WholeRoute {
            gates: request.gates, split_limit: request.split_limit, measure_wheel_clearance: false,
            max_ticks: request.max_ticks, shift_model: request.shift_model,
            plans: vec![plan.clone()], launches: vec![launch], trace_policy: None,
            initial_pedal: 0., steering_transition: 0.75, tick_brake: None,
        };
        let release = RouteRelease { rng: *request.wheel_streams.first().ok_or("missing wheel stream")?,
            state: None, initial_pedal: 0., driver: None };
        let mut prefix = Vec::new();
        let replay = if verify_cpu_prefix { PolicyReplay::Capture(&mut prefix) } else { PolicyReplay::Full };
        let trace = self.evaluate_policy_replay(&route, &route.plans, &route.launches, Some(0), Some(&release),
            None, None, replay)?;
        let after_launch = launch.map_or(0, |launch| launch.hold_ticks + launch.release_ticks);
        let families = moving_control_pulses(trace[0].trace.as_deref().ok_or("missing rollout trace")?, after_launch, 0);
        let plans: Vec<_> = families.into_iter().flatten().map(|edit| overlay_route(&plan, &[edit])).collect();
        let mut cpu = serde_json::Value::Null;
        if verify_cpu_prefix {
            let mut full_s = 0.;
            let mut prefix_s = 0.;
            for batch in plans.chunks(32) {
                let launches = vec![launch; batch.len()];
                let started = Instant::now();
                let full = self.evaluate_policies(&route, batch, &launches, None, Some(&release))?;
                full_s += started.elapsed().as_secs_f64();
                let started = Instant::now();
                let resumed = self.evaluate_policy_replay(&route, batch, &launches, None, Some(&release),
                    None, None, PolicyReplay::Continue(&plan, &prefix))?;
                prefix_s += started.elapsed().as_secs_f64();
                for (a, b) in full.iter().zip(resumed.iter()) {
                    if (a.time_s, a.tick, a.gates_crossed, a.first_off_asphalt, a.peak_sideslip_deg.to_bits(), a.progress_index.to_bits())
                        != (b.time_s, b.tick, b.gates_crossed, b.first_off_asphalt, b.peak_sideslip_deg.to_bits(), b.progress_index.to_bits()) {
                        return Err("CPU checkpoint and full outcome differ".into());
                    }
                }
            }
            cpu = serde_json::json!({"equal_outcomes": true, "full_s": full_s, "prefix_s": prefix_s});
        }
        let entrants: Vec<_> = plans.iter().map(|plan| serde_json::json!({"launch": launch, "plan": plan})).collect();
        Ok(serde_json::json!({"shared_road": road, "shared_edges": edges, "entrants": entrants, "first_release": true,
            "incumbent": {"launch": launch, "plan": plan}, "cpu_checkpoint": cpu}))
    }

    fn tune_moving_controls(&self, route: &mut WholeRoute, releases: &[RouteRelease], mut times: Vec<f64>)
        -> Result<(Vec<f64>, MovingControlsReport), &'static str>
    {
        let started = Instant::now();
        let mut report = MovingControlsReport::default();
        for _ in 0..2 {
            if !cold_screen::has_budget_ms(1500) { break; }
            let Some((edit, next)) = self.moving_control_round(route, releases, &times, 0..1, None, &mut report)? else { break; };
            route.plans[0] = overlay_route(&route.plans[0], &[edit]);
            times = next;
            report.accepted.push(edit);
        }
        report.seconds = started.elapsed().as_secs_f64();
        Ok((times, report))
    }

    fn moving_control_round(
        &self, route: &WholeRoute, releases: &[RouteRelease], times: &[f64],
        phases: std::ops::Range<usize>, deadline: Option<Instant>, report: &mut MovingControlsReport,
    ) -> Result<Option<(RouteEdit, Vec<f64>)>, &'static str> {
        let launch = route.launches[0];
        let after_launch = launch.map_or(0, |l| l.hold_ticks + l.release_ticks);
        let mut prefix = Vec::new();
        let replay = if cold_screen::active() { PolicyReplay::Capture(&mut prefix) } else { PolicyReplay::Full };
        let trace = self.evaluate_policy_replay(route, &route.plans, &route.launches, Some(0), releases.first(),
            None, None, replay)?;
        let base = &route.plans[0];
        let mut families: Vec<Vec<RouteEdit>> = Vec::new();
        let mut seen: [std::collections::BTreeSet<[u32; 7]>; 3] = Default::default();
        for phase in phases {
            let options = moving_control_pulses(trace[0].trace.as_deref().unwrap_or_default(), after_launch, phase);
            for (class, options) in options.into_iter().enumerate() {
                families.push(options.into_iter().filter(|edit| {
                    seen[class].insert([edit.0.to_bits(), edit.1.to_bits(), edit.2.to_bits(),
                        edit.3.to_bits(), u32::from(edit.4), edit.5.to_bits(), edit.6.to_bits()])
                }).collect());
            }
        }
        let variants: Vec<_> = families.iter().flatten().copied().collect();
        let plans: Vec<_> = variants.iter().map(|edit| overlay_route(base, &[*edit])).collect();
        let classes: Vec<_> = families.iter().enumerate().flat_map(|(i, rows)| std::iter::repeat_n(i, rows.len())).collect();
        let mut winner = None;
        let has_time = |reserve_ms| cold_screen::has_budget_ms(reserve_ms) && deadline.is_none_or(|deadline| {
            deadline.saturating_duration_since(Instant::now()) > Duration::from_millis(reserve_ms)
        });
        let screen = if has_time(2000) && cold_screen::gpu_accepts(plans.len()) {
            cold_screen::screen(self.track.as_ref().unwrap(), &plans, launch, &classes, 12, Some(times[0]), base)?
        } else { None };
        let cpu = |ids: &[usize], complete: bool| -> Result<Vec<Option<f64>>, &'static str> {
            let mut scores = Vec::new();
            for ids in ids.chunks(32) {
                if !has_time(150) {
                    if complete { scores.clear(); }
                    break;
                }
                let batch: Vec<_> = ids.iter().map(|&i| plans[i].clone()).collect();
                let replay = if prefix.is_empty() { PolicyReplay::Full } else { PolicyReplay::Continue(base, &prefix) };
                let outcomes = self.evaluate_policy_replay(route, &batch, &vec![launch; batch.len()], None, releases.first(),
                    None, None, replay)?;
                scores.extend(outcomes.into_iter().map(|row| row.time_s));
            }
            Ok(scores)
        };
        let full: Vec<_> = (0..plans.len()).collect();
        let verified = if let Some(screen) = &screen {
            for (class, family) in families.iter().enumerate() { report.tested[class % 3] += family.len(); }
            let started = Instant::now();
            let times_cpu = cpu(&screen.selected, true)?;
            if times_cpu.len() != screen.selected.len() { return Ok(None); }
            screen.verify(&times_cpu, started.elapsed()).then_some((screen.selected.as_slice(), times_cpu))
        } else { None };
        let (ids, times_cpu) = match verified {
            Some(verified) => verified,
            None => (full.as_slice(), cpu(&full, false)?),
        };
        let mut ranked: Vec<Vec<(f64, RouteEdit)>> = vec![Vec::new(); families.len()];
        for (&id, time) in ids.iter().zip(times_cpu) {
            let class = classes[id];
            if screen.is_none() { report.tested[class % 3] += 1; }
            if let Some(time) = time.filter(|&time| time < times[0]) { ranked[class].push((time, variants[id])); }
        }
        for mut family in ranked {
            family.sort_by(|a, b| a.0.total_cmp(&b.0));
            for (_, edit) in family.into_iter().take(12) {
                let mut without_clutch = edit;
                without_clutch.6 = 0.;
                let mut without_handbrake = edit;
                without_handbrake.4 = false;
                let mut without_either = without_clutch;
                without_either.4 = false;
                let comparisons: &[_] = match (edit.4, edit.6 > 0.) {
                    (true, true) => &[without_either, without_clutch, without_handbrake, edit],
                    (true, false) => &[without_handbrake, edit],
                    (false, true) => &[without_clutch, edit],
                    (false, false) => &[edit],
                };
                for &candidate in comparisons {
                    if !has_time(150) { return Ok(winner); }
                    let mut trial = route.clone();
                    trial.plans[0] = overlay_route(base, &[candidate]);
                    let Some(next) = self.cold_times(&trial, releases, Some(times))? else { continue; };
                    if winner.as_ref().is_none_or(|(_, current): &(RouteEdit, Vec<f64>)| {
                        worst_finish(&next) < worst_finish(current)
                    }) {
                        winner = Some((candidate, next));
                    }
                }
            }
        }
        Ok(winner)
    }

    pub fn search_corners(&mut self, request: CornerSearch) -> Result<CornerReport, &'static str> {
        let CornerSearch { mut route, wheel_streams, additional_releases, steering } = request;
        let releases: Vec<_> = wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: route.initial_pedal, driver: None,
        }).chain(additional_releases).collect();
        if route.plans.len() != 1 || !(1..=12).contains(&releases.len()) {
            return Err("corner search requires one plan and at most twelve releases");
        }
        self.road_index = RoadIndex::new(&self.triangles);
        let started = Instant::now();
        let times = self.cold_times(&route, &releases, None)?.ok_or("corner seed did not complete all releases")?;
        let (times_s, sectors) = self.explore_corners(&mut route, &releases, times, steering)?;
        let track = self.track.as_ref().unwrap();
        Ok(CornerReport {
            road: track.road.clone(), edges: track.edges.clone(), plan: route.plans.remove(0),
            times_s, sectors, elapsed_s: started.elapsed().as_secs_f64(),
        })
    }

    fn explore_corners(&mut self, route: &mut WholeRoute, releases: &[RouteRelease], mut times: Vec<f64>, steering: bool)
        -> Result<(Vec<f64>, Vec<CornerSector>), &'static str>
    {
        let trace = self.evaluate_policies(route, &route.plans, &route.launches, Some(0), releases.first())?;
        let sectors = corner_sectors(trace[0].trace.as_deref().unwrap_or_default());
        let mut reports = Vec::with_capacity(sectors.len());
        let mut random_state = 0xd192_eda3_u32;
        let mut sample = || {
            random_state = random_state.wrapping_mul(1664525).wrapping_add(1013904223);
            ((random_state >> 8) as f32 / 8388608.) - 1.
        };
        for [from, to] in sectors {
            if !cold_screen::has_budget_ms(1500) { break; }
            let track = self.track.as_ref().unwrap();
            let span = to - from;
            let start = (from - span.mul_add(0.8, 5.)).floor().max(0.) as usize;
            let end = ((to + span.mul_add(1.0, 8.)).ceil() as usize).min(track.road.len() - 1);
            if end <= start + 4 { continue; }
            let original: Vec<_> = (start..=end).map(|i| (track.road[i], track.edges[i])).collect();
            let base_plan = route.plans[0].clone();
            let baseline = worst_finish(&times);
            let mut best = ([0.; 9], false);
            let mut beam = vec![(best, times[0])];
            let mut proposals = 0;
            let set_trial = |scene: &mut Self, route: &mut WholeRoute, (params, full_gas): ([f32; 9], bool)| {
                apply_corner_profile(scene.track.as_mut().unwrap(), start, &original,
                    [params[0], params[1], params[2], params[3], params[4], params[5]], None);
                route.plans[0] = if full_gas {
                    let first = (from - if steering { 5. } else { 2. }).max(0.);
                    let last = (to + if steering { 5. } else { 2. }).min(end as f32);
                    if steering {
                        let breaks = [first, from + span * 0.25, from + span * 0.7, last];
                        let edits: Vec<_> = breaks.windows(2).zip(&params[6..]).map(|(zone, &trim)| {
                            RouteEdit(zone[0], zone[1], 1., 0., false, trim, 0., 0., None, None)
                        }).collect();
                        overlay_route(&base_plan, &edits)
                    } else {
                        overlay_route(&base_plan, &[RouteEdit(first, last, 1., 0., false, 0., 0., 0., None, None)])
                    }
                } else {
                    base_plan.clone()
                };
            };
            'scales: for scale in [1., 0.8, 0.55, 0.36, 0.24] {
                let mut ranked = beam.clone();
                for trial_id in 0..128 {
                    if !cold_screen::has_budget_ms(250) { break 'scales; }
                    let (mut params, mut full_gas) = beam[trial_id % beam.len()].0;
                    let tune = [2.3, 2.3, 2.3, 10., 14., 10., 0.17, 0.17, 0.17];
                    let dimensions = if steering { 9 } else { 6 };
                    for (param, &step) in params[..dimensions].iter_mut().zip(&tune) {
                        *param = (*param + sample() * step * scale).clamp(-step, step * 1.5);
                    }
                    if trial_id % 5 == 0 { full_gas = !full_gas; }
                    let candidate = (params, full_gas);
                    set_trial(self, route, candidate);
                    proposals += 1;
                    if let Some(score) = self.cold_times(route, &releases[..1], None)? {
                        ranked.push((candidate, score[0]));
                    }
                }
                ranked.sort_by(|a, b| a.1.total_cmp(&b.1));
                if steering {
                    let mut remaining = [8_usize, 8];
                    ranked.retain(|(candidate, _)| {
                        let count = &mut remaining[usize::from(candidate.1)];
                        let keep = *count > 0;
                        *count = count.saturating_sub(1);
                        keep
                    });
                } else {
                    ranked.truncate(12);
                }
                for &(candidate, _) in &ranked {
                    set_trial(self, route, candidate);
                    if let Some(result) = self.cold_times(route, releases, None)?
                        && worst_finish(&result) < worst_finish(&times)
                    {
                        times = result;
                        best = candidate;
                    }
                }
                beam = ranked;
                if !beam.iter().any(|(candidate, _)| *candidate == best) { beam.push((best, times[0])); }
            }
            set_trial(self, route, best);
            reports.push(CornerSector { phases: [from, to], proposals, gain_s: baseline - worst_finish(&times), steering });
        }
        Ok((times, reports))
    }

    fn cold_times(&self, route: &WholeRoute, releases: &[RouteRelease], faster_than: Option<&[f64]>)
        -> Result<Option<Vec<f64>>, &'static str>
    {
        let mut times = Vec::with_capacity(releases.len());
        for (i, release) in releases.iter().enumerate() {
            let result = self.evaluate_policies(route, &route.plans, &route.launches, None, Some(release))?;
            let Some(time) = result[0].time_s else { return Ok(None); };
            if faster_than.is_some_and(|limits| time >= limits[i]) { return Ok(None); }
            times.push(time);
        }
        Ok(Some(times))
    }

    fn tune_cold_track(
        &mut self, route: &WholeRoute, releases: &[RouteRelease], mut times: Vec<f64>,
        widths: &[usize], edits: &[[f32; 2]],
    ) -> Result<Vec<f64>, &'static str> {
        for &width in widths {
            let last = self.track.as_ref().unwrap().road.len() - 1;
            for start in (0..last).step_by(width / 2) {
                if !cold_screen::has_budget_ms(300) { return Ok(times); }
                let end = (start + width).min(last);
                let track = self.track.as_ref().unwrap();
                let original: Vec<_> = (start..=end).map(|i| (track.road[i], track.edges[i])).collect();
                // Changes to the same window are independent up to selection. Keep
                // selection ordered so worker scheduling cannot change the policy.
                let scores = std::thread::scope(|scope| {
                    let jobs: Vec<_> = edits.iter().map(|&edit| {
                        let original = &original;
                        let scene = &*self;
                        scope.spawn(move || {
                            let mut candidate = track.clone();
                            change_track_window(&mut candidate, start, original, edit);
                            let outcomes = scene.evaluate_policy_batch(route, &route.plans, &route.launches,
                                None, releases.first(), None, Some(&candidate))?;
                            Ok(outcomes[0].time_s)
                        })
                    }).collect();
                    jobs.into_iter().map(|job| job.join().expect("cold-track worker"))
                        .collect::<Result<Vec<_>, &'static str>>()
                })?;
                cold_screen::count_cpu(scores.len());
                let mut accepted = [0., 0.];
                for (&edit, score) in edits.iter().zip(scores) {
                    if !score.is_some_and(|time| time < times[0]) { continue; }
                    change_track_window(self.track.as_mut().unwrap(), start, &original, edit);
                    if let Some(candidate) = self.cold_times(route, releases, Some(&times))? {
                        accepted = edit;
                        times = candidate;
                    }
                }
                change_track_window(self.track.as_mut().unwrap(), start, &original, accepted);
            }
        }
        Ok(times)
    }

    pub fn improve_route(&self, request: RouteImprovement) -> Result<Vec<ImprovementRound>, &'static str> {
        let RouteImprovement { mut refinement, rounds } = request;
        self.improve_refinement(&mut refinement, rounds)
    }

    fn improve_refinement(&self, refinement: &mut RouteRefinement, rounds: usize) -> Result<Vec<ImprovementRound>, &'static str> {
        if !(1..=12).contains(&rounds) || !refinement.windows.is_empty()
            || refinement.paired_reference.is_some() || refinement.route.plans.len() != 1
        {
            return Err("route improvement needs one starting plan and one to twelve rounds");
        }
        refinement.automatic_windows = true;
        let started = Instant::now();
        let mut history = Vec::with_capacity(rounds);
        for _ in 0..rounds {
            if !cold_screen::has_budget_ms(1500) { break; }
            refinement.paired_reference = Some(refinement.route.plans[0].clone());
            let mut results = self.refine_route(refinement)?.into_iter();
            let incumbent = results.next().ok_or("route refinement omitted the incumbent")?;
            let accepted = results.find(|trial| {
                if incumbent.times_s.iter().all(Option::is_some) {
                    trial.paired_gains_s.iter().all(|gain| gain.is_some_and(|value| value > 0.))
                } else {
                    trial.times_s.iter().zip(&incumbent.times_s).all(|(new, old)| old.is_none() || new.is_some())
                        && trial.compare(&incumbent).is_lt()
                }
            });
            if let Some(winner) = &accepted {
                refinement.route.plans[0].clone_from(&winner.plan);
            }
            let finished = accepted.is_none();
            history.push(ImprovementRound { elapsed_s: started.elapsed().as_secs_f64(), incumbent, accepted });
            if finished { break; }
        }
        Ok(history)
    }

    pub fn refine_route(&self, request: &RouteRefinement) -> Result<Vec<RefinedRoute>, &'static str> {
        let RouteRefinement { route, windows, automatic_windows, shape_braking, wheel_streams, additional_releases, paired_reference, blend_windows, beam, depth } = request;
        let (automatic_windows, beam, depth) = (*automatic_windows, *beam, *depth);
        let mut windows = windows.clone();
        let releases: Vec<_> = wheel_streams.iter().copied()
            .map(|rng| RouteRelease { rng, state: None, initial_pedal: route.initial_pedal, driver: None })
            .chain(additional_releases.iter().cloned())
            .collect();
        if route.plans.len() != 1 || route.trace_policy.is_some() || automatic_windows == !windows.is_empty()
            || windows.len() > 512 || windows.iter().any(Vec::is_empty)
            || blend_windows.iter().any(|[id, divisions]| *id >= windows.len() || !(2..=32).contains(divisions))
            || !(1..=12).contains(&releases.len()) || !(1..=24).contains(&beam)
            || !(1..=8).contains(&depth)
            || releases.iter().any(|release| !(-1. ..=1.).contains(&release.initial_pedal)
                || release.state.as_ref().is_some_and(|s| s.gear == 0 || s.gear >= self.ratios.len()
                    || s.selected == 0 || s.selected >= self.ratios.len()))
        {
            return Err("invalid route refinement search");
        }
        let mut prefix = Vec::new();
        if automatic_windows {
            let replay = if cold_screen::active() { PolicyReplay::Capture(&mut prefix) } else { PolicyReplay::Full };
            let baseline = self.evaluate_policy_replay(&route, &route.plans, &route.launches, Some(0), releases.first(),
                None, None, replay)?;
            let limit = (self.track.as_ref().ok_or("automatic search needs a surveyed track")?.road.len() - 1) as f32;
            windows = automatic_route_windows(baseline[0].trace.as_deref().unwrap_or_default(), limit,
                baseline[0].first_off_asphalt.is_some(), *shape_braking);
        }
        if windows.len() + blend_windows.iter().map(|[_, divisions]| divisions - 1).sum::<usize>() > 512 {
            return Err("blended route refinement exceeds 512 windows");
        }
        for &[id, divisions] in blend_windows {
            let variants: Vec<_> = (1..divisions).map(|i| {
                blend_route_window(&route.plans[0], &windows[id], i as f32 / divisions as f32)
            }).collect();
            windows.extend(variants);
        }
        let comparison = paired_reference.as_ref().map(|reference| {
            releases.iter().map(|release| {
                self.evaluate_policies(route, std::slice::from_ref(reference), &route.launches, None, Some(release))
                    .map(|rows| rows[0].time_s)
            }).collect::<Result<Vec<_>, _>>()
        }).transpose()?;
        let channels: Vec<_> = windows.iter().map(|rows| {
            usize::from(rows.iter().any(|row| row.8.is_some()))
                | (usize::from(rows.iter().any(|row| row.9.is_some())) << 1)
        }).collect();
        let compatible: Vec<Vec<_>> = windows.iter().enumerate().map(|(i, a)| {
            windows.iter().enumerate().map(|(j, b)| i != j && compatible_windows(a, b)).collect()
        }).collect();
        let score = |measures: &mut [RefinedRoute], first: usize, end: usize| -> Result<(), &'static str> {
            for batch in measures.chunks_mut(32) {
                let plans: Vec<_> = batch.iter().map(|row| row.plan.clone()).collect();
                let launches = vec![route.launches.first().copied().flatten(); plans.len()];
                for (release_id, release) in releases.iter().enumerate().take(end).skip(first) {
                    let replay = if release_id == 0 && !prefix.is_empty() && plans.len() > 1 {
                        PolicyReplay::Continue(&route.plans[0], &prefix)
                    } else { PolicyReplay::Full };
                    let outcomes = self.evaluate_policy_replay(route, &plans, &launches, None, Some(release),
                        None, None, replay)?;
                    for (row, rollout) in batch.iter_mut().zip(outcomes) {
                        row.times_s.push(rollout.time_s);
                        row.progress.push(rollout.progress_index);
                        if let Some(reference_times) = &comparison {
                            row.paired_gains_s.push(reference_times[release_id].zip(rollout.time_s)
                                .map(|(base, time)| base - time));
                        }
                    }
                }
            }
            Ok(())
        };
        let shortlist = |ranked: &mut Vec<RefinedRoute>, limit: usize| {
            ranked.sort_by(RefinedRoute::compare);
            let mut slots = [limit; 4];
            ranked.retain(|row| {
                let class = row.windows.iter().fold(0, |mask, &i| mask | channels[i]);
                let slot = &mut slots[class];
                let keep = *slot > 0;
                *slot = slot.saturating_sub(1);
                keep
            });
        };
        let evaluate = |groups: Vec<Vec<usize>>| -> Result<Vec<RefinedRoute>, &'static str> {
            if groups.len() > 1 && !cold_screen::has_budget_ms(2500) { return Ok(Vec::new()); }
            let mut ranked: Vec<_> = groups.into_iter().map(|group| {
                let edits = group.iter().fold(Vec::new(), |rows, &i| overlay_route(&rows, &windows[i]));
                RefinedRoute {
                    windows: group, plan: overlay_route(&route.plans[0], &edits),
                    times_s: Vec::with_capacity(releases.len()), progress: Vec::with_capacity(releases.len()),
                    paired_gains_s: Vec::new(),
                }
            }).collect();
            let screen = automatic_windows && releases.len() > 1 && ranked.len() > beam * 4;
            let first = if screen {
                let gpu = if cold_screen::gpu_accepts(ranked.len()) {
                    let classes: Vec<_> = ranked.iter().map(|row| row.windows.iter().fold(0, |mask, &i| mask | channels[i])).collect();
                    let plans: Vec<_> = ranked.iter().map(|row| row.plan.clone()).collect();
                    cold_screen::screen(self.track.as_ref().ok_or("cold screening requires surveyed track")?,
                        &plans, route.launches.first().copied().flatten(), &classes, beam * 4, None, &route.plans[0])?
                } else { None };
                if let Some(gpu) = gpu {
                    let started = Instant::now();
                    let mut finalists: Vec<_> = gpu.selected.iter().map(|&i| ranked[i].clone()).collect();
                    score(&mut finalists, 0, 1)?;
                    let times: Vec<_> = finalists.iter().map(|row| row.times_s[0]).collect();
                    if gpu.verify(&times, started.elapsed()) { ranked = finalists; } else { score(&mut ranked, 0, 1)?; }
                } else {
                    score(&mut ranked, 0, 1)?;
                }
                shortlist(&mut ranked, beam * 4);
                1
            } else {
                0
            };
            score(&mut ranked, first, releases.len())?;
            shortlist(&mut ranked, beam);
            Ok(ranked)
        };
        let mut frontier = evaluate((0..windows.len()).map(|i| vec![i]).collect())?;
        let singletons: Vec<_> = frontier.iter().map(|result| result.windows[0]).collect();
        let incumbent = evaluate(vec![Vec::new()])?.remove(0);
        let mut best = vec![incumbent];
        for _ in 1..depth {
            let mut combinations = std::collections::BTreeSet::new();
            for result in &frontier {
                for &candidate in &singletons {
                    if result.windows.iter().all(|&i| compatible[candidate][i]) {
                        let mut group = result.windows.clone();
                        group.push(candidate);
                        group.sort_unstable();
                        combinations.insert(group);
                    }
                }
            }
            best.append(&mut frontier);
            if combinations.is_empty() { break; }
            frontier = evaluate(combinations.into_iter().collect())?;
        }
        best.append(&mut frontier);
        best[1..].sort_by(RefinedRoute::compare);
        best.truncate(beam + 1);
        Ok(best)
    }

    pub fn scan_shifts(&self, scan: ShiftScan) -> Result<Vec<ShiftScanResult>, &'static str> {
        let ShiftScan { route, windows, wheel_streams, samples } = scan;
        if route.plans.len() != 1 || route.trace_policy.is_some() || !(1..=2).contains(&windows.len())
            || !(2..=17).contains(&samples) || !(1..=8).contains(&wheel_streams.len())
            || windows.windows(2).any(|pair| pair[0].end > pair[1].start)
            || windows.iter().any(|w| !(0. <= w.start && w.start <= w.first_request
                && w.first_request < w.last_request && w.last_request < w.end)
                || ![w.from, w.to].iter().all(|&g| g > 0 && usize::from(g) <= route.shift_model.gear_count)
                || w.from == w.to) {
            return Err("invalid shift scan windows");
        }
        let mut candidates = vec![(Vec::new(), route.plans[0].clone())];
        for window in &windows {
            let mut expanded = Vec::new();
            for (phases, plan) in candidates {
                for index in 0..samples {
                    let fraction = index as f32 / (samples - 1) as f32;
                    let request = window.first_request + fraction * (window.last_request - window.first_request);
                    let before = overlay_shift(&plan, window.start, request, window.from);
                    let after = overlay_shift(&before, request, window.end, window.to);
                    let mut schedule = phases.clone();
                    schedule.push(request);
                    expanded.push((schedule, after));
                }
            }
            candidates = expanded;
        }
        candidates.insert(0, (Vec::new(), route.plans[0].clone()));
        let mut ranked = Vec::with_capacity(candidates.len());
        for batch in candidates.chunks(32) {
            let plans: Vec<_> = batch.iter().map(|(_, plan)| plan.clone()).collect();
            let launches = vec![route.launches.first().copied().flatten(); plans.len()];
            let mut results: Vec<_> = batch.iter().map(|(phases, plan)| ShiftScanResult {
                plan: plan.clone(), request_phases: phases.clone(), times_s: Vec::new(),
            }).collect();
            for &rng in &wheel_streams {
                let release = RouteRelease { rng, initial_pedal: route.initial_pedal, state: None, driver: None };
                let scores = self.evaluate_policies(&route, &plans, &launches, None, Some(&release))?;
                for (row, score) in results.iter_mut().zip(scores) { row.times_s.push(score.time_s); }
            }
            ranked.extend(results);
        }
        let baseline = ranked[0].times_s.clone();
        let score = |row: &ShiftScanResult| {
            row.times_s.iter().zip(&baseline).map(|(&time, &base)| match (time, base) {
                (None, _) => f64::INFINITY,
                (Some(time), Some(base)) => time - base,
                (Some(time), None) => time,
            }).fold(f64::NEG_INFINITY, f64::max)
        };
        ranked[1..].sort_by(|a, b| score(a).total_cmp(&score(b)));
        ranked.truncate(16);
        Ok(ranked)
    }

    pub fn search_launches(&self, request: LaunchSearch) -> Result<LaunchReport, &'static str> {
        let LaunchSearch { route, wheel_streams } = request;
        if !(1..=8).contains(&wheel_streams.len()) {
            return Err("launch search requires one to eight wheel streams");
        }
        let releases: Vec<_> = wheel_streams.into_iter().map(|rng| RouteRelease {
            rng, state: None, initial_pedal: route.initial_pedal, driver: None,
        }).collect();
        self.evaluate_launches(route, &releases).map(|(_, report)| report)
    }

    fn evaluate_launches(&self, mut route: WholeRoute, releases: &[RouteRelease]) -> Result<(WholeRoute, LaunchReport), &'static str> {
        let started = std::time::Instant::now();
        if route.gates.is_empty() || route.plans.len() != 1 || releases.is_empty() {
            return Err("launch search requires one spatial plan, timing gates and wheel streams");
        }
        let incumbent = route.launches.first().copied().flatten();
        let later_gates = route.gates.split_off(1);
        let mut candidates = vec![incumbent];
        for hold_ticks in (0..=96).step_by(8) {
            let hold_levels: &[_] = if hold_ticks == 0 { &[0.] } else { &[0.45, 0.65, 0.82, 0.95, 1.] };
            for &hold_clutch in hold_levels {
                for release_ticks in [0, 8, 16, 32] {
                    let release_levels: &[_] = if release_ticks == 0 { &[0.] } else { &[0., 0.2, 0.4, 0.6] };
                    for &release_clutch in release_levels {
                        if hold_ticks + release_ticks == 0 { continue; }
                        for gas in [0.6, 0.8, 1.] {
                            candidates.push(Some(Launch { hold_ticks, hold_clutch, release_ticks, release_clutch, gas }));
                        }
                    }
                }
            }
        }
        let first_gate = |launches: &[Option<Launch>], offset: usize| -> Result<Vec<(usize, f64)>, &'static str> {
            let mut scores = Vec::new();
            for (batch, launches) in launches.chunks(32).enumerate() {
                let plans = vec![route.plans[0].clone(); launches.len()];
                let results = self.evaluate_policies(&route, &plans, launches, None, releases.first())?;
                scores.extend(results.into_iter().enumerate().filter_map(|(i, result)| {
                    result.time_s.map(|time| (offset + batch * 32 + i, time))
                }));
            }
            Ok(scores)
        };
        let mut ranked = first_gate(&candidates, 0)?;
        let baseline = ranked.iter().find(|result| result.0 == 0).copied().ok_or("launch reference missed the first gate")?;
        ranked.retain(|result| result.0 != 0);
        ranked.sort_by(|a, b| a.1.total_cmp(&b.1));
        let mut families = std::collections::HashSet::new();
        let parents: Vec<_> = ranked.iter().filter_map(|&(index, _)| candidates[index])
            .filter(|launch| families.insert((launch.hold_ticks, launch.hold_clutch.to_bits())))
            .take(6)
            .collect();
        let mut known: std::collections::HashSet<_> = candidates.iter().flatten().map(|launch| launch.key()).collect();
        let coarse_count = candidates.len();
        for parent in parents {
            for hold_delta in [-4, -2, 0, 2, 4] {
                for release_delta in [-4, 0, 4] {
                    for pressure_delta in [-0.025, 0., 0.025] {
                        for release_pressure_delta in [-0.05, 0., 0.05] {
                            let launch = Launch {
                                hold_ticks: parent.hold_ticks.saturating_add_signed(hold_delta),
                                release_ticks: parent.release_ticks.saturating_add_signed(release_delta),
                                hold_clutch: (parent.hold_clutch + pressure_delta).clamp(0., 1.),
                                release_clutch: (parent.release_clutch + release_pressure_delta).clamp(0., 1.),
                                gas: parent.gas,
                            };
                            if known.insert(launch.key()) {
                                candidates.push(Some(launch));
                            }
                        }
                    }
                }
            }
        }
        ranked.extend(first_gate(&candidates[coarse_count..], coarse_count)?);
        ranked.sort_by(|a, b| a.1.total_cmp(&b.1));
        ranked.truncate(63);
        ranked.insert(0, baseline);
        route.gates.extend(later_gates);
        let mut output = Vec::with_capacity(ranked.len());
        for group in ranked.chunks(32) {
            let launches: Vec<_> = group.iter().map(|&(index, _)| candidates[index]).collect();
            let plans = vec![route.plans[0].clone(); launches.len()];
            let mut rows: Vec<_> = group.iter().zip(launches.iter()).map(|(&(_, time), &launch)| {
                LaunchResult { launch, first_gate_s: time, times_s: Vec::with_capacity(releases.len()) }
            }).collect();
            for release in releases {
                for (row, result) in rows.iter_mut().zip(self.evaluate_policies(&route, &plans, &launches, None, Some(release))?) {
                    row.times_s.push(result.time_s);
                }
            }
            output.extend(rows);
        }
        Ok((route, LaunchReport { tested: candidates.len(), seconds: started.elapsed().as_secs_f64(), finalists: output }))
    }

    pub fn audit_actions(&self, audit: ActionAudit) -> Result<Vec<AuditStep>, &'static str> {
        if audit.reanchor_ticks == 0 {
            return Err("audit reanchor interval must be positive");
        }
        if audit.wheel_streams.as_ref().is_some_and(|streams| streams.len() != audit.commands.len()) {
            return Err("audit requires one wheel stream state per native tick");
        }
        if matches!(audit.anchor, AuditAnchor::WheelRoughness | AuditAnchor::WheelContacts)
            && audit.wheel_streams.is_none()
        {
            return Err("wheel audit anchors require the captured random stream");
        }
        if audit.states.len() != audit.commands.len() + 1
            || audit.states.iter().any(|s| {
                s.gear == 0
                    || s.gear >= self.ratios.len()
                    || s.selected == 0
                    || s.selected >= self.ratios.len()
            })
        {
            return Err(
                "audit requires a state for each side of every native tick in forward gear",
            );
        }
        let default_stream = self.state().roughness.rng;
        let mut output = Vec::with_capacity(audit.commands.len());
        let mut state = audit.states[0].clone();
        for (i, command) in audit.commands.iter().enumerate() {
            let measured = &audit.states[i];
            if i % audit.reanchor_ticks == 0 {
                state = measured.clone();
                state.roughness.rng = audit.wheel_streams.as_ref().map_or(default_stream, |streams| streams[i]);
            } else {
                match audit.anchor {
                    AuditAnchor::None => {}
                    AuditAnchor::WheelRoughness | AuditAnchor::WheelContacts => {
                        state.roughness = measured.roughness.clone();
                        state.roughness.rng = audit.wheel_streams.as_ref().unwrap()[i];
                        if matches!(audit.anchor, AuditAnchor::WheelContacts) {
                            state.contacts = measured.contacts.clone();
                            state.wheel_locked = measured.wheel_locked;
                            state.wheel_spinning = measured.wheel_spinning;
                            state.wheel_spin_ramp = measured.wheel_spin_ramp;
                            state.wheel_bottomed = measured.wheel_bottomed;
                        } else {
                            state.contacts.offset = measured.contacts.offset;
                        }
                    }
                    AuditAnchor::BodyPose => {
                        state.position = measured.position;
                        state.centre = measured.centre;
                        state.axes = measured.axes;
                    }
                }
            }
            let gear = (audit.states[i + 1].selected != audit.states[i].selected)
                .then_some(audit.states[i + 1].selected);
            self.step(
                &mut state,
                command.steer,
                gear,
                Some((command, self.clutch_limit(command.clutch))),
            );
            output.push(AuditStep::from(&state));
        }
        Ok(output)
    }

    pub fn build(&self) -> &'static str {
        if self.build_10 { "1.0" } else { "1.2" }
    }

    pub fn validate(&self) -> Result<(), &'static str> {
        if self.version != 1
            || self.road_material_mask == Some(0)
            || self.adaptive_steering_from > 0 && (!self.adaptive_steering
                || self.track.as_ref().is_none_or(|track| self.adaptive_steering_from as usize >= track.road.len()))
            || self.curve.len() < 2
            || !(3..=256).contains(&self.ratios.len())
            || self.controls.is_empty()
            || self.planes.is_empty()
            || self.segments.is_empty()
            || self.planes.len() != self.triangles.len()
            || self.wheel_spin.is_some_and(|wheels| wheels.iter().any(|&[window, rate]|
                !window.is_finite() || window <= 0. || !rate.is_finite() || rate < 0.))
            || (!self.triangle_materials.is_empty() && (self.triangle_materials.len() != self.triangles.len()
                || !self.material_side_reference.is_finite() || self.material_side_reference <= 0.
                || self.triangle_materials.iter().chain(&self.initial.contacts.material).any(|&m|
                    self.surfaces.get(usize::from(m)).is_none_or(Option::is_none))))
            || !self.driven.contains(&true)
            || self.initial.gear == 0
            || self.initial.gear >= self.ratios.len()
            || self.initial.selected == 0
            || self.initial.selected >= self.ratios.len()
            || self.engine.clutch_target <= 0.0
            || !self.engine.clutch_target.is_finite()
            || self.engine.redline <= 0.0
            || !self.engine.redline.is_finite()
            || !self.controls.iter().all(|v| (-1.0..=1.0).contains(v))
            || !self.ratios[1..]
                .iter()
                .flatten()
                .all(|v| v.is_finite() && *v > 0.0)
            || self.shifts.iter().any(|&tick| tick >= self.controls.len())
            || self.brakes.as_ref().is_some_and(|b| {
                b.max_force
                    .iter()
                    .chain([&b.parking_force, &b.parking_ramp, &b.service_ramp])
                    .any(|x| !x.is_finite() || *x <= 0.)
                    || !b.parking_wheels.contains(&true)
                    || b.clutch_linearity.is_some_and(|value| !(0. ..=1.).contains(&value))
                    || b.launch_rearm_rps.is_some_and(|value| !value.is_finite() || value < 0.)
                    || b.locked_grip.is_some_and(|values| values.iter().any(|value| !(0. ..=1.).contains(value)))
            })
            || self
                .track
                .as_ref()
                .is_some_and(|track| track.road.len() < 2 || track.road.len() != track.edges.len()
                    || track.finish_index.is_some_and(|index| index >= track.road.len()))
        {
            return Err("invalid powered asphalt scenario");
        }
        Ok(())
    }

    fn state(&self) -> State {
        let mut state = self.initial.clone();
        state.roughness.rng = self.roughness_rng.unwrap_or_else(|| {
            std::array::from_fn(|i| self.seed.wrapping_add((i as u32).wrapping_mul(0x9e3779b9)))
        });
        state
    }

    fn station(&self, [x, _, z]: V3) -> f32 {
        let mut nearest = f64::INFINITY;
        let mut station = 0.0f32;
        for &[ox, oz, sx, sz, squared, length, start] in &self.segments {
            let fraction = (((x - ox as f32) * sx as f32 + (z - oz as f32) * sz as f32)
                / squared as f32)
                .clamp(0.0, 1.0);
            let dx = f64::from(x) - f64::from(ox as f32 + sx as f32 * fraction);
            let dz = f64::from(z) - f64::from(oz as f32 + sz as f32 * fraction);
            let distance = dx * dx + dz * dz;
            let progress = start as f32 + fraction * length as f32;
            if distance < nearest || distance == nearest && progress < station {
                nearest = distance;
                station = progress;
            }
        }
        station
    }

    fn spatial_brake_pressure(&self, policy: crate::fleet::BrakeRelease, state: &State) -> f32 {
        use crate::fleet::{BrakeContact, contact_brake_pressure};
        let demand = policy.pressure_at(state.speed);
        let Some(brakes) = self.brakes.as_ref().filter(|_| policy.grip_reserve > 0. && demand > 0.) else {
            return demand;
        };
        let contact = &state.contacts;
        let wheels = std::array::from_fn(|i| {
            let default_locked = brakes.locked_grip.map_or(1., |values| values[i]);
            let [longitudinal, cap, full_grip_sine, locked, spin_loss] = self.surfaces
                .get(usize::from(contact.material[i])).and_then(Option::as_ref)
                .map_or([self.long_grip, self.force_limit, self.full_grip_sine, default_locked, 0.], |surface| {
                    let tyre = surface.tyres[i];
                    [tyre.longitudinal, tyre.force_cap, tyre.full_grip, tyre.locked, tyre.spin_loss[0]]
                });
            let grip = longitudinal - if state.wheel_spinning[i] { spin_loss * state.wheel_spin_ramp[i] } else { 0. };
            let scale = if state.wheel_locked[i] { locked } else { 1. };
            BrakeContact { velocity: contact.velocity[i], rolling: contact.rolling[i],
                longitudinal_limit: cap.min((grip * contact.load[i].max(0.)) * scale),
                service_force: brakes.max_force[i], full_grip_sine }
        });
        contact_brake_pressure(demand, policy.grip_reserve, &wheels)
    }

    fn step(
        &self,
        s: &mut State,
        command: f32,
        gear: Option<usize>,
        power: Option<(&Command, f32)>,
    ) {
        let old_speed = s.speed;
        let [ratio, divisor] = self.ratios[s.gear];
        let shaft_speed = ((s.rpm / 60.) as f32 / ratio) * divisor;
        let waiting = s.selected != s.gear;
        let lugging =
            !waiting && s.selected > 1 && s.rpm <= 0.53 * (f64::from(self.engine.redline) * 60.0);
        if let Some(gear) = gear {
            s.selected = gear;
        }
        s.wait = if gear.is_some() {
            0.85
        } else {
            (s.wait - STEP).max(0.0)
        };
        s.lug = if lugging && gear.is_none() {
            s.lug + STEP
        } else {
            0.0
        };
        let mut service = [0.; WHEELS];
        let mut parking = [0.; WHEELS];
        if let (Some(brakes), Some((control, _))) = (&self.brakes, power) {
            // Engine clears the setter's accumulator whenever applied service brake is zero.
            let ramp = if control.brake > 0. {
                (s.brake as f32 + DT).min(brakes.service_ramp)
            } else {
                0.
            };
            s.brake = f64::from(ramp);
            let applied = if self.secondary_controls {
                control.brake
            } else {
                (ramp / brakes.service_ramp) * control.brake
            };
            service = brakes.max_force.map(|force| force * applied);
            s.parking_ramp = if control.handbrake {
                (s.parking_ramp + DT).min(brakes.parking_ramp)
            } else {
                0.
            };
            let applied = (s.parking_ramp / brakes.parking_ramp) * brakes.parking_force;
            parking = brakes
                .parking_wheels
                .map(|enabled| if enabled { applied } else { 0. });
        } else {
            s.brake += (1.0 - (-STEP / 0.11).exp()) * -s.brake;
        }
        let gas = power.map_or(1.0, |(control, _)| control.gas);
        let manual_secondary = !self.build_10 && self.secondary_controls && s.gearbox_flags & 0x20 != 0;
        let closed_throttle = gas <= self.engine.minimum_throttle;
        let pending_shift = manual_secondary && s.gear > 1 && s.selected != s.gear && !s.launching;
        // In 1.2 a pending manual shift owns the clutch release ramp. MotorRot
        // applies the pedal limit again during recovery, after engaging the gear.
        let pedal_limit = power.and_then(|(_, coupling)| (!pending_shift).then_some(coupling));
        if let Some(limit) = pedal_limit {
            if s.selected == 1 && s.gear == 1
                && let Some(rearm) = self.brakes.as_ref().and_then(|actuators| actuators.launch_rearm_rps)
            {
                let below_idle = s.rpm / 60. < f64::from(self.curve[0][0]);
                if gas > self.engine.minimum_throttle {
                    s.launching |= s.rpm / 60. < f64::from(rearm);
                } else {
                    if below_idle {
                        s.clutch = 0.;
                    } else if s.launching {
                        // The native gas lift exits automatic launch and takes the current pedal limit.
                        s.clutch = limit;
                    }
                    s.launching = false;
                    s.latch = 0.;
                }
            }
            // 1.2 Tick copies the requested limit before Engine for a steady manual
            // gearbox above idle when the throttle is closed, including pedal release.
            let manual_return = manual_secondary && s.gearbox_flags & 3 == 0
                && s.rpm / 60. > f64::from(self.curve[0][0])
                && closed_throttle;
            if s.selected == s.gear && !s.launching
                && (manual_return || s.clutch >= self.engine.clutch_target)
            {
                s.clutch = limit;
            }
        }
        let mut freeze = (!self.build_10 && self.secondary_controls).then(|| super::power::LaunchFreeze {
            frozen: s.gearbox_flags & 8 != 0,
            slowing: s.previous_speed.is_some_and(|previous| previous > old_speed),
        });
        let [
            motor,
            torque,
            clutch,
            latch,
            launch_value,
            launch,
            launching,
        ] = prepare_with_pedal(
            &self.engine,
            &self.curve,
            s.rpm,
            old_speed,
            gas,
            s.clutch,
            ratio,
            divisor,
            s.latch,
            s.launching && s.selected == 1,
            pedal_limit,
            freeze.as_mut(),
        );
        s.latch = latch;
        s.launching = launching != 0.0;
        if let Some(history) = freeze {
            s.gearbox_flags = (s.gearbox_flags & !12)
                | (u32::from(s.launching) << 2) | (u32::from(history.frozen) << 3);
        }
        s.previous_speed = Some(old_speed);
        let c = &s.contacts;
        let load = if s.wheel_bottomed.is_some() { c.load.map(|load| load.max(0.)) } else { c.load };
        let locked_grip = self.brakes.as_ref().and_then(|brakes| brakes.locked_grip);
        let material_grip = self.side_grip / self.material_side_reference;
        let tyres: [SurfaceTyre; WHEELS] = std::array::from_fn(|i| {
            let surface = self.surfaces.get(usize::from(c.material[i])).and_then(Option::as_ref);
            let mut tyre = surface
                .map_or_else(|| SurfaceTyre {
                    rolling: self.rolling_ratio, longitudinal: self.long_grip, lateral: self.side_grip,
                    force_cap: self.force_limit, full_grip: self.full_grip_sine,
                    locked: locked_grip.map_or(1., |values| values[i]),
                    spin_loss: [0.; 2],
                }, |surface| surface.tyres[i]);
            if let Some(settings) = self.wheel_spin.as_ref() {
                if s.wheel_spinning[i] && load[i] > 0. {
                    let [window, rate] = settings[i];
                    let target = ((shaft_speed - old_speed) / window).clamp(0., 1.);
                    let ramp = &mut s.wheel_spin_ramp[i];
                    if *ramp < target {
                        *ramp += DT * rate;
                    }
                    *ramp = ramp.min(target);
                    tyre.longitudinal -= tyre.spin_loss[0] * *ramp;
                    tyre.lateral -= tyre.spin_loss[1] * *ramp;
                }
            }
            if surface.is_some() {
                tyre.lateral *= material_grip;
            }
            tyre
        });
        let grip_scale = |i: usize| if s.wheel_locked[i] { tyres[i].locked } else { 1. };
        let long: [f32; WHEELS] = std::array::from_fn(|i|
            tyres[i].force_cap.min((tyres[i].longitudinal * load[i]) * grip_scale(i)));
        let side: [f32; WHEELS] = std::array::from_fn(|i|
            tyres[i].force_cap.min((tyres[i].lateral * load[i]) * grip_scale(i)));
        let driven = self.driven.iter().filter(|&&drive| drive).count() as f32;
        let native_drive_cap = self.brakes.as_ref().and_then(|brakes| brakes.drive_cap_gear)
            .map(|minimum| s.gear as i32 >= minimum);
        let tyre_forces: [V3; WHEELS] = std::array::from_fn(|i| {
            let radius = self.wheels[i].radius;
            let thrust = ((torque / driven) * u8::from(self.driven[i]) as f32) / radius;
            let (force, thrust, side_skid) = tyre_with_brakes(
                c.velocity[i],
                c.rolling[i],
                load[i],
                thrust,
                tyres[i].rolling / radius,
                long[i],
                side[i],
                tyres[i].full_grip,
                service[i],
                parking[i],
                native_drive_cap,
            );
            s.wheel_spinning[i] = self.wheel_spin.is_some() && self.driven[i] && load[i] > 0.
                && (shaft_speed - old_speed).abs() > 2. && thrust.abs() > long[i];
            if locked_grip.is_some() {
                s.wheel_locked[i] = load[i] > 0. && (side_skid || service[i] > long[i] || parking[i] > long[i]);
            }
            force
        });
        let support: [V3; WHEELS] = std::array::from_fn(|i| {
            let [x, y, z] = c.normals[i];
            let [a, b, d] = s.axes[1];
            let correction = 1.0 / ((z * d + y * b) + x * a).max(0.5);
            scale(scale(c.normals[i], load[i]), correction)
        });
        let [x, y, z] = s.velocity;
        let magnitude = length((x * x + y * y) + z * z);
        let direction = if magnitude != 0.0 {
            scale(s.velocity, 1.0 / magnitude)
        } else {
            ZERO
        };
        (s.velocity, s.angular) = apply(
            &self.chassis,
            Wheels {
                ground: &c.ground,
                hubs: &c.hubs,
                support: &support,
                tyre: &tyre_forces,
                side_limits: &side,
            },
            s.position,
            s.centre,
            s.axes,
            s.velocity,
            s.angular,
            direction,
            old_speed,
            DT,
            self.build_10,
        );
        let [x, y, z] = s.velocity;
        s.speed = length((x * x + y * y) + z * z);
        let mut moments = (0..WHEELS)
            .rev()
            .filter(|&i| self.driven[i])
            .map(|i| long[i] * self.wheels[i].radius);
        let grip = moments
            .next()
            .map_or(0.0, |first| moments.fold(first, |a, b| a + b));
        let current_coupling = clutch;
        let [rps, clutch, engaged] = finish(
            &self.engine,
            s.rpm,
            s.speed,
            ratio,
            divisor,
            motor,
            clutch,
            DT,
            grip,
            s.selected != s.gear,
            launch != 0.0,
            launch_value,
        );
        s.rpm = f64::from(rps) * 60.0;
        s.clutch = pedal_limit.map_or(clutch, |limit| clutch.min(limit));
        if engaged != 0.0 {
            s.gear = s.selected;
            s.gearbox_flags = (s.gearbox_flags & !3) | 1;
        } else if s.selected != s.gear {
            let was_recovering = gear.is_none() && s.gearbox_flags & 1 != 0;
            let recovering = pending_shift && (closed_throttle || was_recovering);
            s.gearbox_flags = (s.gearbox_flags & !3) | 2 | u32::from(recovering);
        } else if current_coupling + DT * self.engine.clutch_recovery
            > pedal_limit.unwrap_or(self.engine.clutch_target).min(self.engine.clutch_target)
        {
            s.gearbox_flags &= !3;
        }
        (s.position, s.centre, s.axes) = advance(
            s.position,
            s.centre,
            s.axes,
            s.velocity,
            s.angular,
            DT,
            self.rotation_centre,
            self.keep_small,
        );

        let mut prepared = [0.0; 20 * WHEELS];
        let mut hits = [usize::MAX; WHEELS];
        let outside: [u8; WHEELS] =
            std::array::from_fn(|i| u8::from(f64::from(s.steer) * self.mount64[i][0] < 0.0));
        let loaded = s.contacts.load.map(|v| u8::from(v > 0.0));
        let prior_bottomed = s.wheel_bottomed;
        crate::suspension::prepare(
            &self.wheels,
            Previous {
                ground: &s.contacts.ground,
                hubs: &s.contacts.hubs,
                normals: &s.contacts.normals,
                velocity: &s.contacts.velocity,
                travel: &s.contacts.travel,
                length: &s.contacts.length,
                offset: &s.contacts.offset,
                loaded: &loaded,
            },
            &self.steered,
            &outside,
            s.position,
            s.centre,
            s.axes,
            s.velocity,
            s.angular,
            f64::from(s.speed),
            s.steer,
            self.steering.low,
            self.steering.split,
            DT,
            self.build_10,
            &self.planes,
            &self.triangles,
            &mut prepared,
            Some(Airborne {
                mounts: &self.mount64,
                radii: &self.radius64,
                free: &self.free64,
            }),
            s.wheel_bottomed.as_mut().map(|flags| &mut flags[..]),
            self.road_index.as_ref(),
            (!self.triangle_materials.is_empty()).then_some(&mut hits[..]),
        );
        let material = std::array::from_fn(|i| {
            let previous = s.contacts.material[i];
            let next = self.triangle_materials.get(hits[i]).copied().unwrap_or(previous);
            if next != previous {
                s.roughness.travel[i] = (s.roughness.flat[i] + s.roughness.bump[i]) + 1.;
            }
            next
        });
        let matrix = |group| {
            std::array::from_fn(|i| std::array::from_fn(|j| prepared[group * WHEELS + i * 3 + j]))
        };
        s.contacts = Contacts {
            ground: matrix(0),
            hubs: matrix(3),
            normals: matrix(6),
            rolling: matrix(9),
            velocity: matrix(12),
            travel: matrix(17),
            length: std::array::from_fn(|i| prepared[15 * WHEELS + i]),
            load: std::array::from_fn(|i| prepared[16 * WHEELS + i]),
            offset: s.contacts.offset,
            material,
        };
        // The native phase uses the distance from pose integration before stop impulses.
        let [dx, dy, dz] = scale(s.velocity, DT);
        let distance = length((dz * dz + dy * dy) + dx * dx);
        if let (Some(before), Some(after)) = (prior_bottomed, s.wheel_bottomed) {
            let mut linear = ZERO;
            let mut angular = ZERO;
            for i in (0..WHEELS).rev() {
                if !before[i] && after[i] {
                    let (dv, dw) = crate::suspension::compression_stop_impulse(
                        s.axes, sub(s.contacts.ground[i], s.centre), s.contacts.normals[i],
                        s.velocity, s.angular, self.chassis.mass, self.chassis.inverse_inertia,
                    );
                    linear = add(linear, dv);
                    angular = add(angular, dw);
                }
            }
            s.velocity = add(s.velocity, linear);
            s.angular = add(s.angular, angular);
        }
        s.steer = self.steering.update(s.steer, command, old_speed, s.speed);
        s.roughness.advance(&mut s.contacts.offset, distance, material, &self.surfaces);
    }

    pub(crate) fn evaluate_actions(
        &self,
        plan: &[Command],
        mut finish: StraightFinish,
        stations: Option<&[f32]>,
        steering_transition: f32,
    ) -> crate::native_search::Score {
        let mut state = self.state();
        let mut track = self
            .track
            .as_ref()
            .map(|track| (track, track.start(state.position)));
        let mut pedal_limit = self.engine.clutch_target;
        let mut misses = 0;
        let mut block_index = 0;
        let mut requested_index = None;
        let mut block_end = plan[0].ticks;
        let mut phase = stations.map_or(0., |bounds| bounds[0]);
        let steering_value = |index: usize, phase: f32, value: fn(&Command) -> f32| {
            let current = value(&plan[index]);
            let Some(bounds) = stations.filter(|_| steering_transition > 0.) else { return current; };
            let previous = index.checked_sub(1).map_or(-current, |i| value(&plan[i]));
            let next = plan.get(index + 1).map_or(-current, value);
            crate::fleet::mml_fleet_steering_transition(
                phase, bounds[index], bounds[index + 1], steering_transition, previous, current, next,
            )
        };
        let total = plan.iter().map(|block| block.ticks).sum::<usize>();
        for elapsed in 0..total {
            let feedback = track.as_mut().map(|(track, memory)| {
                memory.line_bias = if stations.is_some() { steering_value(block_index, phase, |c| c.line_bias) } else { 0. };
                track.controls(&state, &self.steering, memory, None, self.secondary_controls)
            });
            if let (Some(boundaries), Some(feedback)) = (stations, feedback.as_ref()) {
                phase = feedback.route_index;
                while block_index + 1 < plan.len()
                    && feedback.route_index >= boundaries[block_index + 1]
                {
                    block_index += 1;
                }
            } else if elapsed >= block_end {
                block_index += 1;
                block_end += plan[block_index].ticks;
            }
            let block = &plan[block_index];
            let mut gear = None;
            if requested_index != Some(block_index)
                && block.gear > 0
                && block.gear as usize != state.selected
            {
                let requested = block.gear as usize;
                let ratio = self.ratios[requested][0];
                let current = self.ratios[state.gear][0];
                if (state.rpm / 60.) as f32 * (ratio / current) > self.engine.redline {
                    return finish.reject();
                }
                gear = Some(requested);
            }
            requested_index = Some(block_index);
            let target = self.clutch_limit(block.clutch);
            let slew = DT * self.engine.clutch_release;
            pedal_limit = if self.secondary_controls {
                target
            } else {
                pedal_limit + (target - pedal_limit).clamp(-slew, slew)
            };
            let steer = feedback.map_or(block.steer, |feedback| {
                let trim = if stations.is_some() { steering_value(block_index, phase, |c| c.steer) } else { 0. };
                (feedback.steer + trim).clamp(-1., 1.)
            });
            let steer = if self.secondary_controls && track.is_some() {
                crate::fleet::analog_steer(steer, self.steering.linearity)
            } else {
                steer
            };
            self.step(&mut state, steer, gear, Some((block, pedal_limit)));
            misses += state
                .contacts
                .load
                .iter()
                .filter(|&&load| load <= 0.0)
                .count();
            let [x, _, z] = state.position;
            let position = [x.into(), z.into()];
            let index = track.as_ref().map(|(track, memory)| {
                crate::fleet::fractional_index(&track.road, memory.index, [x, z])
            });
            let done = finish.advance(elapsed + 1, position, misses > 8, index);
            let [fx, _, fz] = state.axes[2];
            let [vx, _, vz] = state.velocity;
            finish.vehicle(position, [fx, fz], [vx, vz]);
            if done {
                return finish.result;
            }
        }
        finish.result
    }

    pub(crate) fn action_origin(&self) -> [f64; 2] {
        let [x, _, z] = self.initial.position;
        [x.into(), z.into()]
    }

    pub(crate) fn max_action_gear(&self) -> usize {
        self.ratios.len() - 1
    }

    pub(crate) fn has_brakes(&self) -> bool {
        self.brakes.is_some()
    }

    pub(crate) fn valid_stations(&self, stations: &[f32], blocks: usize) -> bool {
        self.track.as_ref().is_some_and(|track| {
            stations.len() == blocks + 1
                && stations
                    .iter()
                    .all(|&s| s.is_finite() && (0. ..=(track.road.len() - 1) as f32).contains(&s))
                && stations.windows(2).all(|pair| pair[0] < pair[1])
        })
    }
}

#[derive(Clone, Serialize)]
pub struct Shift {
    pub tick: usize,
    rpm: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    gear: Option<usize>,
}

#[derive(Clone, Serialize)]
pub struct Report {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub rejected: Option<&'static str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub time_s: Option<f64>,
    pub requests: Vec<Shift>,
    pub engagements: Vec<Shift>,
}

#[derive(Clone)]
pub struct Trial {
    state: State,
    tick: usize,
    misses: usize,
    previous: Option<f32>,
    pub report: Report,
}

impl Trial {
    pub fn new(scene: &Scene) -> Self {
        Self {
            state: scene.state(),
            tick: 0,
            misses: 0,
            previous: None,
            report: Report {
                rejected: None,
                time_s: None,
                requests: vec![],
                engagements: vec![],
            },
        }
    }

    pub fn step(&mut self, scene: &Scene, shifts: &[usize]) -> bool {
        self.step_commands(scene, &scene.controls, shifts)
    }

    pub fn step_commands(&mut self, scene: &Scene, controls: &[f64], shifts: &[usize]) -> bool {
        let i = self.tick;
        if self.report.rejected.is_some() || i >= controls.len() {
            return false;
        }
        let earlier = self.state.gear;
        let shift = shifts.contains(&i);
        if shift {
            if earlier != self.state.selected || earlier + 1 >= scene.ratios.len() {
                self.report.rejected = Some("shift unavailable");
                self.report.time_s = None;
                return false;
            }
            self.report.requests.push(Shift {
                tick: i,
                rpm: self.state.rpm,
                gear: None,
            });
        }
        scene.step(
            &mut self.state,
            controls[i] as f32,
            shift.then_some(earlier + 1),
            None,
        );
        self.tick += 1;
        if self.state.gear != earlier {
            self.report.engagements.push(Shift {
                tick: i,
                rpm: self.state.rpm,
                gear: Some(self.state.gear),
            });
        }
        self.misses += self
            .state
            .contacts
            .load
            .iter()
            .filter(|&&load| load <= 0.0)
            .count();
        if self.misses > 8 {
            self.report.rejected = Some("modeled road contact");
            self.report.time_s = None;
        } else if self.report.time_s.is_none() {
            let [x, _, z] = self.state.position;
            let dx = f64::from(x) - scene.finish_point[0];
            let dz = f64::from(z) - scene.finish_point[1];
            if self.previous.is_some() || dx * dx + dz * dz <= 64.0 {
                let here = scene.station(self.state.position);
                if let Some(before) = self.previous {
                    if before < scene.finish && here >= scene.finish {
                        let fraction = (scene.finish - before) / (here - before);
                        self.report.time_s =
                            Some(f64::from(((i as f32 + fraction) * 16.0) / 1000.0));
                    }
                }
                self.previous = Some(here);
            }
        }
        true
    }

    pub fn complete(&mut self, scene: &Scene, shifts: &[usize]) {
        while self.step(scene, shifts) {}
    }

    pub fn checkpoints(scene: &Scene, shifts: &[usize], limit: usize) -> Vec<Self> {
        Self::command_checkpoints(scene, &scene.controls, shifts, limit)
    }

    pub fn command_checkpoints(
        scene: &Scene,
        controls: &[f64],
        shifts: &[usize],
        limit: usize,
    ) -> Vec<Self> {
        let mut trial = Self::new(scene);
        let mut states = vec![trial.clone()];
        while trial.tick < limit
            && trial.step_commands(scene, controls, shifts)
            && trial.report.rejected.is_none()
        {
            if trial.tick % 16 == 0 {
                states.push(trial.clone());
            }
        }
        states
    }

    pub fn write_tick(&self, out: &mut impl Write) -> io::Result<()> {
        let s = &self.state;
        for vector in [
            s.position, s.centre, s.axes[0], s.axes[1], s.axes[2], s.velocity, s.angular,
        ] {
            for value in vector {
                out.write_all(&value.to_le_bytes())?;
            }
        }
        for value in [s.steer, s.speed, s.clutch, s.latch] {
            out.write_all(&value.to_le_bytes())?;
        }
        for value in [s.rpm, s.wait, s.lug, s.brake] {
            out.write_all(&value.to_le_bytes())?;
        }
        out.write_all(&[s.gear as u8, s.selected as u8, u8::from(s.launching)])?;
        let c = &s.contacts;
        for block in [c.ground, c.hubs, c.normals, c.rolling, c.velocity, c.travel] {
            for value in block.into_iter().flatten() {
                out.write_all(&value.to_le_bytes())?;
            }
        }
        for block in [
            c.length,
            c.load,
            c.offset,
            s.roughness.flat,
            s.roughness.bump,
            s.roughness.pending,
            s.roughness.travel,
        ] {
            for value in block {
                out.write_all(&value.to_le_bytes())?;
            }
        }
        for value in s.roughness.rng {
            out.write_all(&value.to_le_bytes())?;
        }
        Ok(())
    }
}
