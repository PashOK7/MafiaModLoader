use mml_race_kernels::rollout::{ColdEntrant, ColdRoute, ColdRouteReport, Report, Scene, Trial};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::env;
use std::error::Error;
use std::fs::{self, File};
use std::io::{BufReader, BufWriter, Write};
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Instant;

mod fair_play;

type Result<T> = std::result::Result<T, Box<dyn Error>>;

fn scene(path: &str) -> Result<Scene> {
    let scene: Scene = serde_json::from_reader(BufReader::new(File::open(path)?))?;
    scene.validate()?;
    Ok(scene)
}

#[derive(Deserialize)]
struct ColdField {
    route: ColdRoute,
    temperatures: Vec<f32>,
    seed: u64,
    proposals: usize,
    workers: Option<usize>,
}

#[derive(Serialize)]
struct ColdFieldReport {
    workers: usize,
    cold_seconds: f64,
    elapsed_s: f64,
    baseline: ColdRouteReport,
    entrants: Vec<ColdEntrant>,
}

fn cold_field(path: &str, field: ColdField) -> Result<ColdFieldReport> {
    let started = Instant::now();
    let ColdField { route, temperatures, seed, proposals, workers } = field;
    if !(2..=16).contains(&temperatures.len()) || temperatures[0] != 0.
        || temperatures.windows(2).any(|pair| pair[0] >= pair[1])
        || temperatures.iter().any(|value| !(0. ..=1.).contains(value))
        || !(1..=8192).contains(&proposals) || workers == Some(0)
    {
        return Err("cold field needs 2 to 16 increasing temperatures from zero to one and 1 to 8192 proposals".into());
    }
    let available = std::thread::available_parallelism().map_or(1, usize::from);
    let workers = workers.unwrap_or(available).min(available).min(temperatures.len() - 1);
    let mut model = scene(path)?;
    let baseline = model.cold_route(route.clone())?;
    let control = model.cold_entrant(&route, &baseline, 0., seed, proposals)?;
    let cold_seconds = started.elapsed().as_secs_f64();
    eprintln!("cold baseline ready in {cold_seconds:.2}s, exploring with {workers} workers");
    let next = AtomicUsize::new(1);
    let results = std::thread::scope(|scope| {
        let jobs: Vec<_> = (0..workers).map(|_| {
            let request = route.clone();
            let (temperatures, baseline, next) = (&temperatures, &baseline, &next);
            scope.spawn(move || -> std::result::Result<Vec<(usize, ColdEntrant)>, String> {
                let mut model = scene(path).map_err(|error| error.to_string())?;
                let mut done = Vec::new();
                loop {
                    let lane = next.fetch_add(1, Ordering::Relaxed);
                    let Some(&temperature) = temperatures.get(lane) else { break; };
                    let lane_seed = seed.wrapping_add(lane as u64);
                    done.push((lane, model.cold_entrant(&request, baseline, temperature, lane_seed, proposals)?));
                }
                Ok(done)
            })
        }).collect();
        let mut ordered = vec![(0, control)];
        for job in jobs {
            ordered.extend(job.join().expect("cold-field worker")?);
        }
        ordered.sort_by_key(|(lane, _)| *lane);
        Ok::<_, String>(ordered.into_iter().map(|(_, entrant)| entrant).collect::<Vec<_>>())
    })?;
    Ok(ColdFieldReport { workers, cold_seconds, elapsed_s: started.elapsed().as_secs_f64(),
                         baseline, entrants: results })
}

fn json_file(path: &Path, value: impl Serialize) -> Result<()> {
    let mut file = BufWriter::new(File::create_new(path)?);
    serde_json::to_writer_pretty(&mut file, &value)?;
    file.flush()?;
    Ok(())
}

fn report_json(report: &Report) -> serde_json::Value {
    let mut result = serde_json::to_value(report).expect("report fields are serializable");
    if report.rejected.is_none() && report.time_s.is_none() {
        result["time_s"] = serde_json::Value::Null;
    }
    result
}

fn run(scene: &Scene, trace: Option<&str>) -> Result<()> {
    let mut trial = Trial::new(scene);
    if let Some(path) = trace {
        let mut out = BufWriter::new(File::create_new(path)?);
        while trial.step(scene, &scene.shifts) {
            trial.write_tick(&mut out)?;
        }
        out.flush()?;
    } else {
        trial.complete(scene, &scene.shifts);
    }
    println!("{}", report_json(&trial.report));
    Ok(())
}

#[derive(Clone)]
struct Candidate {
    shifts: Vec<usize>,
    reports: [Report; 2],
}

impl Candidate {
    fn score(&self) -> f64 {
        self.reports
            .iter()
            .map(|report| {
                if let Some(time) = report.time_s {
                    if report.rejected.is_none()
                        && report.engagements.len() == self.shifts.len()
                        && report
                            .engagements
                            .last()
                            .is_some_and(|shift| (shift.tick * 16) as f64 / 1000.0 < time)
                    {
                        return time;
                    }
                }
                f64::INFINITY
            })
            .fold(0.0, f64::max)
    }

    fn json(&self) -> serde_json::Value {
        json!({"shifts": self.shifts, "virtual": self.reports.iter().map(report_json).collect::<Vec<_>>()})
    }
}

fn sample(
    scenes: [&Scene; 2],
    bank: &[Vec<Trial>; 2],
    candidates: Vec<Vec<usize>>,
    workers: usize,
) -> Vec<Candidate> {
    let chunk = candidates.len().div_ceil(workers).max(1);
    std::thread::scope(|scope| {
        let jobs: Vec<_> = candidates
            .chunks(chunk)
            .map(|batch| {
                scope.spawn(move || {
                    batch
                        .iter()
                        .map(|shifts| {
                            let tick = shifts[shifts.len() - 1];
                            Candidate {
                                shifts: shifts.clone(),
                                reports: std::array::from_fn(|seed| {
                                    let mut trial =
                                        bank[seed][(tick / 16).min(bank[seed].len() - 1)].clone();
                                    trial.complete(scenes[seed], shifts);
                                    trial.report
                                }),
                            }
                        })
                        .collect::<Vec<_>>()
                })
            })
            .collect();
        jobs.into_iter()
            .flat_map(|job| job.join().expect("rollout worker"))
            .collect()
    })
}

fn commands(scene: &Scene, shifts: &[usize]) -> Vec<serde_json::Value> {
    let mut segments: Vec<serde_json::Value> = Vec::new();
    for (tick, &value) in scene.controls.iter().enumerate() {
        let shift = shifts.contains(&tick);
        if tick > 0 && !shift && value == scene.controls[tick - 1] {
            let count = &mut segments.last_mut().unwrap()["ticks"];
            *count = json!(count.as_u64().unwrap() + 1);
        } else {
            let mut segment = json!({"ticks": 1, "ms": 16, "held": {
                "Accelerate": 1.0, "Steer Left": (-value).max(0.0), "Steer Right": value.max(0.0)
            }});
            if shift {
                segment["pressed"] = json!({"Gear Up": 1});
            }
            segments.push(segment);
        }
    }
    segments
}

fn sweep(scenes: [&Scene; 2], output: &Path, workers: usize) -> Result<()> {
    let [first] = scenes[0].shifts.as_slice() else {
        return Err("expected one reference upshift".into());
    };
    let first = *first;
    let span = scenes[0].controls.len();
    if workers == 0
        || first < 31
        || first + 77 >= span
        || scenes[1].shifts != scenes[0].shifts
        || scenes[1].controls != scenes[0].controls
        || scenes[1].build() != scenes[0].build()
    {
        return Err("incompatible sweep inputs or worker count".into());
    }
    fs::create_dir(output)?;
    let third_bank = scenes.map(|s| Trial::checkpoints(s, &[first], span - 15));
    let coarse = sample(
        scenes,
        &third_bank,
        (first + 60..span - 17)
            .step_by(12)
            .map(|t| vec![first, t])
            .collect(),
        workers,
    );
    let third_center = coarse
        .iter()
        .filter(|row| row.score().is_finite())
        .min_by(|a, b| a.score().total_cmp(&b.score()))
        .or_else(|| {
            coarse
                .iter()
                .rev()
                .find(|row| row.reports.iter().all(|value| value.engagements.len() == 2))
        })
        .ok_or("no third-gear window")?
        .shifts[1];
    let first_bank = scenes.map(|s| Trial::checkpoints(s, &[], first + 31));
    let one = sample(
        scenes,
        &first_bank,
        (first - 31..first + 32).map(|t| vec![t]).collect(),
        workers,
    );
    let two = sample(
        scenes,
        &third_bank,
        (third_center.saturating_sub(31)..(third_center + 32).min(span - 15))
            .map(|t| vec![first, t])
            .collect(),
        workers,
    );
    for (label, group) in [("1-2", &one), ("2-3", &two)] {
        let mut legal: Vec<_> = group.iter().filter(|row| row.score().is_finite()).collect();
        let mut selected = std::collections::BTreeSet::new();
        if label == "1-2" {
            selected.extend(legal.iter().map(|row| row.shifts.clone()));
            selected.insert(vec![first]);
        } else if !legal.is_empty() {
            let best = legal
                .iter()
                .min_by(|a, b| a.score().total_cmp(&b.score()))
                .unwrap()
                .shifts[1];
            selected.extend(
                legal
                    .iter()
                    .filter(|row| row.shifts[1].abs_diff(best) <= 11)
                    .map(|row| row.shifts.clone()),
            );
            let samples = legal.len().min(7);
            for i in 0..samples {
                let index = i * (legal.len() - 1) / (samples - 1).max(1);
                selected.insert(legal[index].shifts.clone());
            }
            legal.sort_by(|a, b| a.score().total_cmp(&b.score()));
            selected.extend(legal.iter().take(7).map(|row| row.shifts.clone()));
        }
        for shifts in selected {
            let dir = output.join(label).join(shifts.last().unwrap().to_string());
            fs::create_dir_all(&dir)?;
            json_file(
                &dir.join(format!("{}-Bolt-Thrower.json", scenes[0].build())),
                json!({"transmission": "manual",
                "segments": commands(scenes[0], &shifts), "shift_ticks": shifts}),
            )?;
        }
    }
    json_file(
        &output.join("model.json"),
        json!({
            "reference": scenes[0].reference, "seeds": scenes.map(|s| s.seed), "center": [first, third_center],
            "coarse_third": coarse.iter().map(Candidate::json).collect::<Vec<_>>(),
            "groups": {"1-2": one.iter().map(Candidate::json).collect::<Vec<_>>(),
                       "2-3": two.iter().map(Candidate::json).collect::<Vec<_>>()},
        }),
    )
}

#[derive(Deserialize)]
struct Schedule {
    controls: Vec<f64>,
    shifts: Vec<usize>,
}

fn batch(scene: &Scene, workers: usize) -> Result<()> {
    let candidates: Vec<Schedule> = serde_json::from_reader(std::io::stdin().lock())?;
    let Some(reference) = candidates.first() else {
        return Err("empty batch".into());
    };
    if workers == 0
        || candidates.iter().any(|c| {
            c.controls.len() != scene.controls.len()
                || c.shifts.iter().any(|&tick| tick >= c.controls.len())
                || c.shifts.windows(2).any(|w| w[0] >= w[1])
                || !c.controls.iter().all(|v| (-1.0..=1.0).contains(v))
        })
    {
        return Err("invalid batch schedules or worker count".into());
    }
    let bank = Trial::command_checkpoints(
        scene,
        &reference.controls,
        &reference.shifts,
        reference.controls.len(),
    );
    let chunk = candidates.len().div_ceil(workers);
    let scores: Vec<Option<f64>> = std::thread::scope(|scope| {
        let bank = &bank;
        let jobs: Vec<_> = candidates
            .chunks(chunk)
            .map(|group| {
                scope.spawn(move || {
                    group
                        .iter()
                        .map(|candidate| {
                            let first_change = reference
                                .controls
                                .iter()
                                .zip(&candidate.controls)
                                .enumerate()
                                .find_map(|(i, (x, y))| {
                                    (*x != *y
                                        || reference.shifts.contains(&i)
                                            != candidate.shifts.contains(&i))
                                    .then_some(i)
                                })
                                .unwrap_or(candidate.controls.len());
                            let mut trial = bank[(first_change / 16).min(bank.len() - 1)].clone();
                            while trial.step_commands(scene, &candidate.controls, &candidate.shifts)
                            {
                            }
                            trial.report.time_s
                        })
                        .collect::<Vec<_>>()
                })
            })
            .collect();
        jobs.into_iter()
            .flat_map(|job| job.join().expect("batch worker"))
            .collect()
    });
    println!("{}", serde_json::to_string(&scores)?);
    Ok(())
}

fn main() -> Result<()> {
    let args: Vec<_> = env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("fair-play") if args.get(1).is_some_and(|mode| mode == "search-ticks") =>
            Err("brake-only search is disabled; use fair-play search or search-kerbs to replan the continuation".into()),
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("fair-play") if args.len() == 6 && matches!(args[1].as_str(), "refine-prepared" | "benchmark-batches" | "joint-prepared" | "run-up-prepared") =>
            fair_play::run_prepared(&args[1], &args[2], &args[3], &args[4], args[5].parse()?),
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("fair-play") if args.len() == 6 && args[1] == "audit-prepared" =>
            fair_play::audit_prepared(&args[2], &args[3], &args[4], &args[5]),
        Some("fair-play") if args.get(1).is_some_and(|mode| matches!(mode.as_str(), "search" | "search-kerbs" | "refine-kerbs" | "prepare-refinement" | "search-joint" | "prepare-joint")) && (6..=7).contains(&args.len()) => {
            fair_play::run_search(&args[1], &args[2], &args[3], &args[4], args[5].parse()?, args.get(6).map(String::as_str))
        }
        Some("fair-play") if (6..=7).contains(&args.len()) && args[1] == "compare-matched" =>
            fair_play::compare_matched(&args[2], &args[3], args[4].parse()?, &args[5], args.get(6).map(String::as_str)),
        Some("fair-play") if (4..=5).contains(&args.len()) => fair_play::run(&args[1], &args[2], &args[3], args.get(4).map(String::as_str)),
        Some("route-bound") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = mml_race_kernels::route_bound::solve(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-rollouts") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.evaluate_route(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-longitudinal-model") if args.len() == 2 => {
            let scene = scene(&args[1])?;
            println!("{}", serde_json::to_string(&scene.longitudinal_model()?)?);
            Ok(())
        }
        Some("route-line-tracking") if args.len() == 1 => {
            let request: mml_race_kernels::line_tracking::Request = serde_json::from_reader(std::io::stdin().lock())?;
            let report = mml_race_kernels::line_tracking::audit(&request.guide, &request.forecast, &request.actual)?;
            serde_json::to_writer(std::io::stdout().lock(), &report)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-check") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let scene = Scene::from_calibrated_bytes(&std::fs::read(&args[1])?)?;
            let result = scene.check_joint_releases(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-paired") if args.len() == 3 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let encoded = std::fs::read(&args[1])?;
            let mut scene = Scene::from_calibrated_bytes(&encoded)?;
            let result = scene.check_paired_continuations(&encoded, request, Path::new(&args[2]))?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-observed-trace") if args.len() == 3 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let encoded = std::fs::read(&args[1])?;
            let mut scene = Scene::from_calibrated_bytes(&encoded)?;
            let result = scene.trace_joint_observation(&encoded, request, Path::new(&args[2]))?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-choose-continuation") if args.len() == 3 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let encoded = std::fs::read(&args[1])?;
            let mut scene = Scene::from_calibrated_bytes(&encoded)?;
            let result = scene.choose_joint_continuation(&encoded, request, Path::new(&args[2]))?;
            serde_json::to_writer(std::io::stdout().lock(), &result)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-checkpoint") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let mut scene = Scene::from_calibrated_bytes(&std::fs::read(&args[1])?)?;
            let result = scene.capture_joint_checkpoint(request)?;
            serde_json::to_writer(std::io::stdout().lock(), &result)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-cutoff") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let mut scene = Scene::from_calibrated_bytes(&std::fs::read(&args[1])?)?;
            let result = scene.choose_joint_cutoff(request)?;
            serde_json::to_writer(std::io::stdout().lock(), &result)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-survey-sectors") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = Scene::layout_survey_sectors(request)?;
            serde_json::to_writer(std::io::stdout().lock(), &result)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-moving") if args.len() == 4 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let encoded = std::fs::read(&args[1])?;
            let mut scene = Scene::from_calibrated_bytes(&encoded)?;
            let result = scene.search_joint_moving(&encoded, request, Path::new(&args[2]), args[3].parse()?)?;
            serde_json::to_writer(std::io::stdout().lock(), &result)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint-throttle") if args.len() == 3 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let encoded = std::fs::read(&args[1])?;
            let mut scene = Scene::from_calibrated_bytes(&encoded)?;
            let result = scene.discover_joint_throttle(&encoded, request, Path::new(&args[2]))?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("route-joint") if args.len() == 4 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let encoded = std::fs::read(&args[1])?;
            let racer = Scene::from_calibrated_bytes(&encoded)?;
            let report = racer.search_joint_standing(&encoded, request, args[2].parse()?, Path::new(&args[3]))?;
            println!("{}", serde_json::to_string(&report)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("tensor-proposals" | "continuation-bench") if args.len() == 7 => {
            let images = (Path::new(&args[3]), Path::new(&args[4]));
            let gates = [args[5].parse()?, args[6].parse()?];
            let reuse = args[0] == "continuation-bench";
            let report = match args[1].as_str() {
                "fair-play" => fair_play::benchmark_tensor_proposals(&args[2], images.0, images.1, gates, reuse)?,
                "standing" => {
                    let request = serde_json::from_reader(std::io::stdin().lock())?;
                    let encoded = std::fs::read(&args[2])?;
                    Scene::from_calibrated_bytes(&encoded)?.benchmark_standing_proposals(&encoded, request, images, gates, reuse)?
                }
                _ => return Err("expected fair-play or standing fixture mode".into()),
            };
            println!("{}", serde_json::to_string_pretty(&report)?);
            Ok(())
        }
        Some("route-search-ticks") =>
            Err("brake-only search is disabled; a braking trial must replan its downstream line and controls".into()),
        Some("route-preview") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.preview_route(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-clearance") if args.len() == 2 => {
            let audit = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.audit_wheel_clearance(audit)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-refine") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.refine_route(&request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-improve") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.improve_route(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-launch") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.search_launches(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-cold") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.cold_route(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-record-search") if (4..=11).contains(&args.len()) => {
            let input = std::fs::read(&args[2])?;
            let seed = std::fs::read(&args[3])?;
            let waves = args.get(4).map(|value| value.parse()).transpose()?.unwrap_or(24);
            let image = args.get(5).filter(|value| value.as_str() != "-").map(Path::new);
            let group_size = args.get(6).map(|value| value.parse()).transpose()?.unwrap_or(96);
            let gap = args.get(7).filter(|value| value.as_str() != "-").map(|value| value.parse()).transpose()?;
            let clearance = args.get(8).map(|value| value.parse()).transpose()?;
            let scales = args.get(9).map(|value| value.split(',').map(str::parse).collect::<std::result::Result<Vec<f32>, _>>())
                .transpose()?.unwrap_or_default();
            let first_wave = args.get(10).map(|value| value.parse()).transpose()?.unwrap_or(0);
            let result = scene(&args[1])?.search_route_record(&args[1], &input, &seed, waves, image, group_size, gap,
                clearance, &scales, first_wave, None)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-robust-line") if (6..=9).contains(&args.len()) => {
            let input = std::fs::read(&args[2])?;
            let seed = (args[3] != "-").then(|| std::fs::read(&args[3])).transpose()?;
            let image = (args[4] != "-").then(|| Path::new(&args[4]));
            let scales = args.get(6).map_or("1,0.99,0.985", String::as_str).split(',')
                .map(str::parse).collect::<std::result::Result<Vec<f32>, _>>()?;
            let waves = args.get(7).map(|arg| arg.parse()).transpose()?.unwrap_or(12);
            let spread = args.get(8).map(|arg| arg.parse()).transpose()?;
            let result = scene(&args[1])?.optimize_robust_line(&args[1], &input, seed.as_deref(), image, args[5].parse()?, scales, waves, spread)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-recover-line") if args.len() == 7
            || ((8..=9).contains(&args.len()) && args[7] == "--joint") => {
            let input = std::fs::read(&args[2])?;
            let seed = std::fs::read(&args[3])?;
            let samples = serde_json::from_reader(std::fs::File::open(&args[4])?)?;
            let image = (args[5] != "-").then(|| Path::new(&args[5]));
            let safe_prefix = args.get(8).map(std::fs::read).transpose()?;
            let result = scene(&args[1])?.recover_record_line(
                &args[1], &input, &seed, samples, image, args[6].parse()?, args.len() >= 8,
                safe_prefix.as_deref(),
            )?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-cold-budget") if (2..=5).contains(&args.len()) => {
            use std::io::Read;
            let mut request = Vec::new();
            std::io::stdin().lock().read_to_end(&mut request)?;
            let result = scene(&args[1])?.cold_route_budgeted(
                &args[1], request, args.get(2).map(|seconds| seconds.parse()).transpose()?.unwrap_or(180),
                args.get(3).map(Path::new),
                args.get(4).map(|size| size.parse()).transpose()?,
            )?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-road-bench", windows, target_arch = "x86_64"))]
        Some("cuda-road-bench") if args.len() == 4 || args.len() == 5 && args[4] == "--measured-reach" => {
            mml_race_kernels::cuda_road::run(&args[1], &args[2], &args[3], args.len() == 5)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-road-bench", windows, target_arch = "x86_64"))]
        Some("cuda-tensor-bench") if args.len() == 3 => {
            mml_race_kernels::cuda_road::tensor::run(&args[1], &args[2])?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-road-bench", windows, target_arch = "x86_64"))]
        Some("road-reference-hits") if args.len() == 3 => {
            mml_race_kernels::cuda_road::reference_hits(&args[1], &args[2])?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-road-bench", windows, target_arch = "x86_64"))]
        Some("surface-map-probes") if args.len() == 2 => {
            mml_race_kernels::cuda_road::surface_map::probes(&args[1])?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-road-bench", windows, target_arch = "x86_64"))]
        Some("surface-map-bench") if args.len() == 5 => {
            mml_race_kernels::cuda_road::surface_map::bench(&args[1], &args[2], &args[3], &args[4])?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("cuda-continuation-worker") if args.len() == 5 => {
            mml_race_kernels::cuda_road::resident::live_worker::run(&args[1], &args[2], &args[3], args[4].parse()?)?;
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("cuda-resident-bench") if args.len() == 5 ||
            args.len() == 6 && matches!(args[5].as_str(), "--details" | "--moving-screen" | "--residency" | "--kernel-sweep"
                | "--checkpoint" | "--standing-checkpoints" | "--rollout-profile" | "--rollout-delivery") => {
            mml_race_kernels::cuda_road::resident::run(&args[1], &args[2], &args[3], &args[4], args.get(5).map(String::as_str))?;
            Ok(())
        }
        Some("route-cold-field") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&cold_field(&args[1], request)?)?);
            Ok(())
        }
        Some("route-corners") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.search_corners(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("route-shifts") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.scan_shifts(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("body-rt") if args.len() == 6 => {
            mml_race_kernels::cuda_road::body_rt::run(&args[1], &args[2], &args[3], &args[4], &args[5])
        }
        #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
        Some("body-contact-pipeline") if (6..=7).contains(&args.len()) => {
            let shuffle = args.get(6).map(|seed| seed.parse()).transpose()?;
            mml_race_kernels::cuda_road::body_rt::contact_pipeline(&args[1], &args[2], &args[3], &args[4], &args[5], shuffle)
        }
        Some("body-contact") if (2..=4).contains(&args.len()) => {
            let report = mml_race_kernels::body_contact_audit::run(
                &args[1], args.get(2).map(String::as_str), args.get(3).map(String::as_str),
            )?;
            println!("{}", serde_json::to_string(&report)?);
            Ok(())
        }
        Some("action-audit") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = scene(&args[1])?.audit_actions(request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("action-compose") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&mml_race_kernels::native_search::compose(request)?)?);
            Ok(())
        }
        Some("action-search") if args.len() == 2 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            let result = mml_race_kernels::native_search::offline(&scene(&args[1])?, request)?;
            println!("{}", serde_json::to_string(&result)?);
            Ok(())
        }
        Some("native-propose") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&mml_race_kernels::native_search::propose(request)?)?);
            Ok(())
        }
        Some("native-score") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&mml_race_kernels::native_search::score(request)?)?);
            Ok(())
        }
        Some("native-select") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&mml_race_kernels::native_search::select(request)?)?);
            Ok(())
        }
        Some("native-dynamics") if args.len() == 1 => {
            let request = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&mml_race_kernels::native_search::dynamics(request)?)?);
            Ok(())
        }
        Some("fleet-profile") if args.len() == 1 => {
            let input = serde_json::from_reader(std::io::stdin().lock())?;
            println!("{}", serde_json::to_string(&mml_race_kernels::fleet::profile(input)?)?);
            Ok(())
        }
        Some("run") if (2..=3).contains(&args.len()) => run(&scene(&args[1])?, args.get(2).map(String::as_str)),
        Some("bench") if args.len() == 3 => {
            let scene = scene(&args[1])?;
            let repetitions: usize = args[2].parse()?;
            if repetitions == 0 { return Err("repetitions must be positive".into()); }
            let mut seconds = Vec::with_capacity(repetitions);
            for _ in 0..repetitions {
                let mut trial = Trial::new(&scene);
                let start = Instant::now();
                trial.complete(&scene, &scene.shifts);
                std::hint::black_box(trial);
                seconds.push(start.elapsed().as_secs_f64());
            }
            seconds.sort_by(f64::total_cmp);
            println!("{}", json!({"median_s": seconds[seconds.len() / 2], "repetitions": repetitions}));
            Ok(())
        }
        Some("sweep") if args.len() == 5 => {
            let scenes = [scene(&args[1])?, scene(&args[2])?];
            sweep([&scenes[0], &scenes[1]], Path::new(&args[3]), args[4].parse()?)
        }
        Some("batch") if args.len() == 3 => batch(&scene(&args[1])?, args[2].parse()?),
        _ => Err(concat!("usage: race-rollout run SCENE [TRACE] | bench SCENE REPETITIONS | sweep SCENE_A SCENE_B OUTPUT WORKERS",
            " | batch SCENE WORKERS < schedules.json | fleet-profile < road.json | action-search SCENE | action-audit SCENE",
            " | action-compose | route-rollouts SCENE | route-preview SCENE | route-clearance SCENE | route-refine SCENE",
            " | route-improve SCENE | route-cold SCENE | route-cold-field SCENE",
            " | route-record-search SCENE REQUEST SEED [WAVES [CUBIN|- [CANDIDATES_PER_CORNER [SECTOR_GAP_M|- [MIN_WHEEL_CLEARANCE_M [WEAKER_GRIP_SCALES [FIRST_WAVE]]]]]]]",
            " | route-recover-line SCENE REQUEST SEED WHEEL_AUDIT CUBIN|- MIN_WHEEL_CLEARANCE_M [--joint [SAFE_PREFIX]]",
            " | route-robust-line SCENE REQUEST SEED|- CUBIN|- MIN_WHEEL_CLEARANCE_M [SCALES [WAVES [MAX_LINE_SPREAD_M]]]",
            " | route-corners SCENE | route-launch SCENE | route-bound | native-propose | native-score | native-select | native-dynamics").into()),
    }
}
