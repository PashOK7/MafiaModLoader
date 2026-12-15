//! Compare continuous body clearance with recorded native queries and predicted poses.
use crate::body_contact::{Contact, Face, OrientedBox, Primitive, Sweep};
use crate::pose::{Axes, V3, add, cross, scale, sub, world};
use serde::{Deserialize, Serialize};
use std::error::Error;
use std::fs::File;
use std::io::BufReader;
use std::time::Instant;

type Result<T> = std::result::Result<T, Box<dyn Error>>;

#[derive(Deserialize)]
struct Receipt {
    body_scene: Capture,
    entry_tick: usize,
    raw: Vec<Vec<u32>>,
}

#[derive(Deserialize)]
struct Capture {
    spheres: Vec<Sphere>,
    sweeps: Vec<Sample>,
    geometry: Survey,
}

#[derive(Deserialize)]
pub(crate) struct Survey {
    pub(crate) count: usize,
    pub(crate) shapes: Vec<Shape>,
}

#[derive(Deserialize)]
pub(crate) struct Shape {
    pub(crate) kind: String,
    pub(crate) corners: Option<[V3; 3]>,
    normal: Option<V3>,
    pub(crate) center: Option<V3>,
    pub(crate) half: Option<V3>,
    pub(crate) axes: Option<Axes>,
    pub(crate) radius: Option<f32>,
    #[serde(default)]
    pub(crate) exact_native: bool,
    pub(crate) flags: String,
}

#[derive(Deserialize)]
struct Sphere {
    local: V3,
    radius: f32,
}

#[derive(Deserialize)]
struct Sample {
    tick: usize,
    sphere: usize,
    #[serde(flatten)]
    sweep: Sweep,
    native_flags: Option<u32>,
}

#[derive(Deserialize)]
struct Pose {
    position: V3,
    axes: Axes,
}

#[derive(Serialize)]
struct Observation {
    tick: usize,
    sphere: usize,
    native_flags: Option<u32>,
    predicted_flags: Option<u32>,
    first_fraction: Option<f32>,
    clearance_m: Option<f32>,
    start_error_m: f32,
    end_error_m: f32,
}

#[derive(Serialize)]
pub struct Audit {
    static_triangles: usize,
    static_boxes: usize,
    other_static_shapes: usize,
    native_sweeps: Batch,
    predicted_sweeps: Option<Batch>,
}

#[derive(Serialize)]
struct Batch {
    pairs: usize,
    cpu_ms: f64,
    cuda_ms_without_transfers: Option<f64>,
    cuda_ms_with_setup_and_transfers: Option<f64>,
    observations: Vec<Observation>,
}

fn norm([x, y, z]: V3) -> f32 { ((x * x + y * y) + z * z).sqrt() }

pub(crate) fn face(shape: &Shape) -> Result<Face> {
    let mut corners = shape.corners.ok_or("triangle has no vertices")?;
    let native_normal = shape.normal.ok_or("triangle has no front normal")?;
    let cross = cross(sub(corners[1], corners[0]), sub(corners[2], corners[0]));
    let length = norm(cross);
    if !length.is_finite() || length == 0. || !norm(native_normal).is_finite() || norm(native_normal) == 0. {
        return Err("triangle has invalid geometry".into());
    }
    let same_direction = cross.into_iter().zip(native_normal).map(|(a, b)| a * b).sum::<f32>() > 0.;
    if !same_direction { corners.swap(1, 2); }
    let normal = scale(cross, if same_direction { 1. / length } else { -1. / length });
    Ok(Face { corners, normal })
}

pub(crate) fn oriented_box(shape: &Shape) -> Result<OrientedBox> {
    let center = shape.center.ok_or("box has no centre")?;
    let half = shape.half.ok_or("box has no extents")?;
    let axes = shape.axes.ok_or("box has no axes")?;
    let dot = |a: V3, b: V3| a.into_iter().zip(b).map(|(x, y)| x * y).sum::<f32>();
    if center.into_iter().any(|v| !v.is_finite()) || half.into_iter().any(|v| !v.is_finite() || v <= 0.)
        || axes.iter().enumerate().any(|(i, &axis)| axes.iter().enumerate().any(|(j, &other)| {
            let error = dot(axis, other) - f32::from(i == j);
            !error.is_finite() || error.abs() > 8. * f32::EPSILON
        }))
    {
        return Err("box has invalid dimensions or non-orthonormal axes".into());
    }
    Ok(OrientedBox { center, half, axes })
}

fn query(
    samples: &[Sample], sweeps: &[Sweep], shapes: &[Primitive], flags: &[u32], image: Option<&[u8]>,
) -> Result<Batch> {
    let started = Instant::now();
    let results: Vec<_> = sweeps.iter().flat_map(|&sweep| shapes.iter().map(move |shape| shape.sweep(sweep))).collect();
    let cpu_ms = started.elapsed().as_secs_f64() * 1000.;
    let (cuda_ms_without_transfers, cuda_ms_with_setup_and_transfers) = if let Some(image) = image {
        let started = Instant::now();
        let mut device = vec![Contact::CLEAR; results.len()];
        let elapsed = cuda(image, sweeps, shapes, &mut device)?;
        let full = started.elapsed().as_secs_f64() * 1000.;
        let matching = |a: f32, b: f32| a == b || (a - b).abs() <= 2e-6;
        if let Some(index) = results.iter().zip(&device).position(|(a, b)| {
            !matching(a.clearance, b.clearance) || !matching(a.fraction, b.fraction)
        }) {
            return Err(format!("body sweep {index} disagrees between CPU and CUDA").into());
        }
        (Some(elapsed), Some(full))
    } else { (None, None) };
    let observations = results.chunks_exact(shapes.len()).zip(samples.iter().zip(sweeps)).map(|(results, (sample, sweep))| {
        let (index, first) = results.iter().enumerate().min_by(|(_, a), (_, b)| a.fraction.total_cmp(&b.fraction)).unwrap();
        let clearance = results.iter().map(|contact| contact.clearance).fold(f32::INFINITY, f32::min);
        let predicted = first.fraction.is_finite();
        Observation { tick: sample.tick, sphere: sample.sphere, native_flags: sample.native_flags,
            predicted_flags: predicted.then_some(flags[index]), first_fraction: predicted.then_some(first.fraction),
            clearance_m: clearance.is_finite().then_some(clearance),
            start_error_m: norm(sub(sweep.center, sample.sweep.center)),
            end_error_m: norm(sub(add(sweep.center, sweep.delta), add(sample.sweep.center, sample.sweep.delta))) }
    }).collect();
    Ok(Batch { pairs: results.len(), cpu_ms, cuda_ms_without_transfers, cuda_ms_with_setup_and_transfers, observations })
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
fn cuda(image: &[u8], sweeps: &[Sweep], shapes: &[Primitive], output: &mut [Contact]) -> Result<f64> {
    Ok(crate::cuda_road::body_sweeps(image, sweeps, shapes, output)?)
}

#[cfg(not(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64")))]
fn cuda(_: &[u8], _: &[Sweep], _: &[Primitive], _: &mut [Contact]) -> Result<f64> {
    Err("CUDA body sweeps require the Windows x64 cuda-resident-bench feature".into())
}

fn predicted_sweep(receipt: &Receipt, sample: &Sample, poses: &[Pose]) -> Result<Sweep> {
    let sphere = receipt.body_scene.spheres.get(sample.sphere).ok_or("missing local sphere")?;
    let before = sample.tick.checked_sub(1).ok_or("body sweep must follow a release pose")?;
    let after = before.checked_sub(receipt.entry_tick).ok_or("body sweep precedes the forecast")?;
    let raw = receipt.raw.get(before).filter(|row| row.len() == 171).ok_or("missing native release pose")?;
    let at = |i: usize| [0, 1, 2].map(|j| f32::from_bits(raw[i + j]));
    let forecast = poses.get(after).ok_or("missing predicted pose")?;
    let center = world(sphere.local, [at(15), at(18), at(12)], at(0));
    let end = world(sphere.local, forecast.axes, forecast.position);
    Ok(Sweep { center, delta: sub(end, center), radius: sphere.radius })
}

pub fn run(receipt: &str, cuda_image: Option<&str>, poses: Option<&str>) -> Result<Audit> {
    let receipt: Receipt = serde_json::from_reader(BufReader::new(File::open(receipt)?))?;
    let image = cuda_image.filter(|path| *path != "-").map(std::fs::read).transpose()?;
    let scene = &receipt.body_scene;
    if scene.geometry.count != scene.geometry.shapes.len() || scene.sweeps.is_empty() {
        return Err("body audit requires complete scenery and measured sweeps".into());
    }
    let mut shapes = Vec::new();
    let mut flags = Vec::new();
    let mut static_triangles = 0;
    let mut static_boxes = 0;
    for shape in &scene.geometry.shapes {
        let geometry = match shape.kind.as_str() {
            "triangle" => { static_triangles += 1; Primitive::Triangle(face(shape)?) }
            "box" if shape.exact_native => { static_boxes += 1; Primitive::Box(oriented_box(shape)?) }
            _ => continue,
        };
        shapes.push(geometry);
        flags.push(u32::from_str_radix(shape.flags.strip_prefix("0x").ok_or("invalid shape flags")?, 16)?);
    }
    if shapes.is_empty() { return Err("body audit requires surveyed triangles or native boxes".into()); }
    let sweeps: Vec<_> = scene.sweeps.iter().map(|sample| sample.sweep).collect();
    let native_sweeps = query(&scene.sweeps, &sweeps, &shapes, &flags, image.as_deref())?;
    let predicted_sweeps = if let Some(path) = poses {
        let poses: Vec<Pose> = serde_json::from_reader(BufReader::new(File::open(path)?))?;
        let sweeps = scene.sweeps.iter().map(|sample| predicted_sweep(&receipt, sample, &poses)).collect::<Result<Vec<_>>>()?;
        Some(query(&scene.sweeps, &sweeps, &shapes, &flags, image.as_deref())?)
    } else { None };
    Ok(Audit { static_triangles, static_boxes, other_static_shapes: scene.geometry.count - shapes.len(), native_sweeps, predicted_sweeps })
}
