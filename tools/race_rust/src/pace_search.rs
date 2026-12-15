use super::*;

#[derive(Clone, Copy)]
pub(in crate::rollout::aggressive) struct Span {
    pub(in crate::rollout::aggressive) start: usize,
    pub(in crate::rollout::aggressive) middle: usize,
    pub(in crate::rollout::aggressive) end: usize,
}

const MIN_WINDOW_STATIONS: usize = 6;

pub(in crate::rollout) fn phase_to_metres(distances: &[f64], phase: f32) -> f64 {
    let index = (phase as usize).min(distances.len() - 2);
    distances[index] + (distances[index + 1] - distances[index]) * f64::from((phase - index as f32).clamp(0., 1.))
}

pub(in crate::rollout) fn metres_to_phase(distances: &[f64], metres: f64) -> f32 {
    let index = distances.partition_point(|&distance| distance <= metres).saturating_sub(1).min(distances.len() - 2);
    let fraction = (metres - distances[index]) / (distances[index + 1] - distances[index]).max(0.001);
    index as f32 + fraction.clamp(0., 1.) as f32
}

pub(in crate::rollout) fn join_timed_suffix(base: (&Track, &[RouteEdit]), donor: (&Track, &[RouteEdit]), distances: &[f64],
                                           from: f32, length_m: f64) -> Option<(Track, Vec<RouteEdit>)> {
    if distances.len() < 2 || [base.0, donor.0].into_iter().any(|track| {
        track.road.len() < distances.len() || track.edges.len() < distances.len()
    }) { return None; }
    let begin_m = phase_to_metres(distances, from);
    let end_m = (begin_m + length_m).min(*distances.last()?);
    let to = metres_to_phase(distances, end_m);
    if to <= from + 3. { return None; }
    let mut merged = base.0.clone();
    for (i, &metres) in distances.iter().enumerate().skip(from.ceil() as usize) {
        if metres <= begin_m { continue; }
        let t = ((metres - begin_m) / (end_m - begin_m)).min(1.) as f32;
        let weight = t.powi(3) * (10. + t * (-15. + 6. * t));
        let blend = |old, new| old + weight * (new - old);
        merged.road[i] = std::array::from_fn(|column| blend(merged.road[i][column], donor.0.road[i][column]));
        merged.edges[i] = std::array::from_fn(|side| blend(merged.edges[i][side], donor.0.edges[i][side]));
    }
    let mut actions = release_controls(base.1, from, f32::INFINITY);
    actions.extend(release_controls(donor.1, 0., to));
    (merged.road != base.0.road || merged.edges != base.0.edges || actions != base.1).then_some((merged, actions))
}

pub(super) fn landmarks(trace: &[RouteTrace], finish: usize) -> Vec<usize> {
    let mut events = Vec::new();
    let signals: [(u8, fn(&RouteTrace) -> i8); 7] = [
        (7, |row| i8::from(row.wheel_clearance_m.iter().flatten().any(|&clearance| clearance < 0.35))),
        (6, |row| i8::from(row.edge_speed > 0.08 || row.edge_steer.abs() > 0.02)),
        (5, |row| i8::from(row.brake_command > 0.04 || row.handbrake)),
        (4, |row| if row.steer.abs() > 0.035 { row.steer.signum() as i8 } else { 0 }),
        (3, |row| i8::from(row.clutch_command > 0.2)),
        (2, |row| row.selected_gear as i8),
        (1, |row| if row.gas_command > 0.94 { 2 } else { i8::from(row.gas_command > 0.05) }),
    ];
    for (priority, signal) in signals {
        let mut previous = None;
        for run in trace.chunk_by(|a, b| signal(a) == signal(b)).filter(|run| run.len() >= 5) {
            let state = signal(&run[0]);
            if previous.replace(state).is_some_and(|last| last != state) {
                events.push((run[0].command_phase.round() as usize, priority));
            }
        }
    }
    let midpoint = trace.get(trace.len() / 2).map_or(finish / 2, |row| row.phase as usize);
    select_landmarks(events, finish, midpoint)
}

fn select_landmarks(mut events: Vec<(usize, u8)>, finish: usize, midpoint: usize) -> Vec<usize> {
    let mut boundaries = vec![(0, u8::MAX)];
    events.sort_unstable();
    for (station, priority) in events {
        if station.saturating_add(MIN_WINDOW_STATIONS) > finish { break; }
        let last = boundaries.last_mut().unwrap();
        if station >= last.0 + MIN_WINDOW_STATIONS {
            boundaries.push((station, priority));
        } else if priority > last.1 {
            *last = (station, priority);
        }
    }
    if boundaries.len() == 1 && finish >= 2 * MIN_WINDOW_STATIONS {
        // A drive with no useful control transitions still gets a whole-route trial.
        boundaries.push((midpoint.clamp(MIN_WINDOW_STATIONS, finish - MIN_WINDOW_STATIONS), 0));
    }
    boundaries.into_iter().map(|(station, _)| station).chain([finish]).collect()
}

pub(super) fn spans(landmarks: &[usize], wave: usize) -> Vec<Span> {
    let reach = if wave % 3 == 2 { 2 } else { 1 };
    (1..landmarks.len().saturating_sub(1)).map(|i| Span {
        start: landmarks[i.saturating_sub(reach)],
        middle: landmarks[i],
        end: landmarks[(i + reach).min(landmarks.len() - 1)],
    }).collect()
}

pub(super) fn continuation_end(span: Span, turns: &[Sector], finish: usize) -> usize {
    turns.iter().filter(|turn| turn.turn[0] >= span.end as f32)
        .min_by(|a, b| a.turn[0].total_cmp(&b.turn[0]))
        .map_or(finish, |next| next.apex_knots[4] as usize)
        .clamp(span.end, finish)
}

pub(in crate::rollout) fn release_controls(plan: &[RouteEdit], from: f32, to: f32) -> Vec<RouteEdit> {
    let mut released = Vec::with_capacity(plan.len());
    for &edit in plan {
        if edit.1 <= from || edit.0 >= to {
            released.push(edit);
            continue;
        }
        if edit.0 < from {
            let mut before = edit;
            before.1 = from;
            released.push(before);
        }
        if edit.1 > to {
            let mut after = edit;
            after.0 = to;
            released.push(after);
        }
    }
    released
}

pub(in crate::rollout::aggressive) fn feedback_pace(
    trace: &[RouteTrace], road: &[[f32; 5]], plan: &[RouteEdit],
) -> Vec<f32> {
    if trace.is_empty() || plan.is_empty() { return road.iter().map(|row| row[4]).collect(); }
    let last = trace.iter().map(|row| row.command_phase + (0.11 * row.speed).max(1.))
        .fold(0., f32::max) as usize;
    let mut speeds = Vec::with_capacity(road.len());
    let mut cursor = 0;
    for i in 0..road.len() {
        while trace.get(cursor + 1).is_some_and(|row| {
            row.command_phase + (0.11 * row.speed).max(1.) <= i as f32
        }) { cursor += 1; }
        speeds.push(trace.get(cursor).map_or(road[i][4], |row| row.speed));
    }
    road.iter().enumerate().map(|(i, row)| {
        if i >= last { return row[4]; }
        // Turn an overridden pace into a smooth speed reference for feedback.
        // A brief brake command can affect the speed samples without becoming
        // another prescribed pedal event.
        let station = i as f32;
        let blend = plan.iter().filter(|edit| edit.2 >= 0. && edit.0 < station + 8. && edit.1 > station - 8.)
            .map(|edit| (1. + (station - edit.0).min(edit.1 - station) / 8.).clamp(0., 1.))
            .fold(0., f32::max);
        let low = i.saturating_sub(4);
        let high = (i + 4).min(last).min(speeds.len() - 1);
        let target = speeds[low..=high].iter().sum::<f32>() / (high + 1 - low) as f32;
        row[4] + blend * ((last - i) as f32 / 8.).min(1.) * (target + 1.0 - row[4])
    }).collect()
}

pub(in crate::rollout::aggressive) fn regenerate_suffix(
    base: &Track, track: &mut Track, pace: &[f32], incumbent: &[RouteEdit], proposal: &mut Vec<RouteEdit>,
) {
    let reference_change = base.road.iter().zip(&track.road).zip(base.edges.iter().zip(&track.edges))
        .position(|((old, new), (old_edges, new_edges))| old != new || old_edges != new_edges)
        .map_or(f32::INFINITY, |index| index as f32);
    let geometry_changed = base.road.iter().zip(&track.road).any(|(old, new)| old[..2] != new[..2]);
    if !geometry_changed && reference_change.is_finite() {
        *track = base.clone();
        *proposal = incumbent.to_vec();
        return;
    }
    let mut bounds: Vec<_> = incumbent.iter().chain(proposal.iter()).flat_map(|edit| [edit.0, edit.1])
        .chain(reference_change.is_finite().then_some(reference_change)).collect();
    bounds.sort_unstable_by(f32::total_cmp);
    bounds.dedup();
    let mut cursors = [0, 0];
    let mut refreshed = Vec::<RouteEdit>::with_capacity(proposal.len());
    let mut from = reference_change;
    for pair in bounds.windows(2) {
        let [start, end] = [pair[0], pair[1]];
        let neutral = RouteEdit(start, end, -1., 0., false, 0., 0., 0., None, None);
        let [old, new]: [RouteEdit; 2] = std::array::from_fn(|i| {
            let rows = [incumbent, proposal.as_slice()][i];
            while rows.get(cursors[i]).is_some_and(|edit| start >= edit.1) { cursors[i] += 1; }
            let mut edit = rows.get(cursors[i]).copied().filter(|edit| start >= edit.0).unwrap_or(neutral);
            edit.0 = start;
            edit.1 = end;
            edit
        });
        let pedals = |row: RouteEdit| (row.2, row.3, row.4, row.5, row.6, row.7);
        if !geometry_changed {
            if pedals(old) != pedals(new) || old.9 != new.9 {
                *proposal = incumbent.to_vec();
                return;
            }
            continue;
        }
        if old != new { from = from.min(start); }
        let mut edit = new;
        if start >= from {
            if pedals(old) == pedals(new) {
                (edit.2, edit.3, edit.4, edit.5, edit.6, edit.7) = pedals(neutral);
            }
            if old.8 == new.8 { edit.8 = None; }
            if old.9 == new.9 { edit.9 = None; }
        }
        if edit == neutral { continue; }
        if let Some(previous) = refreshed.last_mut() {
            let mut comparable = edit;
            comparable.0 = previous.0;
            comparable.1 = previous.1;
            if previous.1 == start && *previous == comparable {
                previous.1 = end;
                continue;
            }
        }
        refreshed.push(edit);
    }
    if !geometry_changed || !from.is_finite() { return; }
    for (i, (&target, row)) in pace.iter().zip(&mut track.road).enumerate().skip(from.ceil() as usize) {
        if row[4] == base.road[i][4] {
            // The reconstructed pace already tapers around overrides. Mixing
            // it with the superseded cap here would expose that cap immediately
            // after removing the pedal command that previously hid it.
            row[4] = target;
        }
    }
    *proposal = refreshed;
}

pub(super) fn focused_trial(
    base: &Track, plan: &[RouteEdit], corridor: &Corridor, metres: &[f32], span: Span,
    pace: &[f32], member: usize, wave: usize, random: &mut u64,
) -> (Track, Vec<RouteEdit>) {
    let mut track = base.clone();
    let start = span.start;
    let end = span.end;
    let mode = member % 8;
    let radius = [0.55, 1.15, 1.85, 0.3][wave % 4];
    let line = [0., sample(random) * radius, sample(random) * radius, sample(random) * radius, 0.];
    let mut speed = [0., sample(random) * 5. + 2., sample(random) * 7. - 1.,
        sample(random) * 7. + 0.5, 0.];
    let solve_line = matches!(mode, 5 | 6) && end - start >= 8;
    if solve_line {
        let [a, middle, b] = [start as f32, span.middle as f32, end as f32];
        let knots = [a, (a + middle) * 0.5, middle, (middle + b) * 0.5, b];
        let bias = std::array::from_fn(|_| sample(random));
        corridor.solve(&mut track, start..=end, knots, bias, sample(random));
    }
    if mode == 1 {
        speed.fill(0.);
    } else if mode == 7 {
        // Give the controller room to accelerate after the pivot without
        // increasing the approach or apex target.
        speed[1] = 0.;
        speed[2] = 0.;
        speed[3] = 3.5 + sample(random) * 5.;
    }
    let pivot = metres[span.middle];
    for i in start..=end {
        let at = metres[i];
        let phase = if i < span.middle {
            0.5 * (at - metres[start]) / (pivot - metres[start]).max(0.01)
        } else {
            0.5 + 0.5 * (at - pivot) / (metres[end] - pivot).max(0.01)
        };
        if !solve_line && i > start && i < end {
            corridor.shift_station(&mut track, i, corner_curve(line, phase));
        }
        track.road[i][4] = (pace[i] + corner_curve(speed, phase)).max(0.);
    }
    (track, release_controls(plan, start as f32, f32::INFINITY))
}

pub(super) fn append_focused_controls(plan: &mut Vec<RouteEdit>, span: Span, member: usize, wave: usize,
                                      gear_count: usize) {
    let index = member / 2;
    let [start, pivot, exit] = [span.start as f32, span.middle as f32, span.end as f32];
    let onset = start + (pivot - start) * [0.36, 0.57, 0.74, 0.87][(index + wave) % 4];
    let release = pivot + (exit - pivot) * [0., 0.03, 0.08][(index / 4 + wave) % 3];
    let pressure = [0., 0.06, 0.14, 0.23][(index / 3 + wave) % 4];
    let gas = [0., 0.22, 0.62, 1.][(index / 5 + wave) % 4];
    let steer = [-0.025, 0., 0.025][(index / 7 + wave) % 3];
    let gear = (index % 9 == 8 && gear_count >= 2).then_some(GearRequest::Spatial(2));
    let clutch = if index % 13 == 12 { 0.12 } else { 0. };
    plan.push(RouteEdit(onset, release, gas, pressure, false, steer, clutch, 0., gear, None));
    let feed = release + (exit - release) * [0.09, 0.21, 0.32][(index / 2 + wave) % 3];
    plan.push(RouteEdit(release, feed, [0.60, 0.83, 1.][(index + wave) % 3], 0., false,
        0., 0., 0., None, None));
}

pub(super) fn continuation_trial(
    base: &Track, incumbent: &[RouteEdit], corridor: &Corridor, metres: &[f32],
    span: Span, end: usize, variant: usize, grip: [f32; 2], random: &mut u64,
) -> (Track, Vec<RouteEdit>) {
    let mut track = base.clone();
    let start = span.start;
    let [a, pivot, b] = [start as f32, span.middle as f32, end as f32];
    if variant % 6 == 5 {
        let strength = [0.45, 0.75, 1.][variant % 3];
        let knots = [a, (a + pivot) * 0.5, pivot, (pivot + b) * 0.5, b];
        let line = std::array::from_fn(|_| sample(random) * strength);
        corridor.solve(&mut track, start..=end, knots, line, sample(random));
    } else {
        let strength = [0.18, 0.38, 0.70][(variant / 3) % 3];
        let line = [0., sample(random) * strength, sample(random) * strength,
            sample(random) * strength, 0.];
        let pivot_m = metres[span.middle];
        for (i, &at) in metres.iter().enumerate().take(end).skip(start + 1) {
            let phase = if i < span.middle {
                0.5 * (at - metres[start]) / (pivot_m - metres[start]).max(0.01)
            } else {
                0.5 + 0.5 * (at - pivot_m) / (metres[end] - pivot_m).max(0.01)
            };
            corridor.shift_station(&mut track, i, corner_curve(line, phase));
        }
    }
    if variant % 6 == 5 {
        envelope(&mut track, metres, start, end, grip[0] * 0.95, grip[1] * 0.8, 0.65);
    }
    let entry = [-0.45, 0.3, 0.95, 2.2][variant % 4];
    let exit = [0., 0.6, 1.5, 3.0][(variant / 4) % 4];
    let distance = (metres[end] - metres[start]).max(1.);
    for i in start + 1..end {
        let u = (metres[i] - metres[start]) / distance;
        let taper = (8. * u.min(1. - u)).min(1.);
        track.road[i][4] = (track.road[i][4] + taper * (entry + (exit - entry) * u)).max(0.);
    }
    // All actions in the new continuation come from the changed state and
    // reference. The unchanged suffix starts after the following corner.
    (track, release_controls(incumbent, a, b))
}

#[derive(Clone, Copy)]
pub(super) struct ShiftSpan {
    first: f32,
    second: f32,
    gears: [u8; 3],
}

impl ShiftSpan {
    pub(super) fn bounds(self, finish: usize) -> [usize; 2] {
        [(self.first - 8.).max(0.) as usize, ((self.second + 24.).ceil() as usize).min(finish)]
    }

    pub(super) fn policy(self, plan: &[RouteEdit], member: usize, finish: usize) -> Vec<RouteEdit> {
        let start = (self.first - [0.5, 1.5, 3., 6.][member % 4]).max(0.);
        let end = (self.second + [1.5, 4., 8., 14., 23.][(member / 4) % 5]).min(finish as f32);
        overlay_shift(plan, start, end, self.gears[(member / 20) % 3])
    }
}

pub(super) fn shift_spans(trace: &[RouteTrace]) -> Vec<ShiftSpan> {
    let runs: Vec<_> = trace.chunk_by(|a, b| a.selected_gear == b.selected_gear).collect();
    runs.windows(3).filter_map(|w| {
        let gears = [w[0][0].selected_gear, w[1][0].selected_gear, w[2][0].selected_gear];
        let first = w[1][0].command_phase;
        let second = w[2][0].command_phase;
        (w[1].len() < 100 && gears.iter().all(|gear| *gear > 0) && first < second)
            .then_some(ShiftSpan { first, second, gears: gears.map(|g| g as u8) })
    }).collect()
}

fn envelope(track: &mut Track, metres: &[f32], start: usize, end: usize, lateral: f32, decel: f32, blend: f32) {
    let mut next = track.road[end][4];
    let terminal = next;
    let span = (metres[end] - metres[start]).max(1.);
    for i in (start..end).rev() {
        let a = track.road[i.saturating_sub(2)];
        let b = track.road[i];
        let c = track.road[(i + 2).min(track.road.len() - 1)];
        let [ax, az] = [b[0] - a[0], b[1] - a[1]];
        let [bx, bz] = [c[0] - b[0], c[1] - b[1]];
        let curvature = 2. * (ax * bz - az * bx).abs()
            / (ax.hypot(az) * bx.hypot(bz) * (ax + bx).hypot(az + bz)).max(0.001);
        let grip = (lateral / curvature.max(0.0002)).sqrt();
        next = (next.powi(2) + 2. * decel * (metres[i + 1] - metres[i])).sqrt().min(grip);
        let mix = (8. * ((metres[i] - metres[start]).min(metres[end] - metres[i])) / span).min(1.) * blend;
        let speed = if i + 1 == end { next.min(terminal + 3.) } else { next };
        track.road[i][4] = (b[4] + mix * (speed - b[4])).max(0.);
    }
}

pub(super) fn trial(base: &Track, incumbent: &[RouteEdit], corridor: &Corridor, metres: &[f32],
                    span: Span, member: usize, wave: usize, grip: [f32; 2], random: &mut u64) -> (Track, Vec<RouteEdit>) {
    let mut track = base.clone();
    let mut plan = incumbent.to_vec();
    let ranges = [(span.start, span.middle), (span.middle, span.end), (span.start, span.end)];
    let selected = match member % 4 {
        0 => &ranges[..1],
        1 => &ranges[1..2],
        2 => &ranges[..2],
        _ => &ranges[2..],
    };
    for (i, &(start, end)) in selected.iter().enumerate() {
        let variant = member / 4 + i * 11 + wave * 3;
        let [a, b] = [start as f32, end as f32];
        let distance = b - a;
        let knots = [a, a + distance * 0.22, a + distance * 0.5, a + distance * 0.78, b];
        let line = std::array::from_fn(|_| sample(random) * [0.25, 0.55, 1.][variant % 3]);
        corridor.solve(&mut track, start..=end, knots, line, sample(random));
        if track.road[start + 1..end].iter().zip(&base.road[start + 1..end])
            .all(|(new, old)| new[..2] == old[..2]) { continue; }
        let mode = (variant / 2) % 6;
        let lateral = grip[0] * [0.42, 0.64, 0.83, 1.02][variant % 4];
        let decel = grip[1] * [0.35, 0.59, 0.78, 0.96][(variant / 3) % 4];
        if mode != 5 {
            plan = cold_robust::controller_pedals(&plan, a, b);
            envelope(&mut track, metres, start, end, lateral, decel, if mode == 0 { 1. } else { 0.70 });
        }
        let gas = |from, to, throttle| RouteEdit(from, to, throttle, 0., false, 0., 0., 0., None, None);
        if mode == 1 {
            let to = b - distance * [0.06, 0.18, 0.30][variant % 3];
            plan = overlay_route(&plan, &[gas(a, to, 1.)]);
        } else if (2..=4).contains(&mode) {
            // Braking and release may move independently of the line and the
            // incumbent pedals. A pulse may be followed by coasting or power.
            let at = a + distance * (0.46 + sample(random) * 0.36);
            let release = (at + distance * (0.19 + sample(random) * 0.14)).min(b);
            let exit = (release + distance * (0.24 + sample(random) * 0.18)).min(b);
            let handbrake = mode == 4 && variant % 2 == 0;
            let clutch = if mode == 4 { (sample(random) + 1.) * 0.5 } else { 0. };
            let pressure = [0.27, 0.50, 0.75, 1.][variant % 4];
            let propulsion = [0., 0.25, 0.55, 1.][variant / 4 % 4];
            let edits = [
                gas(a, at, 1.),
                RouteEdit(at, release, propulsion, pressure, handbrake, 0., clutch, 0., None, None),
                gas(release, exit, if mode == 3 { 0. } else { 1. }),
            ];
            let edits: Vec<_> = edits.into_iter().filter(|edit| edit.0 < edit.1).collect();
            plan = overlay_route(&plan, &edits);
        }
    }
    (track, plan)
}

pub(in crate::rollout::aggressive) fn coupled_trial(base: &Track, incumbent: &[RouteEdit], corridor: &Corridor, metres: &[f32],
                            span: Span, member: usize, wave: usize, grip: [f32; 2],
                            max_gear: usize, random: &mut u64) -> (Track, Vec<RouteEdit>) {
    let mut track = base.clone();
    let [start, end] = [span.start, span.end];
    let [a, b] = [start as f32, end as f32];
    let width = b - a;
    let mode = member % 5;
    let variant = member / 5 + wave * 11;
    let at = |fraction: f32| a + width * fraction;
    let from = at([0., 0.08, 0.18, 0.29][variant % 4]);
    let to = at([0.76, 0.88, 0.96, 1.][variant / 4 % 4]);
    let strength = [0.30, 0.64, 1.][variant / 3 % 3];
    // Vary the complete window so that an alternative entry can carry
    // momentum through both bends. Preserve stationary and corridor bounds.
    let knots = [a, at(0.23), at(0.5), at(0.77), b];
    let line = std::array::from_fn(|_| sample(random) * strength);
    corridor.solve(&mut track, start..=end, knots, line, sample(random));
    let downstream = (from.ceil() as usize).min(end);
    if track.road[downstream..end].iter().zip(&base.road[downstream..end])
        .all(|(new, old)| new[..2] == old[..2]) { return (base.clone(), incumbent.to_vec()); }
    let span_m = (metres[end] - metres[start]).max(1.);
    if (variant + mode) % 3 == 0 {
        envelope(&mut track, metres, start, end, grip[0] * [0.62, 0.78, 0.94][variant % 3],
            grip[1] * [0.54, 0.74, 0.96][variant / 3 % 3], 0.85);
    } else {
        let lift = [1.2, 2.6, 4.0, 6.0][variant / 2 % 4];
        for i in start + 1..end {
            let edge = (metres[i] - metres[start]).min(metres[end] - metres[i]);
            track.road[i][4] += (edge * 7. / span_m).min(1.) * lift;
        }
    }

    let plan = release_controls(incumbent, a, b);
    if mode == 0 { return (track, plan); }

    let gear = (variant % 4 != 0).then(|| GearRequest::Spatial((2 + variant / 2 % max_gear.saturating_sub(1).max(1)).min(max_gear) as u8));
    let gas = |from, to| RouteEdit(from, to, 1., 0., false, 0., 0., 0., gear, None);
    if mode == 1 { return (track, overlay_route(&plan, &[gas(from, to)])); }
    let room = to - from;
    let brake_at = from + room * [0.23, 0.40, 0.56, 0.70][variant / 2 % 4];
    let release = brake_at + (to - brake_at) * [0.16, 0.31, 0.50, 0.67][variant / 5 % 4];
    let brake = [0.4, 0.7, 1.][variant % 3];
    let propulsion = [0., 0.25, 0.55, 1.][variant / 3 % 4];
    let handbrake = mode == 4 && variant % 2 == 0;
    let clutch = if mode == 4 { [0.0, 0.35, 0.7][variant / 3 % 3] } else { 0. };
    let taper = brake_at + (release - brake_at) * 0.68;
    let schedule = [gas(from, brake_at),
        RouteEdit(brake_at, taper, propulsion, brake, handbrake, 0., clutch, 0., gear, None),
        RouteEdit(taper, release, propulsion, if mode == 3 { 0. } else { 0.35 * brake }, false, 0., 0., 0., gear, None),
        gas(release, to)];
    (track, overlay_route(&plan, &schedule))
}

#[cfg(test)]
#[test]
fn event_windows_keep_prominent_landmarks_and_cover_the_route() {
    let selected = select_landmarks(vec![(3, 7), (12, 1), (14, 7), (18, 5), (36, 4), (88, 2), (122, 7)], 125, 62);
    assert_eq!(selected, [0, 14, 36, 88, 125]);
    let narrow = spans(&selected, 0);
    let wide = spans(&selected, 2);
    assert_eq!(narrow.iter().map(|s| [s.start, s.middle, s.end]).collect::<Vec<_>>(),
        [[0, 14, 36], [14, 36, 88], [36, 88, 125]]);
    assert_eq!([wide[1].start, wide[1].middle, wide[1].end], [0, 36, 125]);
    assert_eq!(select_landmarks(vec![], 125, 48), [0, 48, 125]);
    assert!(spans(&select_landmarks(vec![], 10, 5), 0).is_empty());
}

#[cfg(test)]
#[test]
fn continuation_releases_old_steering_pedals_and_gear_through_the_next_corner() {
    let span = Span { start: 10, middle: 20, end: 30 };
    let turns = [
        Sector { start: 18, end: 34, turn: [25., 32.], apex_knots: [18., 25., 28., 32., 34.] },
        Sector { start: 31, end: 60, turn: [39., 48.], apex_knots: [31., 39., 44., 48., 56.] },
    ];
    let end = continuation_end(span, &turns, 80);
    assert_eq!(end, 56);
    let inherited = RouteEdit(0., 70., 0.9, 0.2, true, 0.12, 0.4, 0.25, Some(GearRequest::Spatial(2)), None);
    assert!(release_controls(&[inherited], 10., end as f32) == [
        RouteEdit(0., 10., 0.9, 0.2, true, 0.12, 0.4, 0.25, Some(GearRequest::Spatial(2)), None),
        RouteEdit(56., 70., 0.9, 0.2, true, 0.12, 0.4, 0.25, Some(GearRequest::Spatial(2)), None),
    ]);
}

#[test]
fn a_changed_approach_keeps_only_new_downstream_actions() {
    let row = [0., 0., 0., 1., 15.];
    let base = Track { road: vec![row; 31], edges: vec![[-3., 3.]; 31], wheels: [[0.; 2]; WHEELS],
        offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(30) };
    let first = RouteEdit(1., 9., 1., 0., false, 0., 0., 0., None, None);
    let old = RouteEdit(12., 20., 0., 0.5, true, 0.12, 0.4, 0., Some(GearRequest::Spatial(2)), None);
    let late = RouteEdit(24., 29., 1., 0., false, 0., 0., 0., None, None);
    let new_gear = Some(GearRequest::Spatial(3));
    let inherited = vec![first, old, late];
    let mut candidate = overlay_shift(&inherited, 15., 18., 3);
    let mut changed = base.clone();
    changed.road[6][0] = 0.2;
    changed.road[6][4] = 16.;
    regenerate_suffix(&base, &mut changed, &[17.; 31], &inherited, &mut candidate);
    assert!(candidate == [
        RouteEdit(1., 6., 1., 0., false, 0., 0., 0., None, None),
        RouteEdit(15., 18., -1., 0., false, 0., 0., 0., new_gear, None),
    ]);
    assert_eq!(changed.road[6][4], 16.);
    assert_eq!(changed.road[7][4], 17.);
    assert_eq!(changed.road[25][4], 17.);

    let mut changed = base.clone();
    let mut candidate = overlay_shift(&inherited, 15., 18., 3);
    let gear_only = candidate.clone();
    regenerate_suffix(&base, &mut changed, &[17.; 31], &inherited, &mut candidate);
    assert!(candidate == gear_only);
    assert_eq!(changed.road, base.road);

    let mut candidate = release_controls(&inherited, 12., 20.);
    regenerate_suffix(&base, &mut changed, &[17.; 31], &inherited, &mut candidate);
    assert!(candidate == inherited);

    changed.road[6][4] = 16.;
    regenerate_suffix(&base, &mut changed, &[17.; 31], &inherited, &mut candidate);
    assert_eq!(changed.road, base.road);
}
