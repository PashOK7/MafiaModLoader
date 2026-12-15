use super::*;
use crate::fleet_speed::{LoadedGrip, surface_grades};
use std::ops::RangeInclusive;

pub(super) struct Corridor {
    pub(super) sections: Vec<[f64; 5]>,
    edges: Vec<[f64; 2]>,
    footprint: [f64; 2],
    guide: Vec<f64>,
    grip: LoadedGrip,
    surface: Vec<[f64; 2]>,
}

impl Corridor {
    // The reference and the ribbon must move together along the survey normal.
    pub(super) fn shift_station(&self, track: &mut Track, i: usize, delta: f32) {
        let [x, z, nx, nz, _] = self.sections[i];
        let lo = self.edges[i][0] - self.footprint[0];
        let hi = self.edges[i][1] - self.footprint[1];
        let current = self.edges[i][0] - f64::from(track.edges[i][0]);
        let offset = (current + f64::from(delta)).clamp(lo, hi);
        track.road[i][0] = (x + nx * offset) as f32;
        track.road[i][1] = (z + nz * offset) as f32;
        track.edges[i] = self.edges[i].map(|edge| (edge - offset) as f32);
    }

    pub(super) fn gate(&self, i: usize) -> crate::route_bound::Gate {
        crate::route_bound::Gate::sector(self.sections[i], self.edges[i])
    }

    pub(super) fn from_survey(survey: &crate::fleet::ProfileInput, scene: &Scene) -> Result<Self, &'static str> {
        Self::from_ribbon(&survey.road, crate::fleet::asphalt_bounds(survey)?, &survey.wheels, &[], scene)
    }

    pub(super) fn from_ribbon(road: &[[f64; 5]], edges: Vec<[f64; 2]>, wheels: &[[f64; 2]; WHEELS],
                              surface: &[[f64; 2]], scene: &Scene)
        -> Result<Self, &'static str>
    {
        if road.len() < 4 || road.len() != edges.len() { return Err("invalid surveyed ribbon"); }
        let footprint = [
            wheels.iter().map(|w| w[1]).fold(0., f64::min),
            wheels.iter().map(|w| w[1]).fold(0., f64::max),
        ];
        let mut feasible: Vec<_> = edges.iter().map(|edge| {
            [edge[0] - footprint[0], edge[1] - footprint[1]]
        }).collect();
        if !feasible.iter().all(|b| b[0].is_finite() && b[1].is_finite() && b[0] <= b[1]) {
            return Err("vehicle footprint does not fit the corridor");
        }
        if feasible[0][0] <= 0. && feasible[0][1] >= 0. { feasible[0] = [0., 0.]; }
        let guide = crate::fleet::lap_line(road, &feasible, 0.);
        let surface = if surface.len() == road.len() { surface.to_vec() } else { Vec::new() };
        Ok(Self { sections: road.to_vec(), edges, footprint, guide, grip: scene.loaded_pace_grip(), surface })
    }

    pub(super) fn grades(&self, track: &Track, range: RangeInclusive<usize>) -> Vec<[f64; 2]> {
        if self.surface.is_empty() { return Vec::new(); }
        let (points, offsets): (Vec<_>, Vec<_>) = track.road[range.clone()].iter().zip(&self.sections[range.clone()])
            .map(|(row, &[x, z, nx, nz, _])| {
                let point = [f64::from(row[0]), f64::from(row[1])];
                (point, (point[0] - x) * nx + (point[1] - z) * nz)
            }).unzip();
        surface_grades(&self.surface[range], &offsets, &points, 2)
    }

    pub(super) fn solve(
        &self, track: &mut Track, window: RangeInclusive<usize>, knots: [f32; 5],
        bias: [f32; 3], relaxation: f32,
    ) {
        self.solve_width(track, window, knots, bias, relaxation, 0.65);
    }

    pub(super) fn solve_width(
        &self, track: &mut Track, window: RangeInclusive<usize>, knots: [f32; 5],
        bias: [f32; 3], relaxation: f32, width: f64,
    ) {
        self.solve_preferences(track, window, knots, [0., bias[0], bias[1], bias[2], 0.], relaxation, width, 0.);
    }

    pub(super) fn solve_preferences<const N: usize>(
        &self, track: &mut Track, window: RangeInclusive<usize>, knots: [f32; N],
        preferred: [f32; N], relaxation: f32, width: f64, shortening: f64,
    ) {
        let start = *window.start();
        let end = *window.end();
        let count = window.clone().count();
        if count < 5 { return; }
        let bounds: Vec<_> = self.edges[window.clone()].iter().map(|edge| {
            [edge[0] - self.footprint[0], edge[1] - self.footprint[1]]
        }).collect();
        if bounds.iter().any(|b| b[0] > b[1]) { return; }
        let mut offsets = Vec::with_capacity(count);
        let mut goals = Vec::with_capacity(count);
        let mut points = Vec::<[f64; 2]>::with_capacity(count);
        for (local, i) in window.clone().enumerate() {
            let [x, z, nx, nz, _] = self.sections[i];
            let [lo, hi] = bounds[local];
            let direction = f64::from(sample_knots(knots, preferred, i as f32));
            let guide = self.guide[i].clamp(lo, hi);
            let neighbours = &self.edges[i.saturating_sub(2)..=(i + 2).min(self.edges.len() - 1)];
            let scale = neighbours.iter().map(|edge| edge[1] - edge[0] - (self.footprint[1] - self.footprint[0]))
                .fold(f64::INFINITY, f64::min) * width;
            let room = if direction < 0. { guide - lo } else { hi - guide };
            let target = guide + direction * room.min(scale);
            let fixed = i < start + 2 || i + 2 > end;
            let point = if fixed {
                [f64::from(track.road[i][0]), f64::from(track.road[i][1])]
            } else {
                [x + target * nx, z + target * nz]
            };
            offsets.push(target);
            goals.push(target);
            points.push(point);
        }
        let pull = 0.15 + (1. + f64::from(relaxation)).powi(2) * 0.65;
        let distance_weight = if shortening > 0. {
            let length = self.sections[window.clone()].windows(2)
                .map(|pair| (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1])).sum::<f64>();
            shortening * length / (count - 1) as f64
        } else { 0. };
        // Minimize squared second differences in world space, plus a small
        // pull toward the candidate's positions across the feasible corridor.
        // The clamp projects each coordinate step back into the wheel margin.
        for pass in 0..28 {
            for j in 2..count - 2 {
                let i = if pass % 2 == 0 { j } else { count - 1 - j };
                let [x, z, nx, nz, _] = self.sections[start + i];
                let gradient = |axis| 6. * points[i][axis]
                    - 4. * (points[i - 1][axis] + points[i + 1][axis])
                    + points[i - 2][axis] + points[i + 2][axis];
                let normal_squared = nx * nx + nz * nz;
                let mut g = nx * gradient(0) + nz * gradient(1) + pull * (offsets[i] - goals[i]);
                let mut curvature = 6. * normal_squared + pull;
                if distance_weight > 0. {
                    for neighbour in [points[i - 1], points[i + 1]] {
                        let dx = points[i][0] - neighbour[0];
                        let dz = points[i][1] - neighbour[1];
                        let weight = distance_weight / dx.hypot(dz).max(0.01);
                        g += weight * (nx * dx + nz * dz);
                        curvature += weight * normal_squared;
                    }
                }
                let [lo, hi] = bounds[i];
                let d = (offsets[i] - g / curvature).clamp(lo, hi);
                offsets[i] = d;
                points[i] = [x + d * nx, z + d * nz];
            }
        }
        for i in start + 2..end - 1 {
            let [x, z] = points[i - start];
            let d = offsets[i - start];
            track.road[i][0] = x as f32;
            track.road[i][1] = z as f32;
            track.edges[i] = self.edges[i].map(|edge| (edge - d) as f32);
        }
    }

    pub(super) fn speed(
        &self, track: &mut Track, window: RangeInclusive<usize>, knots: [f32; 5],
        bias: [f32; 3], physics: Option<[f32; 2]>,
    ) {
        let start = *window.start();
        let end = *window.end();
        let speeds = [0., 3. + bias[0] * 9., 3. + bias[1] * 10., 3. + bias[2] * 9., 0.];
        let mut targets: Vec<_> = window.clone().map(|i| {
            (track.road[i][4] + sample_knots(knots, speeds, i as f32)).max(0.)
        }).collect();
        if let Some([lateral, braking]) = physics {
            let demand = [0.9 + f64::from(lateral) * 0.35, 0.9 + f64::from(braking) * 0.30];
            let grade_start = start.saturating_sub(2);
            let grades = self.grades(track, grade_start..=(end + 2).min(track.road.len() - 1));
            let mut envelope = vec![0.; targets.len()];
            envelope[end - start] = track.road[end][4];
            for i in (start..end).rev() {
                let a = track.road[i.saturating_sub(3)];
                let b = track.road[i];
                let c = track.road[(i + 3).min(track.road.len() - 1)];
                let [ax, az] = [b[0] - a[0], b[1] - a[1]];
                let [cx, cz] = [c[0] - b[0], c[1] - b[1]];
                let curvature = 2. * (az * cx - ax * cz)
                    / (ax.hypot(az) * cx.hypot(cz) * (ax + cx).hypot(az + cz)).max(0.001);
                let next = track.road[i + 1];
                let distance = (next[0] - b[0]).hypot(next[1] - b[1]);
                envelope[i - start] = self.grip.corner_approach_speed(f64::from(envelope[i - start + 1]),
                    f64::from(distance), f64::from(curvature), demand,
                    grades.get(i - grade_start).copied().unwrap_or_default()) as f32;
            }
            for (i, target) in targets.iter_mut().enumerate() {
                let span = (end - start) as f32;
                let blend = (6. * i.min(end - start - i) as f32 / span).min(1.);
                *target += (envelope[i] - *target) * (0.45 * blend);
            }
        }
        for (i, speed) in window.zip(targets) { track.road[i][4] = speed; }
    }
}

fn sample_knots<const N: usize>(knots: [f32; N], values: [f32; N], station: f32) -> f32 {
    let segment = knots.partition_point(|&knot| knot <= station).saturating_sub(1).min(N - 2);
    let t = (station - knots[segment]) / (knots[segment + 1] - knots[segment]);
    let weight = t * t * (3. - 2. * t);
    values[segment] + (values[segment + 1] - values[segment]) * weight
}

#[cfg(test)]
mod tests {
    use super::*;

    fn grip() -> LoadedGrip {
        LoadedGrip { mass: 1000., static_load: [2500.; 4], aero_load: [0.; 4], tyres: [[0.8, 0.9, 25_000.]; 4] }
    }

    #[test]
    fn ignores_the_old_line_inside_the_same_corridor() {
        let sections: Vec<_> = (0..16).map(|i| [0., f64::from(i) * 2., 1., 0., 20.]).collect();
        let corridor = Corridor { sections: sections.clone(), edges: vec![[-4., 4.]; 16],
            footprint: [-0.8, 0.8], guide: vec![0.; 16], grip: grip(), surface: Vec::new() };
        let mut a = Track { road: sections.iter().map(|r| r.map(|v| v as f32)).collect(),
            edges: vec![[-4., 4.]; 16], wheels: [[0.; 2]; 4],
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(15) };
        let mut b = a.clone();
        b.road[8][0] = 2.25;
        b.edges[8] = [-6.25, 1.75];
        let knots = [2., 5., 8., 11., 14.];
        for track in [&mut a, &mut b] { corridor.solve(track, 2..=14, knots, [0.8, -0.8, 0.6], 0.); }
        assert_eq!(a.road, b.road);
        assert_eq!(a.edges, b.edges);
        for i in 2..=14 {
            assert!((a.road[i][0] + a.edges[i][0] + 4.).abs() < 1e-5);
            assert!((a.road[i][0] + a.edges[i][1] - 4.).abs() < 1e-5);
        }
    }

    #[test]
    fn straight_corner_envelope_preserves_high_speed() {
        let sections: Vec<_> = (0..16).map(|i| [0., f64::from(i) * 2., 1., 0., 55.]).collect();
        let corridor = Corridor { sections: sections.clone(), edges: vec![[-4., 4.]; 16],
            footprint: [-0.8, 0.8], guide: vec![0.; 16], grip: grip(), surface: Vec::new() };
        let mut track = Track { road: sections.iter().map(|r| r.map(|v| v as f32)).collect(),
            edges: vec![[-4., 4.]; 16], wheels: [[0.; 2]; 4],
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(15) };
        corridor.speed(&mut track, 2..=14, [2., 5., 8., 11., 14.], [0.; 3], Some([0.; 2]));
        assert!(track.road[8][4] >= 55.);
        assert_eq!(track.road[14][4], 55.);
    }

    #[test]
    fn compact_line_shortens_an_arc_and_keeps_the_same_interfaces() {
        let sections: Vec<_> = (0..16).map(|i| {
            let angle = f64::from(i) * 0.1;
            [30. * angle.cos(), 30. * angle.sin(), angle.cos(), angle.sin(), 20.]
        }).collect();
        let corridor = Corridor { sections: sections.clone(), edges: vec![[-4., 4.]; 16],
            footprint: [-0.8, 0.8], guide: vec![0.; 16], grip: grip(), surface: Vec::new() };
        let mut ordinary = Track { road: sections.iter().map(|r| r.map(|v| v as f32)).collect(),
            edges: vec![[-4., 4.]; 16], wheels: [[0.; 2]; 4],
            offset: 0., speed_offset: 0., shift_offset: 0., finish_index: Some(15) };
        let mut compact = ordinary.clone();
        let knots = [0., 4., 8., 12., 15.];
        corridor.solve_preferences(&mut ordinary, 0..=15, knots, [0.; 5], 0.3, 1., 0.);
        corridor.solve_preferences(&mut compact, 0..=15, knots, [0.; 5], 0.3, 1., 4.);
        let length = |track: &Track| track.road.windows(2)
            .map(|pair| (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1])).sum::<f32>();
        assert!(length(&compact) + 0.1 < length(&ordinary));
        assert_eq!(&compact.road[..2], &ordinary.road[..2]);
        assert_eq!(&compact.road[14..], &ordinary.road[14..]);
        for edges in &compact.edges {
            assert!(edges[0] <= -0.8 && edges[1] >= 0.8);
        }
    }
}
