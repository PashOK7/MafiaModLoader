//! Read-only snapshots of a running cold search. Metres use the game's X/Z plane.
use serde::{Deserialize, Serialize};

pub const VERSION: u32 = 1;
pub type Point = [f32; 2];

#[derive(Debug, Deserialize, Serialize)]
#[serde(tag = "event", rename_all = "snake_case")]
pub enum Event {
    Start { version: u32, route: Route },
    Batch { batch: Batch },
    Finish { batch: Batch, qualified: bool, dropped: usize },
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Route {
    pub name: String,
    pub budget_s: u64,
    pub releases: usize,
    pub timing_gate: Option<usize>,
    pub stations: Vec<[Point; 3]>,
    pub proposal_bounds: Vec<[Point; 2]>,
    pub gates: Vec<[Point; 2]>,
    pub pavement: Vec<Pavement>,
    pub materials: Vec<u8>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Pavement {
    pub corners: [Point; 3],
    pub material: u8,
}

#[derive(Clone, Copy, Debug, Default, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum Phase {
    Seed,
    #[default]
    Linked,
    Feasibility,
    Refine,
}

#[derive(Debug, Default, Deserialize, Serialize)]
pub struct Batch {
    pub elapsed_s: f64,
    pub phase: Phase,
    pub sweep: usize,
    pub target_gates: usize,
    pub windows: Vec<[usize; 2]>,
    pub proposals: usize,
    pub batch_policies: usize,
    pub batch_passed: usize,
    pub batch_off_road: usize,
    pub cuda_batches: usize,
    pub cuda_rollouts: usize,
    pub rust_rollouts: Option<usize>,
    pub rust_pending: Option<usize>,
    pub gpu_kernel_ms: f64,
    pub gpu_transfer_ms: f64,
    pub candidates: Vec<Candidate>,
    pub parent: Option<Trace>,
    pub leader: Option<Leader>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Candidate {
    pub guide: Vec<PathSpan>,
    pub end: Point,
    pub gates: usize,
    pub off_road_tick: Option<u32>,
    pub time_s: Option<f64>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct PathSpan {
    pub points: Vec<Point>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Leader {
    pub guide: Vec<Point>,
    pub times_s: Vec<f64>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Trace {
    pub samples: Vec<Sample>,
    pub target_gates: usize,
    pub off_road_tick: Option<usize>,
}

#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
pub struct Sample {
    pub tick: usize,
    pub center: Point,
    pub wheels: [Point; 4],
    pub speed_kmh: f32,
    pub steer: f32,
    pub throttle: f32,
    pub brake: f32,
    pub gear: usize,
}
