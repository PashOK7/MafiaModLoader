use super::{Bridge, Plan, SEED, TICKS, WorldPoint, address};
use crate::Result;
use mml_race_kernels::rollout::Scene;
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};

// The resident CUDA rollout uses this transition for route edits.
pub(super) const ACTION_TRANSITION: f32 = 0.75;
pub(super) const LIVE_RECOVERY_CADENCE: usize = 8;

pub(super) struct Face {
    pub vertices: [WorldPoint; 3],
    pub plane: [f32; 4],
    pub material: u8,
}

fn words<T: DeserializeOwned>(game: &mut Bridge, address: u64, count: usize) -> Result<T> {
    Ok(serde_json::from_value(game.memory(address, count, "u32")?)?)
}

fn float(words: &[u32], offset: usize) -> f32 {
    f32::from_bits(words[offset / 4])
}

fn floats<const N: usize>(words: &[u32], offset: usize) -> [f32; N] {
    std::array::from_fn(|i| float(words, offset + i * 4))
}

fn tyre_rows(game: &mut Bridge, wheels: &[Vec<u32>; 4], materials: &BTreeSet<u8>) -> Result<BTreeMap<u8, [[f32; 8]; 4]>> {
    let tables: [u32; 1] = words(game, 0x63d9c8, 1)?;
    let mut cache = BTreeMap::new();
    let mut results = BTreeMap::new();
    for (i, wheel) in wheels.iter().enumerate() {
        if wheel[0x120 / 4] & 0x80000000 != 0 { return Err("the native wheel is deflated".into()); }
        let kind = wheel[0xac / 4] as i32;
        if kind > 0 && !cache.contains_key(&kind) {
            let table: [u32; 1] = words(game, u64::from(tables[0]) + 40 * kind as u64 + 0x24, 1)?;
            let [start, end]: [u32; 2] = words(game, u64::from(table[0]) + 4, 2)?;
            let length = end.checked_sub(start).filter(|n| *n <= 256 * 92 && n % 92 == 0)
                .ok_or("invalid native tyre table bounds")?;
            let data: Vec<u32> = words(game, u64::from(start), length as usize / 4)?;
            let rows: BTreeMap<_, _> = data.chunks_exact(23).filter_map(|row| {
                let material = u8::try_from(row[0]).ok()?;
                Some((material, [11, 6, 9, 1, 2, 3, 7, 10].map(|column| f32::from_bits(row[column]))))
            }).collect();
            cache.insert(kind, rows);
        }
        for &material in materials {
            let row = if kind > 0 {
                *cache[&kind].get(&material).ok_or_else(|| format!("tyre type {kind} has no material {material} row"))?
            } else {
                [10, 7, 9, 0, 1, 2, 6, 8].map(|i| float(wheel, 0xb8 + 4 * i))
            };
            if !row.iter().all(|v| v.is_finite()) || row[0] < 0. || row[1..5].iter().any(|v| *v <= 0.)
                || !(0. ..=1.).contains(&row[5]) {
                return Err(format!("invalid tyre coefficients for wheel {} and material {material}", i + 1).into());
            }
            results.entry(material).or_insert([[0.; 8]; 4])[i] = row;
        }
    }
    Ok(results)
}

#[derive(Deserialize)]
pub(super) struct Forecast {
    pub time_s: Option<f64>,
    pub first_off_asphalt: Option<usize>,
    pub trace: Vec<Sample>,
    #[serde(skip)]
    pub release_repair: bool,
    #[serde(skip)]
    pub release_alternative: Option<usize>,
    #[serde(skip)]
    pub release_alternative_baseline: Option<(f64, f64)>,
}

#[derive(Deserialize, Serialize)]
pub(super) struct Sample {
    pub position: [f64; 2],
    pub phase: f64,
    pub command_phase: f64,
    pub speed: f64,
    pub forward: [f64; 2],
    pub steer: f32,
    pub steer_command: f32,
    pub edge_steer: f32,
    pub edge_speed: f32,
    pub wheel_positions: [WorldPoint; 4],
    pub wheel_loaded: [bool; 4],
    pub wheel_clearance_m: [[Option<f32>; 2]; 4],
    pub gas_command: f32,
    pub brake_command: f32,
    pub clutch_command: f32,
    pub handbrake: bool,
}

pub(super) fn capture_release(game: &mut Bridge) -> Result<[u32; 171]> {
    let captured = game.call("bolt_pair.trace", json!({"lane": 0, "limit": 1}))?;
    let release: Vec<u32> = serde_json::from_value(captured["samples"][0].clone())?;
    release.try_into().map_err(|_| "invalid native release word count".into())
}

pub(super) fn scene(game: &mut Bridge, car: &Value, plan: &Plan, mesh: &[Face], release: &[u32; 171]) -> Result<(Scene, Vec<u8>)> {
    let vehicle = words::<Vec<u32>>(game, address(&car["car"])? + 0x70, 0xc6c / 4)?;
    let mut wheel_data = Vec::new();
    for wheel in car["wheels"].as_array().ok_or("missing native wheels")? {
        wheel_data.push(words::<Vec<u32>>(game, address(&wheel["wheel"])?, 0x124 / 4)?);
    }
    let wheel_data: [Vec<u32>; 4] = wheel_data.try_into().map_err(|_| "the contact model requires four native wheels")?;
    let flags = std::array::from_fn::<_, 4, _>(|i| wheel_data[i][0x120 / 4]);
    let materials = mesh.iter().map(|face| face.material)
        .chain((0..4).map(|i| release[35 + 34 * i + 23] as u8)).chain([1]).collect::<BTreeSet<_>>();
    let tyres = tyre_rows(game, &wheel_data, &materials)?;
    let [roughness]: [u32; 1] = words(game, 0x63d9b4, 1)?;
    let indices: Vec<u8> = serde_json::from_value(game.memory(0x63d8b0, 64, "u8")?)?;
    let mut surfaces = vec![Value::Null; 256];
    for (&material, rows) in &tyres {
        let profile = game.floats(u64::from(roughness) + 48 * u64::from(indices[usize::from(material)]) + 4, 5)?;
        if profile.iter().any(|v| !v.is_finite() || *v < 0.) || profile[0] > profile[1] || profile[2] > profile[3] {
            return Err(format!("invalid native roughness for material {material}").into());
        }
        surfaces[usize::from(material)] = json!({"roughness": profile, "tyres": rows.map(|r| json!({
            "rolling": r[0], "longitudinal": r[1], "lateral": r[2], "force_cap": r[3],
            "full_grip": r[4], "locked": r[5], "spin_loss": [r[6], r[7]],
        }))});
    }

    let v = |offset| float(&vehicle, offset);
    let [low, high, _, turn_low, return_low, turn_high, return_high] = floats(&vehicle, 0x608);
    let [drag, area] = floats(&vehicle, 0x538);
    let aero: [f32; 10] = floats(&vehicle, 0x3d0);
    let [rolling, longitudinal, lateral, force_cap, full_grip] = std::array::from_fn(|i| tyres[&1].iter().map(|r| r[i]).sum::<f32>() / 4.);
    let mounts = wheel_data.each_ref().map(|w| [f64::from(float(w, 0xc)) + f64::from(float(w, 0x10)), f64::from(float(w, 0x14)), f64::from(float(w, 0x18))]);
    let radii = wheel_data.each_ref().map(|w| float(w, 0x10c));
    let free = wheel_data.each_ref().map(|w| float(w, 0x8c));
    let wheels = std::array::from_fn::<_, 4, _>(|i| json!({"mount": mounts[i], "radius": radii[i], "free": free[i],
        "stiffness": float(&wheel_data[i], 0x88), "compression": float(&wheel_data[i], 0x98), "rebound": float(&wheel_data[i], 0x9c)}));
    let names = ["minimum_throttle", "drag", "health", "clutch_torque", "inertia", "redline", "launch_start", "launch_end",
        "crank_end", "clutch_target", "first_ratio", "first_divisor", "clutch_release", "clutch_recovery"];
    let engine = names.into_iter().zip(plan.shift["power"].as_array().ok_or("missing engine calibration")?.iter().cloned())
        .map(|(name, value)| (name.to_owned(), value)).collect::<serde_json::Map<_, _>>();
    let mut station = 0.;
    let segments: Vec<_> = plan.road.windows(2).filter_map(|r| {
        let [x, z, ..] = r[0];
        let [dx, dz] = [r[1][0] - x, r[1][1] - z];
        let ds = dx.hypot(dz);
        let row = [x, z, dx, dz, dx * dx + dz * dz, ds, station];
        station += ds;
        (ds > 0.).then_some(row)
    }).collect();
    let mut planes = Vec::new();
    let mut triangles = Vec::new();
    let mut triangle_materials = Vec::new();
    for face in mesh {
        let [[x, _, z], [bx, _, bz], [cx, _, cz]] = face.vertices;
        let [ux, uz, vx, vz] = [bx - x, bz - z, cx - x, cz - z];
        let area = ux * vz - uz * vx;
        if area.abs() > 1e-8 {
            triangles.push([x, z, ux, uz, vx, vz, area]);
            planes.push(face.plane);
            triangle_materials.push(face.material);
        }
    }
    let mods = game.call("mods.list", json!({}))?;
    let keep_small = mods.as_array().is_some_and(|mods| mods.iter().any(|m| m["id"] == "fps_unlock" && m["loaded"] == true))
        && game.call("fps_unlock.status", json!({}))?["rotation"] == "fixed: small rotations kept";
    let ratios = plan.shift["ratios"].as_array().ok_or("missing native gear ratios")?;
    let gears = plan.shift["gear_count"].as_u64().ok_or("missing native gear count")? as usize;
    let finish = plan.road.last().ok_or("missing finish road station")?;
    let config = json!({"version": 1, "build_10": false, "keep_small": keep_small, "asphalt_only": plan.asphalt_only,
        "adaptive_steering": plan.adaptive_steering,
        "adaptive_steering_from": plan.adaptive_steering_from,
        "preview_tracking": plan.preview_tracking,
        "road_material_mask": plan.road_material_mask,
        "chassis": {"mass": v(0x5f4), "drag_per_density": drag * area, "gravity": floats::<3>(&vehicle, 0x410),
            "inverse_inertia": floats::<3>(&vehicle, 0x438), "aero_points": [&aero[4..7], &aero[7..10]],
            "downforce_per_density": if vehicle[0xc68 / 4] & 8 != 0 { [aero[0] * aero[1], aero[2] * aero[3]] } else { [0.; 2] }},
        "rotation_centre": floats::<3>(&vehicle, 0x3f8), "engine": engine, "curve": plan.shift["curve"], "ratios": &ratios[..=gears],
        "wheels": wheels, "mount64": mounts, "radius64": radii, "free64": free, "driven": flags.map(|f| f & 0x202 != 0),
        "steered": flags.map(|f| f & 1), "rolling_ratio": rolling, "long_grip": longitudinal, "side_grip": lateral,
        "material_side_reference": lateral, "force_limit": force_cap, "full_grip_sine": full_grip,
        "steering": {"top": v(0x388), "low": low, "high": high, "turn_low": turn_low, "turn_high": turn_high,
            "return_low": return_low, "return_high": return_high, "direct": true, "linearity": v(0x198), "split": v(0x62c)},
        "brakes": {"max_force": wheel_data.each_ref().map(|w| float(w, 0x118)), "parking_wheels": flags.map(|f| f & 4 != 0),
            "parking_force": v(0x3b0), "parking_ramp": v(0x3b4), "service_ramp": v(0x3c8), "clutch_linearity": v(0x19c),
            "launch_rearm_rps": v(0x5c0), "drive_cap_gear": vehicle[0x224 / 4] as i32, "locked_grip": tyres[&1].map(|r| r[5])},
        "secondary_controls": true, "wheel_spin": wheel_data.each_ref().map(|w| [float(w, 0xc4), float(w, 0xcc)]),
        "planes": planes, "triangles": triangles, "triangle_materials": triangle_materials, "surfaces": surfaces,
        "track": {"road": plan.road, "edges": plan.edges, "wheels": plan.wheels, "offset": 0., "finish_index": plan.road.len() - 1},
        "segments": segments, "finish": station, "finish_point": finish[..2], "controls": [0.], "shifts": [], "reference": "native Fair Play release"});
    Scene::from_native_capture(config, release, SEED, wheel_data.each_ref().map(|w| float(w, 0xc8)))
}

pub(super) fn request_value(plan: &Plan) -> Value {
    json!({"gates": plan.gates, "max_ticks": TICKS, "shift_model": plan.shift,
        "plans": [plan.actions], "trace_policy": 0, "steering_transition": ACTION_TRANSITION,
        "tick_brake": plan.tick_brake})
}

pub(super) fn request(plan: &Plan) -> Result<mml_race_kernels::rollout::WholeRoute> {
    Ok(serde_json::from_value(request_value(plan))?)
}

pub(super) fn observed_forecast(scene: &Scene, plan: &Plan, observation: &mml_race_kernels::rollout::NativeRouteObservation,
                                next_gate: usize) -> Result<Forecast> {
    let result = scene.evaluate_route_from_observation(request(plan)?, observation, next_gate)?;
    Ok(serde_json::from_value(serde_json::to_value(result)?)?)
}

pub(super) fn live_recovery_model(game: &mut Bridge, car: &Value, plan: &Plan, mesh: &[Face],
                                release: &[u32; 171]) -> Result<Value> {
    let (_, encoded) = scene(game, car, plan, mesh, release)?;
    let mut model = request_value(plan);
    model["scene"] = serde_json::from_slice(&encoded)?;
    model["max_ticks"] = json!(mml_race_kernels::rollout::LIVE_RECOVERY_HORIZON_TICKS);
    model["recovery_recheck_ticks"] = json!(LIVE_RECOVERY_CADENCE);
    let mut actions = vec![json!({})];
    for side in [-1., 1.] {
        for (line, steer) in [(0.12, 0.), (0.24, 0.), (0.50, 0.08), (0.72, 0.14)] {
            actions.push(json!({"line_bias": side * line, "steer": side * steer, "hold_ticks": 12}));
        }
    }
    actions.extend([-1., 1.].map(|side| json!({"line_bias": side * 0.50, "steer": side * 0.10,
        "hold_ticks": LIVE_RECOVERY_CADENCE})));
    model["actions"] = json!(actions);
    Ok(model)
}

#[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
fn settled_release_choice(baseline: Option<(f64, f64)>, candidates: impl Iterator<Item = (f64, f64)> + Clone) -> Option<usize> {
    let fastest = baseline.into_iter().chain(candidates.clone()).map(|(speed, _)| speed).fold(0., f64::max);
    let floor = (fastest - 0.10).max(0.);
    candidates.enumerate().filter(|&(_, (speed, lap))| speed >= floor
        && baseline.is_none_or(|(old_speed, old_lap)| old_speed < floor || lap < old_lap))
        .min_by(|(_, a), (_, b)| a.1.total_cmp(&b.1).then(b.0.total_cmp(&a.0)))
        .map(|(index, _)| index)
}

#[cfg(all(test, feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
#[test]
fn faster_clean_entry_qualifies_even_with_a_slower_lap() {
    let baseline = Some((196. / 3.6, 87.));
    let alternatives = [(200. / 3.6, 88.), (199.9 / 3.6, 87.5), (196. / 3.6, 86.)];
    assert_eq!(settled_release_choice(baseline, alternatives.into_iter()), Some(1));
    assert_eq!(settled_release_choice(Some((200. / 3.6, 86.)), alternatives.into_iter()), None);
}

pub(super) fn forecast(game: &mut Bridge, car: &Value, plan: &mut Plan, mesh: &[Face], release: &[u32; 171],
                       _try_release_repair: bool) -> Result<Forecast> {
    let (scene, _) = scene(game, car, plan, mesh, release)?;
    let results = scene.evaluate_route_from_start(request(plan)?)?;
    let forecast: Forecast = serde_json::from_value(serde_json::to_value(&results[0])?)?;
    #[cfg(all(feature = "cuda-resident-bench", windows, target_arch = "x86_64"))]
    if _try_release_repair && plan.asphalt_only && plan.tick_brake.is_none() {
        let score = |forecast: &Forecast| {
            let (start, _, speed) = super::forecast_crossing(plan, forecast, plan.lap_start)?;
            let finish = forecast.time_s?;
            (finish > start && speed > 0.).then_some((speed, finish - start))
        };
        let baseline = score(&forecast);
        let mut candidates = Vec::new();
        for (id, option) in plan.release_alternatives.iter().enumerate() {
            let mut alternate_request = request_value(plan);
            alternate_request["plans"] = json!([option.actions]);
            let row = scene.forecast_flying_alternative(&option.road, &option.edges, serde_json::from_value(alternate_request)?)?;
            let alternative: Forecast = serde_json::from_value(serde_json::to_value(row)?)?;
            let Some((entry, lap)) = score(&alternative) else { continue; };
            candidates.push((Some(id), entry, lap, alternative));
        }
        let mut repaired_plan = None;
        if baseline.is_none() {
            let mut qualified: Vec<_> = candidates.iter().filter_map(|(id, _, lap, _)| id.map(|id| (id, *lap))).collect();
            qualified.sort_by(|a, b| a.1.total_cmp(&b.1).then(a.0.cmp(&b.0)));
            let donors: Vec<_> = qualified.iter().take(2).map(|&(id, _)| {
                let option = &plan.release_alternatives[id];
                mml_race_kernels::rollout::FlyingAlternative { road: option.road.clone(), edges: option.edges.clone(),
                    actions: option.actions.clone() }
            }).collect();
            if let Some(repaired) = scene.repair_flying_release(request(plan)?, plan.lap_start, &donors)? {
                let recovered: Forecast = serde_json::from_value(serde_json::to_value(&repaired.evaluation)?)?;
                if let Some((entry, lap)) = score(&recovered) {
                    candidates.push((None, entry, lap, recovered));
                    repaired_plan = Some(repaired);
                }
            }
        }
        let selected = settled_release_choice(baseline, candidates.iter().map(|row| (row.1, row.2)));
        if let Some(index) = selected {
            let (id, _, _, mut chosen) = candidates.swap_remove(index);
            if let Some(id) = id {
                let option = plan.release_alternatives.swap_remove(id);
                plan.road = option.road.into_iter().map(|row| row.map(f64::from)).collect();
                plan.edges = option.edges.into_iter().map(|row| row.map(f64::from)).collect();
                plan.actions = option.actions;
                chosen.release_alternative = Some(id);
                chosen.release_alternative_baseline = baseline;
                eprintln!("Settled-release forecast selected alternative {}", id + 1);
            } else if let Some(repaired) = repaired_plan {
                plan.road = repaired.road.into_iter().map(|row| row.map(f64::from)).collect();
                plan.edges = repaired.edges.into_iter().map(|row| row.map(f64::from)).collect();
                plan.actions = repaired.actions;
                chosen.release_repair = true;
                eprintln!("Replanned the failed continuation from the captured stationary release");
            } else {
                return Err("the selected release repair has no continuation".into());
            }
            plan.release_alternatives.clear();
            return Ok(chosen);
        }
    }
    if let Some(sample) = forecast.trace.last().filter(|_| forecast.first_off_asphalt.is_some()) {
        eprintln!("Forecast rejection at {:?}, wheel contact positions {:?}", sample.position, sample.wheel_positions);
    }
    Ok(forecast)
}
