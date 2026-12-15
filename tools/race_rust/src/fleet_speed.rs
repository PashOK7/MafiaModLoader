use serde::Deserialize;

#[derive(Clone, Deserialize)]
pub(crate) struct Drive {
    pub(crate) curve: [[f64; 2]; 5],
    pub(crate) ratios: Vec<[f64; 2]>,
    pub(crate) clutch_torque: f64,
    pub(crate) health: f64,
    pub(crate) mass_radius: f64,
    pub(crate) rolling: f64,
    pub(crate) aero: f64,
}

impl Drive {
    pub(crate) fn valid(&self) -> bool {
        self.mass_radius.is_finite()
            && self.mass_radius > 0.
            && [self.rolling, self.aero]
                .iter()
                .all(|f| f.is_finite() && *f >= 0.)
            && [self.clutch_torque, self.health]
                .iter()
                .all(|f| f.is_finite() && *f > 0.)
            && self.curve.iter().flatten().all(|f| f.is_finite())
            && self.curve.windows(2).all(|p| p[0][0] < p[1][0])
            && !self.ratios.is_empty()
            && self
                .ratios
                .iter()
                .flatten()
                .all(|f| f.is_finite() && *f > 0.)
    }

    pub(crate) fn acceleration(&self, speed_squared: f64) -> (f64, f64) {
        let speed = speed_squared.sqrt();
        let wheel = (1..=self.ratios.len()).map(|gear| self.wheel_torque(speed, gear)).fold(0., f64::max);
        (
            wheel / self.mass_radius,
            self.rolling + self.aero * speed_squared,
        )
    }

    pub(crate) fn wheel_torque(&self, speed: f64, gear: usize) -> f64 {
        let Some(&[ratio, divisor]) = gear.checked_sub(1).and_then(|index| self.ratios.get(index)) else { return 0.; };
        let rps = (speed * ratio / divisor).max(self.curve[0][0]);
        if rps > self.curve[4][0] { return 0.; }
        let i = self.curve.partition_point(|p| p[0] <= rps).clamp(1, 4);
        let [lo, a] = self.curve[i - 1];
        let [hi, b] = self.curve[i];
        let torque = a + (b - a) * (rps - lo) / (hi - lo);
        ratio * torque.min(self.clutch_torque) * self.health
    }

    pub(crate) fn redline_speed(&self) -> f64 {
        self.ratios.iter().map(|[ratio, divisor]| self.curve[4][0] * divisor / ratio).fold(0., f64::max)
    }
}

#[derive(Clone, Copy)]
pub(crate) struct Limit {
    pub curvature: f64,
    pub lateral: f64,
    pub braking: f64,
}

impl Limit {
    fn speed_squared(self) -> f64 {
        self.lateral / self.curvature.max(0.0008)
    }

    fn remaining(self, speed_squared: f64) -> f64 {
        let lateral_fraction = (self.curvature * speed_squared / self.lateral).min(1.);
        (1. - lateral_fraction * lateral_fraction).sqrt()
    }
}

// Both tyre constraints use midpoint squared speed on each segment. Solve the
// one-dimensional boundary directly, without quantising brake onset to a list
// of predetermined offsets.
fn boundary(mut low: f64, mut high: f64, feasible: impl Fn(f64) -> bool) -> f64 {
    if feasible(high) {
        return high;
    }
    for _ in 0..14 {
        let middle = (high + low) * 0.5;
        if feasible(middle) {
            low = middle;
        } else {
            high = middle;
        }
    }
    low
}

pub(crate) fn flying_braking_ceiling(stations: &[f64], limits: &[Limit]) -> Vec<f64> {
    let mut squared: Vec<_> = limits.iter().map(|limit| limit.speed_squared()).collect();
    for i in (0..squared.len() - 1).rev() {
        let next = squared[i + 1];
        let limit = limits[i];
        if squared[i] > next {
            let distance = stations[i + 1] - stations[i];
            squared[i] = boundary(next, squared[i], |entry| {
                // Leave room for the neutral drift and drag seen by the contact rollout.
                entry - next <= 2. * distance * limit.braking * limit.remaining((entry + next) * 0.5).max(0.24)
            });
        }
    }
    squared
}

pub(crate) struct ColdPace {
    stations: Vec<f64>,
    curvature: Vec<f64>,
}

pub(crate) type TyreProfile = [[f64; 3]; 4];

pub(crate) fn surface_grades(surface: &[[f64; 2]], offsets: &[f64], points: &[[f64; 2]], neighbours: usize) -> Vec<[f64; 2]> {
    let elevations: Vec<_> = surface.iter().zip(offsets).map(|([y, bank], offset)| y + bank * offset).collect();
    surface.iter().enumerate().map(|(i, _)| {
        let a = i.saturating_sub(neighbours);
        let b = (i + neighbours).min(points.len() - 1);
        let distance: f64 = points[a..=b].windows(2)
            .map(|ab| (ab[1][0] - ab[0][0]).hypot(ab[1][1] - ab[0][1])).sum();
        let bank = surface[a..=b].iter().map(|row| row[1]).sum::<f64>() / (b - a + 1) as f64;
        [(elevations[b] - elevations[a]) / distance.max(0.01), bank]
    }).collect()
}

fn grade_load(gravity: f64, [ahead, right]: [f64; 2]) -> [f64; 3] {
    [(1. + ahead * ahead + right * right).sqrt().recip(),
        -gravity * ahead / 1_f64.hypot(ahead), -gravity * right / 1_f64.hypot(right)]
}

pub(crate) struct LoadedGrip {
    pub(crate) mass: f64,
    pub(crate) static_load: [f64; 4],
    pub(crate) aero_load: [f64; 4],
    pub(crate) tyres: TyreProfile,
}

impl LoadedGrip {
    pub(crate) fn corner_approach_speed(&self, next: f64, distance: f64, curvature: f64,
                                       demand: [f64; 2], grade: [f64; 2]) -> f64 {
        let gravity = self.static_load.iter().sum::<f64>() / self.mass;
        let [normal, forward, sideways] = grade_load(gravity, grade);
        let brake_limit = self.tyres.iter().map(|row| row[2]).sum::<f64>() * demand[1] / self.mass;
        let next_squared = next * next;
        let upper = next_squared + 2. * distance * (brake_limit - forward).max(0.);
        let lateral = |speed_squared| self.acceleration(speed_squared, 0, normal, &self.tyres) * demand[0];
        boundary(0., upper, |speed_squared| {
            let outward = if curvature == 0. { sideways.abs() }
                else { curvature.abs() * speed_squared - curvature.signum() * sideways };
            if outward > lateral(speed_squared) { return false; }
            let middle = (speed_squared + next_squared) * 0.5;
            let lateral_fraction = ((curvature * middle - sideways).abs() / lateral(middle).max(0.001)).min(1.);
            let braking = self.acceleration(middle, 1, normal, &self.tyres) * demand[1]
                * (1. - lateral_fraction.powi(2)).sqrt();
            speed_squared - next_squared <= 2. * distance * (braking - forward).max(0.)
        }).sqrt()
    }

    fn acceleration(&self, speed2: f64, direction: usize, normal_scale: f64, tyres: &TyreProfile) -> f64 {
        (0..4).map(|i| {
            let load = normal_scale * self.static_load[i] + speed2 * self.aero_load[i];
            (load * tyres[i][direction]).min(tyres[i][2])
        }).sum::<f64>() / self.mass
    }
}

impl ColdPace {
    pub(crate) fn new(points: &[[f64; 2]]) -> Self {
        let mut stations = vec![0.];
        for pair in points.windows(2) {
            let ds = (pair[1][0] - pair[0][0]).hypot(pair[1][1] - pair[0][1]);
            stations.push(stations.last().unwrap() + ds.max(0.01));
        }
        let sample = |s: f64| {
            let s = s.clamp(0., *stations.last().unwrap());
            let i = stations.partition_point(|&at| at <= s).saturating_sub(1).min(points.len() - 2);
            let t = (s - stations[i]) / (stations[i + 1] - stations[i]);
            std::array::from_fn::<_, 2, _>(|axis| points[i][axis] + t * (points[i + 1][axis] - points[i][axis]))
        };
        let curvature = points.iter().zip(&stations).map(|(&p, &s)| {
            let mut scales = [5., 10., 20.].map(|radius| {
                let a = sample(s - radius);
                let b = sample(s + radius);
                let [ax, az] = [p[0] - a[0], p[1] - a[1]];
                let [bx, bz] = [b[0] - p[0], b[1] - p[1]];
                2. * (az * bx - ax * bz)
                    / (ax.hypot(az) * bx.hypot(bz) * (ax + bx).hypot(az + bz)).max(0.001)
            });
            scales.sort_unstable_by(|a, b| a.abs().total_cmp(&b.abs()));
            scales[1]
        }).collect();
        Self { stations, curvature }
    }

    pub(crate) fn caps(&self, drive: &Drive, [lateral, braking]: [f64; 2]) -> (Vec<f64>, f64) {
        let limits: Vec<_> = self.curvature.iter().map(|value| Limit { curvature: value.abs(), lateral, braking }).collect();
        let caps = flying_braking_ceiling(&self.stations, &limits);
        let mut speed2 = 1.0;
        let mut elapsed = 0.;
        let mut speeds = vec![1.];
        for (pair, &cap) in self.stations.windows(2).zip(&caps[1..]) {
            let ds = pair[1] - pair[0];
            let (push, drag) = drive.acceleration(speed2);
            let next = cap.min(speed2 + 2. * ds * (push - drag).clamp(0., 7.));
            elapsed += 2. * ds / (speed2.sqrt() + next.sqrt()).max(0.1);
            speed2 = next;
            speeds.push(speed2.sqrt());
        }
        // Compensate part of the controller's speed preview. The forward
        // power estimate ranks seeds and estimates the offset, never a speed cap.
        let last = self.stations.len() - 1;
        let speeds = self.stations.iter().zip(speeds).map(|(&s, speed)| {
            let at = (s - 0.18 * speed).max(0.);
            let i = self.stations.partition_point(|&p| p <= at).saturating_sub(1).min(last - 1);
            let t = (at - self.stations[i]) / (self.stations[i + 1] - self.stations[i]);
            (caps[i] + t * (caps[i + 1] - caps[i])).sqrt()
        }).collect();
        (speeds, elapsed)
    }

    pub(crate) fn loaded_trajectory(&self, drive: &Drive, grip: &LoadedGrip, demand: [f64; 2],
                                    grades: &[[f64; 2]], tyre_profile: &[TyreProfile]) -> (Vec<f64>, Vec<f64>) {
        self.loaded_trajectory_bounded(drive, grip, demand, grades, tyre_profile, &[])
    }

    fn loaded_trajectory_bounded(&self, drive: &Drive, grip: &LoadedGrip, demand: [f64; 2],
                                 grades: &[[f64; 2]], tyre_profile: &[TyreProfile], additional: &[f64])
        -> (Vec<f64>, Vec<f64>)
    {
        let top_speed = drive.redline_speed();
        let gravity = grip.static_load.iter().sum::<f64>() / grip.mass;
        let surface: Vec<_> = (0..self.curvature.len()).map(|i| {
            grade_load(gravity, grades.get(i).copied().unwrap_or_default())
        }).collect();
        let acceleration = |i: usize, v2: f64, direction| {
            grip.acceleration(v2, direction, surface[i][0], tyre_profile.get(i).unwrap_or(&grip.tyres))
        };
        let lateral = |i: usize, v2: f64| acceleration(i, v2, 0) * demand[0];
        let remaining = |i: usize, v2: f64| {
            let required = (self.curvature[i] * v2 - surface[i][2]).abs();
            (1. - (required / lateral(i, v2).max(0.001)).min(1.).powi(2)).sqrt()
        };
        let mut caps: Vec<_> = self.curvature.iter().enumerate().map(|(i, &curvature)| {
            let upper = additional.get(i).copied().unwrap_or(top_speed).min(top_speed).powi(2);
            if curvature.abs() < 1e-8 { return upper; }
            boundary(0., upper, |v2| {
                // With helpful banking, the feasible band can start above zero.
                // The ceiling bounds the outward demand at the upper end of that band.
                curvature.abs() * v2 - surface[i][2] * curvature.signum() <= lateral(i, v2)
            })
        }).collect();
        for i in (0..caps.len() - 1).rev() {
            let next = caps[i + 1];
            if caps[i] <= next { continue; }
            let ds = self.stations[i + 1] - self.stations[i];
            caps[i] = boundary(next, caps[i], |entry| {
                let v2 = (entry + next) * 0.5;
                let deceleration = acceleration(i, v2, 1) * demand[1] * remaining(i, v2);
                let (_, drag) = drive.acceleration(v2);
                entry - next <= 2. * ds * (deceleration + drag - surface[i][1]).max(0.)
            });
        }
        let mut speed2 = 0.;
        let mut speeds = vec![0.];
        for i in 1..caps.len() {
            let (push, drag) = drive.acceleration(speed2);
            let ds = self.stations[i] - self.stations[i - 1];
            let available = acceleration(i - 1, speed2, 1) * remaining(i - 1, speed2);
            let acceleration = push.min(available) - drag + surface[i - 1][1];
            speed2 = caps[i].min((speed2 + 2. * ds * acceleration).max(0.));
            speeds.push(speed2.sqrt());
        }
        (caps, speeds)
    }

    pub(crate) fn loaded_caps(&self, drive: &Drive, grip: &LoadedGrip, demand: [f64; 2], preview_s: f64,
                              grades: &[[f64; 2]]) -> Vec<f64> {
        self.loaded_caps_on_surface(drive, grip, demand, preview_s, grades, &[])
    }

    pub(crate) fn loaded_caps_on_surface(&self, drive: &Drive, grip: &LoadedGrip, demand: [f64; 2], preview_s: f64,
                                        grades: &[[f64; 2]], tyre_profile: &[TyreProfile]) -> Vec<f64> {
        let (caps, speeds) = self.loaded_trajectory(drive, grip, demand, grades, tyre_profile);
        self.preview_caps(caps, speeds, preview_s)
    }

    pub(crate) fn tracking_caps(&self, drive: &Drive, grip: &LoadedGrip, grades: &[[f64; 2]],
                                 additional: &[f64], preview_s: f64) -> Vec<f64> {
        let (caps, speeds) = self.loaded_trajectory_bounded(drive, grip, [1.; 2], grades, &[], additional);
        self.preview_caps(caps, speeds, preview_s)
    }

    fn preview_caps(&self, caps: Vec<f64>, speeds: Vec<f64>, preview_s: f64) -> Vec<f64> {
        let last = caps.len() - 1;
        self.stations.iter().zip(speeds).map(|(&s, speed)| {
            let at = (s - preview_s * speed).max(0.);
            let i = self.stations.partition_point(|&p| p <= at).saturating_sub(1).min(last - 1);
            let t = (at - self.stations[i]) / (self.stations[i + 1] - self.stations[i]);
            (caps[i] + t * (caps[i + 1] - caps[i])).sqrt().max(0.1)
        }).collect()
    }

    pub(crate) fn loaded_trip(&self, drive: &Drive, grip: &LoadedGrip, demand: [f64; 2],
                              grades: &[[f64; 2]], timed: [usize; 2]) -> (f64, f64) {
        let (_, speeds) = self.loaded_trajectory(drive, grip, demand, grades, &[]);
        let [start, finish] = timed;
        let lap = (start..finish).map(|i| {
            2. * (self.stations[i + 1] - self.stations[i]) / (speeds[i] + speeds[i + 1]).max(0.1)
        }).sum();
        (speeds[start], lap)
    }
}

pub(crate) fn cold_pace_grips(lateral: f64, braking: f64) -> [[f64; 2]; 4] {
    std::array::from_fn(|i| [[0.45, 0.58][i / 2] * lateral, [0.45, 0.62][i % 2] * braking])
}

pub(crate) fn solve(
    road: &mut [[f64; 5]],
    stations: &[f64],
    limits: &[Limit],
    drive: &Drive,
) -> f64 {
    let mut squared: Vec<_> = limits.iter().map(|limit| limit.speed_squared()).collect();
    for i in (0..squared.len() - 1).rev() {
        let step = 2. * (stations[i + 1] - stations[i]);
        let next = squared[i + 1];
        let limit = limits[i];
        if squared[i] > next {
            squared[i] = boundary(next, squared[i], |entry| {
                entry - next <= step * limit.braking * limit.remaining((entry + next) * 0.5)
            });
        }
    }

    squared[0] = 0.;
    let mut time = 0.;
    for i in 0..squared.len() - 1 {
        let step = 2. * (stations[i + 1] - stations[i]);
        let entry = squared[i];
        let limit = limits[i];
        let (wheel, resistance) = drive.acceleration(entry);
        if squared[i + 1] > entry {
            squared[i + 1] = boundary(entry, squared[i + 1], |exit| {
                let traction = limit.braking * limit.remaining((entry + exit) * 0.5);
                exit - entry <= step * (wheel.min(traction) - resistance).max(0.)
            });
        }
        let sum = entry.sqrt() + squared[i + 1].sqrt();
        if sum == 0. {
            return f64::INFINITY;
        }
        time += step / sum;
    }
    for (row, value) in road.iter_mut().zip(squared) {
        row[4] = value.sqrt();
    }
    time
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tyre_capacity_accounts_for_aero_load_and_each_force_cap() {
        let grip = LoadedGrip { mass: 1000., static_load: [2500.; 4], aero_load: [0.75, 0.75, 0.25, 0.25],
            tyres: [[1.6, 1.8, 4500.]; 4] };
        assert_eq!(grip.acceleration(0., 0, 1., &grip.tyres), 16.);
        assert!((grip.acceleration(1000., 0, 1., &grip.tyres) - 17.8).abs() < 1e-10);
        assert_eq!(grip.acceleration(10000., 1, 1., &grip.tyres), 18.);
    }

    #[test]
    fn supportive_bank_raises_the_ceiling_and_reverse_bank_lowers_it() {
        let pace = ColdPace { stations: vec![0., 40., 80.], curvature: vec![0.028; 3] };
        let drive = Drive { curve: [[10., 200.], [25., 200.], [50., 200.], [100., 200.], [160., 200.]],
            ratios: vec![[2., 1.]], clutch_torque: 200., health: 1., mass_radius: 300., rolling: 0., aero: 0. };
        let grip = LoadedGrip { mass: 1000., static_load: [2500.; 4], aero_load: [0.; 4],
            tyres: [[1., 1., 12000.]; 4] };
        let ceiling = |right| pace.loaded_caps(&drive, &grip, [1., 1.], 0., &[[0., right]; 3])[1];
        assert!(ceiling(-0.2) > ceiling(0.));
        assert!(ceiling(0.) > ceiling(0.2));
        let mut tyres = [grip.tyres; 3];
        tyres[1][2][0] *= 0.35;
        let mapped = pace.loaded_caps_on_surface(&drive, &grip, [1., 1.], 0., &[], &tyres);
        assert!(mapped[1] < ceiling(0.));
        assert_eq!(mapped[2], ceiling(0.));
    }

    #[test]
    fn flying_ceiling_keeps_full_straight_braking_capacity() {
        let stations = [0., 50., 100., 110.];
        let straight = Limit { curvature: 0., lateral: 8., braking: 10. };
        let corner = Limit { curvature: 0.05, ..straight };
        let caps = flying_braking_ceiling(&stations, &[straight, straight, straight, corner]);
        assert!((caps[2] - 360.).abs() < 1.);
        assert!((caps[1] - caps[2] - 1000.).abs() < 1.);
        assert!((caps[0] - caps[1] - 1000.).abs() < 1.);
    }

    #[test]
    fn cold_pace_keeps_a_sustained_turn_and_rejects_one_short_curvature_spike() {
        let mut straight: Vec<_> = (0..=100).map(|s| [f64::from(s), 0.]).collect();
        straight[50][1] = 0.5;
        let kink = ColdPace::new(&straight);
        assert!(kink.curvature[50].abs() < 0.012 && kink.curvature[50].abs() > 0.005);

        for steps in [60, 120] {
            let circle: Vec<_> = (0..=steps).map(|i| {
                let angle = 2. * f64::from(i) / f64::from(steps);
                [30. * angle.sin(), 30. * (1. - angle.cos())]
            }).collect();
            let turn = ColdPace::new(&circle);
            assert!((turn.curvature[steps as usize / 2].abs() - 1. / 30.).abs() < 0.001);
        }
    }

    #[test]
    fn solves_launch_and_braking_for_a_constrained_corner() {
        let drive = Drive {
            curve: [
                [10., 200.],
                [25., 200.],
                [50., 200.],
                [100., 200.],
                [160., 200.],
            ],
            ratios: vec![[10., 3.]],
            clutch_torque: 500.,
            health: 1.,
            mass_radius: 400.,
            rolling: 0.,
            aero: 0.,
        };
        let stations: Vec<_> = (0..80).map(|i| f64::from(i) * 2.).collect();
        let mut road = vec![[0.; 5]; stations.len()];
        let limits: Vec<_> = stations
            .iter()
            .map(|s| Limit {
                curvature: if *s >= 120. { 0.05 } else { 0. },
                lateral: 8.,
                braking: 8.,
            })
            .collect();
        assert!(solve(&mut road, &stations, &limits, &drive).is_finite());
        assert_eq!(road[0][4], 0.);
        assert!((road[1][4] - 20_f64.sqrt()).abs() < 0.01);
        assert!(road[55][4] > road[60][4]);
        assert!((road[60][4] - 160_f64.sqrt()).abs() < 0.01);
        for (i, pair) in road.windows(2).enumerate() {
            let entry = pair[0][4].powi(2);
            let exit = pair[1][4].powi(2);
            let allowed = limits[i].braking * limits[i].remaining((entry + exit) * 0.5);
            assert!((entry - exit).abs() <= 4. * allowed + 1e-9);
        }
    }

    #[test]
    fn corner_approach_counts_downforce_at_the_proposed_speed() {
        let mut grip = LoadedGrip { mass: 1000., static_load: [2500.; 4], aero_load: [0.; 4],
            tyres: [[1., 1., 25_000.]; 4] };
        let base = grip.corner_approach_speed(53., 2., 0.005, [1.; 2], [0.; 2]);
        grip.aero_load = [0.7; 4];
        let with_downforce = grip.corner_approach_speed(53., 2., 0.005, [1.; 2], [0.; 2]);
        assert!((base - 2000_f64.sqrt()).abs() < 0.01);
        assert!(with_downforce > 53.);
    }

    #[test]
    fn downhill_leaves_less_braking_room_at_the_same_continuation_speed() {
        let grip = LoadedGrip { mass: 1000., static_load: [2500.; 4], aero_load: [0.; 4],
            tyres: [[1., 1., 10_000.]; 4] };
        let downhill = grip.corner_approach_speed(20., 20., 0., [1.; 2], [-0.12, 0.]);
        let flat = grip.corner_approach_speed(20., 20., 0., [1.; 2], [0.; 2]);
        let uphill = grip.corner_approach_speed(20., 20., 0., [1.; 2], [0.12, 0.]);
        assert!(downhill < flat && flat < uphill);
    }
}
