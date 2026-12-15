//! Compare OptiX leaf visits against the exhaustive CUDA broad phase.
use super::{Result, body_bounds};
use crate::body_contact::{BodyNode, BodyRay, BodyResult, Bounds, PackedPrimitive, Sweep};
use crate::body_contact_audit::{Shape, Survey, face, oriented_box};
use crate::pose::{V3, add, scale, sub};
use serde::Deserialize;
use serde_json::{Value, json};
use std::fs::{File, create_dir, read};
use std::io::{BufReader, BufWriter, Write};
use std::path::Path;
use std::process::Command;

#[derive(Deserialize)]
struct Corpus {
    geometry: Option<Survey>,
    #[serde(default)]
    path: Vec<Value>,
    body_scene: Option<Capture>,
    sweeps: Option<Vec<Recorded>>,
}

#[derive(Deserialize)]
struct Capture {
    geometry: Survey,
    sweeps: Vec<Recorded>,
}

#[derive(Deserialize)]
struct Recorded {
    #[serde(flatten)]
    sweep: Sweep,
    native_flags: Option<u32>,
}

pub(crate) fn bounds(shape: &Shape, radius: f32) -> Result<Bounds> {
    let (low, high) = match shape.kind.as_str() {
        "triangle" => {
            let corners = shape.corners.ok_or("triangle needs vertices")?;
            (std::array::from_fn(|i| corners.map(|p| f64::from(p[i])).into_iter().fold(f64::INFINITY, f64::min)),
             std::array::from_fn(|i| corners.map(|p| f64::from(p[i])).into_iter().fold(f64::NEG_INFINITY, f64::max)))
        }
        "box" | "sphere" | "pole" => {
            let center = shape.center.ok_or("shape needs a centre")?.map(f64::from);
            let extent = if shape.kind == "box" {
                let half = shape.half.ok_or("box needs extents")?.map(f64::from);
                let axes = shape.axes.ok_or("box needs axes")?;
                std::array::from_fn(|i| (0..3).map(|j| half[j] * f64::from(axes[j][i]).abs()).sum())
            } else {
                let r = f64::from(shape.radius.ok_or("shape needs a radius")?);
                [r, if shape.kind == "pole" { 1e9 } else { r }, r]
            };
            if extent.into_iter().any(|e| !e.is_finite() || e < 0.) { return Err("invalid shape extent".into()); }
            (std::array::from_fn(|i| center[i] - extent[i]), std::array::from_fn(|i| center[i] + extent[i]))
        }
        other => return Err(format!("unknown collision geometry {other}").into()),
    };
    let r = f64::from(radius);
    let low = low.map(|x| ((x - r) as f32).next_down());
    let high = high.map(|x| ((x + r) as f32).next_up());
    if low.into_iter().zip(high).any(|(a, b)| !a.is_finite() || !b.is_finite() || a >= b) {
        return Err("invalid expanded collision bounds".into());
    }
    Ok(Bounds { low, high })
}

fn route_queries(path: &[V3]) -> Vec<Recorded> {
    let mut rays = Vec::new();
    let mut to_next = 0.;
    for pair in path.windows(2) {
        let [dx, dy, dz] = sub(pair[1], pair[0]);
        let length = dx.hypot(dz);
        if length == 0. { continue; }
        let forward = [dx / length, dy / length, dz / length];
        let normal = [forward[2], 0., -forward[0]];
        while to_next < length {
            let point = add(pair[0], scale(forward, to_next));
            for offset in [-6., -3., 0., 3., 6.] {
                for (height, radius) in [(0.55, 0.48), (1.0, 0.72)] {
                    let center = add(add(point, scale(normal, offset)), [0., height, 0.]);
                    let delta = add(scale(forward, 0.8), scale(normal, offset * 0.035));
                    rays.push(Recorded { sweep: Sweep { center, delta, radius }, native_flags: None });
                }
            }
            to_next += 4.;
        }
        to_next -= length;
    }
    rays
}

fn write_rows(path: &Path, rows: impl Iterator<Item = [f32; 6]>) -> Result<()> {
    let mut output = BufWriter::new(File::create_new(path)?);
    for row in rows {
        for value in row { output.write_all(&value.to_le_bytes())?; }
    }
    output.flush()?;
    Ok(())
}

fn read_corpus(input: &str) -> Result<(Survey, Vec<Recorded>, bool)> {
    let corpus: Corpus = serde_json::from_reader(BufReader::new(File::open(input)?))?;
    let captured = corpus.body_scene.is_some();
    let (geometry, samples) = if let Some(capture) = corpus.body_scene {
        (capture.geometry, capture.sweeps)
    } else {
        let geometry = corpus.geometry.ok_or("missing collision geometry")?;
        let samples = if let Some(sweeps) = corpus.sweeps { sweeps } else {
            let path = corpus.path.into_iter().map(serde_json::from_value).collect::<serde_json::Result<Vec<V3>>>()?;
            route_queries(&path)
        };
        (geometry, samples)
    };
    if geometry.count != geometry.shapes.len() || geometry.count == 0 || samples.is_empty()
        || samples.iter().any(|r| r.sweep.radius <= 0. || !r.sweep.radius.is_finite()
            || r.sweep.center.into_iter().chain(r.sweep.delta).any(|p| !p.is_finite()))
    {
        return Err("expected a complete nonempty survey and finite sweeps".into());
    }
    Ok((geometry, samples, captured))
}

pub fn run(input: &str, image: &str, optix: &str, ptx: &str, output: &str) -> Result<()> {
    let (geometry, samples, _) = read_corpus(input)?;
    let radius = samples.iter().map(|r| r.sweep.radius).fold(0., f32::max);
    let mut shapes = geometry.shapes.iter().map(|shape| bounds(shape, radius)).collect::<Result<Vec<_>>>()?;
    let mut rays: Vec<_> = samples.iter().map(|sample| BodyRay { center: sample.sweep.center, delta: sample.sweep.delta }).collect();

    // This extra bound is distant from the surveyed routes. Its binary-exact faces
    // let the benchmark test zero movement and closed ray intervals on every run.
    let control = shapes.len();
    shapes.push(Bounds { low: [8192.; 3], high: [8194.; 3] });
    let controls = [
        ("point_inside", [8193.; 3], [0.; 3], true),
        ("point_face", [8192., 8193., 8193.], [0.; 3], true),
        ("point_outside", [8191.5, 8193., 8193.], [0.; 3], false),
        ("contained_motion", [8193.; 3], [0.25, 0.25, 0.], true),
        ("leaving_at_start", [8192., 8193., 8193.], [-1., 0., 0.], true),
        ("ending_on_face", [8191., 8193., 8193.], [1., 0., 0.], true),
        ("ending_on_corner", [8191.; 3], [1.; 3], true),
        ("parallel_to_face", [8191., 8192., 8193.], [4., 0., 0.], true),
        ("passing_outside", [8191., 8191.5, 8193.], [4., 0., 0.], false),
    ];
    rays.extend(controls.iter().map(|&(_, center, delta, _)| BodyRay { center, delta }));
    let words = shapes.len().div_ceil(32);
    let word_count = words.checked_mul(rays.len()).filter(|&n| n <= 32_000_000).ok_or("candidate output is too large")?;
    let folder = Path::new(output);
    create_dir(folder)?;
    let geometry_file = folder.join("bounds.bin");
    let rays_file = folder.join("rays.bin");
    let results_file = folder.join("optix.bin");
    write_rows(&geometry_file, shapes.iter().map(|b| [b.low[0], b.low[1], b.low[2], b.high[0], b.high[1], b.high[2]]))?;
    write_rows(&rays_file, rays.iter().map(|r| [r.center[0], r.center[1], r.center[2], r.delta[0], r.delta[1], r.delta[2]]))?;
    let rt = Command::new(optix).arg(ptx).arg(&geometry_file).arg(&rays_file).arg(&results_file).output()?;
    if !rt.status.success() { return Err(format!("OptiX body bounds failed: {}", String::from_utf8_lossy(&rt.stderr)).into()); }
    let timing: Value = serde_json::from_slice(&rt.stdout)?;
    let raw = read(results_file)?;
    if raw.len() != word_count * 4 { return Err("wrong OptiX candidate size".into()); }
    let rt: Vec<u32> = raw.chunks_exact(4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).collect();
    let mut cuda = vec![0_u32; word_count];
    let cuda_ms = body_bounds(&read(image)?, &rays, &shapes, &mut cuda)?;
    let bit = |bits: &[u32], ray: usize, shape: usize| bits[ray * words + shape / 32] & (1 << (shape % 32)) != 0;
    let checks: Vec<_> = controls.iter().enumerate().map(|(i, &(label, _, _, expected))| {
        let index = samples.len() + i;
        json!({"label":label,"expected":expected,"cpu":shapes[control].intersects(rays[index]),
               "cuda":bit(&cuda,index,control),"optix":bit(&rt,index,control)})
    }).collect();
    let missing: u64 = cuda.iter().zip(&rt).map(|(&want, &got)| (want & !got).count_ones() as u64).sum();
    let missing_examples: Vec<_> = cuda.iter().zip(&rt).enumerate().filter_map(|(i, (&want, &got))| {
        let mask = want & !got;
        (mask != 0).then(|| [i / words, (i % words) * 32 + mask.trailing_zeros() as usize])
    }).take(12).collect();
    let flag_ids: Vec<_> = geometry.shapes.iter().map(|shape| shape.flags.strip_prefix("0x")
        .and_then(|hex| u32::from_str_radix(hex, 16).ok())).collect();
    let positives = samples.iter().enumerate().filter(|(_, s)| s.native_flags.is_some());
    let native_hits = positives.clone().count();
    let native_lost = positives.filter(|(i, sample)| {
        !flag_ids.iter().enumerate().any(|(id, flags)| *flags == sample.native_flags && bit(&rt, *i, id))
    }).count();
    let count = |words: &[u32]| words.iter().map(|w| w.count_ones() as u64).sum::<u64>();
    let report = json!({"survey_shapes":geometry.count,"test_sweeps":samples.len(),"expanded_radius_m":radius,
        "resident_optix":timing,"resident_cuda_ms":cuda_ms,"cuda_bound_hits":count(&cuda),
        "optix_candidates":count(&rt),"missing_cuda_bounds":missing,"missing_examples":missing_examples,
        "optix_only_bounds":rt.iter().zip(&cuda).map(|(&actual,&want)| (actual & !want).count_ones() as u64).sum::<u64>(),
        "native_hits":native_hits,"native_hits_without_matching_candidate":native_lost,"boundary_checks":checks});
    let mut receipt = BufWriter::new(File::create_new(folder.join("receipt.json"))?);
    serde_json::to_writer_pretty(&mut receipt, &report)?;
    receipt.flush()?;
    println!("{}", serde_json::to_string(&report)?);
    if missing != 0 || native_lost != 0 || checks.iter().any(|test| ["cpu", "cuda", "optix"].iter()
        .any(|&engine| test["expected"] != test[engine])) {
        return Err("OptiX body broad phase did not retain the required candidates".into());
    }
    Ok(())
}

fn build_index(bounds: &[Bounds], ids: &mut [usize], nodes: &mut Vec<BodyNode>) {
    let node = nodes.len();
    let union = ids.iter().map(|&id| bounds[id]).reduce(|a, b| Bounds {
        low: std::array::from_fn(|i| a.low[i].min(b.low[i])),
        high: std::array::from_fn(|i| a.high[i].max(b.high[i])),
    }).unwrap();
    nodes.push(BodyNode { bounds: union, skip: (node + 1) as u32,
        primitive: if ids.len() == 1 { ids[0] as u32 } else { u32::MAX } });
    if ids.len() > 1 {
        // Split by centroid spread so a long or unbounded shape cannot set the split axis.
        let centroid = |id: usize, axis: usize| f64::from(bounds[id].low[axis]) + f64::from(bounds[id].high[axis]);
        let spread = |axis| {
            let (low, high) = ids.iter().map(|&id| centroid(id, axis)).fold((f64::INFINITY, f64::NEG_INFINITY),
                |(low, high), x| (low.min(x), high.max(x)));
            high - low
        };
        let axis = (0..3).map(|axis| (axis, spread(axis))).max_by(|a, b| a.1.total_cmp(&b.1)).unwrap().0;
        let mid = ids.len() / 2;
        ids.select_nth_unstable_by(mid, |&a, &b| centroid(a, axis).total_cmp(&centroid(b, axis)).then(a.cmp(&b)));
        let (left, right) = ids.split_at_mut(mid);
        build_index(bounds, left, nodes);
        build_index(bounds, right, nodes);
        nodes[node].skip = nodes.len() as u32;
    }
}

fn flat_bounds(bounds: Bounds) -> [f32; 6] {
    let [a, b, c] = bounds.low;
    let [d, e, f] = bounds.high;
    [a, b, c, d, e, f]
}

pub(crate) fn pack(shape: &Shape) -> Result<PackedPrimitive> {
    let (kind, data) = match shape.kind.as_str() {
        "triangle" => {
            let body = face(shape)?;
            let [a, b, c] = body.corners;
            (1, [a, b, c, body.normal, [0.; 3]])
        }
        "box" if shape.exact_native => {
            let body = oriented_box(shape)?;
            let [a, b, c] = body.axes;
            (2, [body.center, body.half, a, b, c])
        }
        _ => (0, [[0.; 3]; 5]),
    };
    Ok(PackedPrimitive { kind, data })
}

fn write_words<const N: usize>(path: &Path, rows: impl Iterator<Item = [u32; N]>) -> Result<()> {
    let mut output = BufWriter::new(File::create_new(path)?);
    for row in rows {
        for value in row { output.write_all(&value.to_le_bytes())?; }
    }
    output.flush()?;
    Ok(())
}

pub fn contact_pipeline(input: &str, image: &str, optix: &str, ptx: &str, output: &str, shuffle: Option<u32>) -> Result<()> {
    let (geometry, mut samples, captured) = read_corpus(input)?;
    if geometry.count > 1_000_000 || samples.len() > 1_000_000 {
        return Err("body pipeline audit input exceeds the benchmark format".into());
    }
    if let Some(mut random) = shuffle {
        for i in (1..samples.len()).rev() {
            random = random.wrapping_mul(1664525).wrapping_add(1013904223);
            let j = ((u64::from(random) * (i as u64 + 1)) >> 32) as usize;
            samples.swap(i, j);
        }
    }
    // Measure clearance within the query horizon. It is not a racing safety margin.
    const HORIZON: f32 = 0.02;
    let radius = (samples.iter().map(|r| r.sweep.radius).fold(0., f32::max) + HORIZON).next_up();
    let boxes = geometry.shapes.iter().map(|s| bounds(s, radius)).collect::<Result<Vec<_>>>()?;
    let packed = geometry.shapes.iter().map(pack).collect::<Result<Vec<_>>>()?;
    let mut nodes = Vec::with_capacity(2 * boxes.len() - 1);
    let started = std::time::Instant::now();
    build_index(&boxes, &mut (0..boxes.len()).collect::<Vec<_>>(), &mut nodes);
    let index_build_ms = started.elapsed().as_secs_f64() * 1000.;
    let directory = Path::new(output);
    create_dir(directory)?;
    let bounds_file = directory.join("bounds.bin");
    let rays_file = directory.join("rays.bin");
    let benchmark_file = directory.join("timings.json");
    write_rows(&bounds_file, boxes.into_iter().map(flat_bounds))?;
    let ray_values = |s: &Recorded| {
        let [a, b, c] = s.sweep.center;
        let [d, e, f] = s.sweep.delta;
        [a, b, c, d, e, f]
    };
    write_rows(&rays_file, samples.iter().map(ray_values))?;
    write_words(&directory.join("sweeps.bin"), samples.iter().map(|sample| {
        let [a, b, c, d, e, f] = ray_values(sample);
        [a, b, c, d, e, f, sample.sweep.radius].map(f32::to_bits)
    }))?;
    write_words(&directory.join("primitives.bin"), packed.iter().map(|shape| {
        std::array::from_fn::<_, 16, _>(|i| {
            if i == 0 { shape.kind } else { shape.data[(i - 1) / 3][(i - 1) % 3].to_bits() }
        })
    }))?;
    write_words(&directory.join("nodes.bin"), nodes.iter().map(|node| {
        let [a, b, c, d, e, f] = flat_bounds(node.bounds).map(f32::to_bits);
        [a, b, c, d, e, f, node.skip, node.primitive]
    }))?;
    let rt = Command::new(optix).arg(ptx).arg(bounds_file).arg(rays_file).arg(&benchmark_file)
        .arg(image).arg(directory).arg(HORIZON.to_string()).output()?;
    if !rt.status.success() { return Err(format!("GPU contact pipeline failed: {}", String::from_utf8_lossy(&rt.stderr)).into()); }
    let raw = read(directory.join("contacts.bin"))?;
    let result_size = size_of::<BodyResult>();
    if raw.len() != samples.len() * result_size { return Err("wrong contact result length".into()); }
    let (mut contacts, mut unknown_geometry, mut native_hits, mut native_differences) = (0, 0, 0, 0);
    let mut max_cpu_fraction_error = 0_f32;
    for (sample, bytes) in samples.iter().zip(raw.chunks_exact(result_size)) {
        let word = |i: usize| u32::from_le_bytes(bytes[i * 4..i * 4 + 4].try_into().unwrap());
        let result = BodyResult { fraction: f32::from_bits(word(0)), clearance: f32::from_bits(word(1)),
            primitive: word(2), unknown: word(3) };
        let hit = result.primitive != u32::MAX;
        if result.unknown > 1 || !result.clearance.is_finite() || result.clearance > HORIZON
            || hit && !(0. ..=1.).contains(&result.fraction) || !hit && result.fraction != f32::INFINITY
        {
            return Err("invalid GPU contact result".into());
        }
        if hit {
            let shape = packed.get(result.primitive as usize).and_then(|shape| shape.geometry())
                .ok_or("GPU selected an unknown body collider")?;
            let cpu = shape.sweep(sample.sweep);
            max_cpu_fraction_error = max_cpu_fraction_error.max((result.fraction - cpu.fraction).abs());
        }
        contacts += usize::from(hit);
        unknown_geometry += result.unknown as usize;
        native_hits += usize::from(sample.native_flags.is_some());
        native_differences += usize::from(captured && hit != sample.native_flags.is_some());
    }
    let report = json!({"known_contacts":contacts,"queries_with_unknown_geometry":unknown_geometry,"native_hits":native_hits,
        "native_hit_miss_differences":captured.then_some(native_differences),"clearance_horizon_m":HORIZON,
        "max_cpu_contact_fraction_error":max_cpu_fraction_error,"shuffle_seed":shuffle,
        "cuda_index_build_ms":index_build_ms,
        "timings":serde_json::from_reader::<_,Value>(BufReader::new(File::open(benchmark_file)?))?});
    let mut receipt = BufWriter::new(File::create_new(directory.join("receipt.json"))?);
    serde_json::to_writer_pretty(&mut receipt, &report)?;
    receipt.flush()?;
    println!("{}", serde_json::to_string(&report)?);
    if native_differences != 0 || max_cpu_fraction_error > 2e-6 {
        return Err("the body contact output differs from the native labels or CPU fractions".into());
    }
    Ok(())
}
