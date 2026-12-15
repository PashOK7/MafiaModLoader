use crate::pose::V3;
use std::collections::HashMap;

fn length(squared: f32) -> f32 {
    if squared < 1e-8 { 0.0 } else { squared.sqrt() }
}

fn length_xyz([x, y, z]: V3) -> f32 {
    length((x * x + y * y) + z * z)
}

fn length_yzx([x, y, z]: V3) -> f32 {
    length((y * y + z * z) + x * x)
}

fn angle_cosine(a: V3, b: V3) -> f32 {
    let denominator = length_xyz(a) * length_xyz(b);
    if denominator >= 1e-8 {
        (((a[0] * b[0] + a[2] * b[2]) + a[1] * b[1]) / denominator).clamp(-1.0, 1.0)
    } else {
        1.0
    }
}

fn min(a: f32, b: f32) -> f32 {
    if a.is_nan() || b.is_nan() {
        f32::NAN
    } else {
        a.min(b)
    }
}

fn max(a: f32, b: f32) -> f32 {
    if a.is_nan() || b.is_nan() {
        f32::NAN
    } else {
        a.max(b)
    }
}

pub fn tyre(
    velocity: V3,
    rolling: V3,
    load: f32,
    thrust: f32,
    rolling_ratio: f32,
    long_limit: f32,
    side_limit: f32,
    full_grip_sine: f32,
) -> V3 {
    tyre_with_brakes(
        velocity,
        rolling,
        load,
        thrust,
        rolling_ratio,
        long_limit,
        side_limit,
        full_grip_sine,
        0.,
        0.,
        None,
    ).0
}

pub(crate) fn tyre_with_brakes(
    velocity: V3,
    rolling: V3,
    load: f32,
    thrust: f32,
    rolling_ratio: f32,
    long_limit: f32,
    side_limit: f32,
    full_grip_sine: f32,
    service: f32,
    parking: f32,
    native_drive_cap: Option<bool>,
) -> (V3, f32, bool) {
    let speed = (velocity[2] * rolling[2] + velocity[1] * rolling[1]) + velocity[0] * rolling[0];
    let across = std::array::from_fn(|i| speed * rolling[i] - velocity[i]);
    let reciprocal = 1.0 / max(1.0, length_yzx(across));
    let cosine = angle_cosine(rolling, velocity);
    let sine = ((1.0 - cosine) * (1.0 + cosine)).sqrt();
    let [vx, vy, vz] = velocity;
    // Move sets wheel flag 0x100 above this slip angle and contact speed.
    let side_skid = parking < 0.001 && sine > 0.6 && (vx * vx + vy * vy) + vz * vz > 225.;
    let fraction = min(1.0, sine / full_grip_sine);
    let side = if parking >= 0.001 {
        across.map(|a| a * side_limit)
    } else {
        across.map(|a| ((a * reciprocal) * fraction) * side_limit)
    };
    let side_length = length_yzx(side);
    let long_sq = long_limit * long_limit;
    let side_sq = side_limit * side_limit;
    let available = long_sq * side_sq - (long_sq * side_length) * side_length;
    let thrust = match native_drive_cap {
        Some(true) => {
            // The native x87 comparison keeps the original drive force on an unordered square root.
            let cap = (available / side_sq).sqrt();
            if cap < thrust { cap } else { thrust }
        }
        Some(false) => thrust,
        None => {
            let cap = if side_sq > 0. { max(0., available / side_sq).sqrt() } else { 0. };
            min(thrust, cap)
        }
    };
    let resistance = (if speed < 0.0 {
        rolling_ratio
    } else {
        -rolling_ratio
    }) * load;
    let force = if service > long_limit {
        std::array::from_fn(|i| -long_limit * velocity[i] + thrust * rolling[i])
    } else {
        let brake = if speed < 0. {
            service + parking
        } else {
            -(service + parking)
        };
        std::array::from_fn(|i| {
            let force = side[i] + resistance * rolling[i];
            let force = if brake != 0. {
                force + brake * rolling[i]
            } else {
                force
            };
            force + thrust * rolling[i]
        })
    };
    let magnitude = length_yzx(force);
    let angle = f64::from(angle_cosine(force, rolling)).acos();
    let offset = (angle - f64::from(std::f32::consts::FRAC_PI_2)) as f32;
    let tangent = f64::from(offset).tan() as f32;
    let ellipse = (side_sq * tangent) * tangent + long_sq;
    let ratio = if ellipse > 0.0 {
        long_limit / ellipse
    } else {
        0.0
    };
    let lateral = (ratio * ellipse.sqrt()) * side_limit;
    let tangential = lateral * tangent;
    let cap = (lateral * lateral + tangential * tangential).sqrt();
    let force = if magnitude > cap {
        let inverse = 1.0 / magnitude;
        force.map(|f| (f * inverse) * cap)
    } else {
        force
    };
    (force, thrust, side_skid)
}

type Plane = [f32; 4];
pub type Triangle = [f64; 7];

#[cfg(test)]
mod brake_tests {
    use super::tyre_with_brakes;

    #[test]
    fn braking_forces_share_the_same_tyre_budget() {
        let force = |service, parking| {
            tyre_with_brakes(
                [0., 0., 20.],
                [0., 0., 1.],
                3000.,
                0.,
                0.,
                2400.,
                2100.,
                0.13962623,
                service,
                parking,
                None,
            ).0
        };
        assert!((force(1200., 0.)[2] + 1200.).abs() < 0.01);
        assert!((force(9000., 0.)[2] + 2400.).abs() < 0.01);
        assert!((force(1200., 2000.)[2] + 2400.).abs() < 0.01);
    }

    #[test]
    fn locked_service_brake_opposes_contact_velocity() {
        let force = tyre_with_brakes(
            [3., 0., 15.],
            [0., 0., 1.],
            3000.,
            0.,
            0.,
            2400.,
            2100.,
            0.13962623,
            3000.,
            0.,
            None,
        ).0;
        assert!(force[0] < 0. && force[2] < 0.);
        assert!((force[0] / force[2] - 0.2).abs() < 1e-6);
    }

    #[test]
    fn native_drive_uses_the_unordered_saturation_branch() {
        let force = |native_drive_cap| {
            tyre_with_brakes(
                [4.06, 0.12, 20.], [0., 0., 1.], 3000., 1800., 0.,
                3500., 2600., 0.13962623, 0., 0., native_drive_cap,
            ).0
        };
        assert_eq!(force(None)[2], 0.);
        assert!(force(Some(true))[2] > 1500.);
    }

    #[test]
    fn native_skid_requires_speed_angle_and_the_ordinary_lateral_path() {
        let skid = |velocity, parking| {
            tyre_with_brakes(
                velocity, [0., 0., 1.], 3000., 0., 0.,
                3500., 2600., 0.13962623, 0., parking, Some(false),
            ).2
        };
        assert!(skid([13., 0., 16.], 0.));
        assert!(!skid([11., 0., 16.], 0.));
        assert!(!skid([9., 0., 9.], 0.));
        assert!(!skid([13., 0., 16.], 0.001));
    }
}

pub fn road_hit(
    origin: V3,
    up: V3,
    reach: f32,
    planes: &[Plane],
    triangles: &[Triangle],
) -> (V3, V3) {
    let (ground, normal, _) = road_hit_indexed(origin, up, reach, planes, triangles);
    (ground, normal)
}

pub(crate) fn road_hit_indexed(
    origin: V3, up: V3, reach: f32, planes: &[Plane], triangles: &[Triangle],
) -> (V3, V3, usize) {
    road_hit_candidates(origin, up, reach, planes.iter().zip(triangles).enumerate())
}

pub struct RoadIndex {
    pub(crate) cells: HashMap<(i32, i32), Vec<usize>>,
    horizontal_reach: f64,
}

impl RoadIndex {
    const CELL_M: f64 = 8.;
    pub(crate) const RAY_M: f64 = 2.;

    fn cell(position: f64) -> i32 {
        (position / Self::CELL_M).floor() as i32
    }

    pub fn new(triangles: &[Triangle]) -> Option<Self> {
        Self::build::<false>(triangles, Self::RAY_M)
    }

    #[cfg(any(test, all(feature = "cuda-road-bench", windows, target_arch = "x86_64")))]
    pub(crate) fn for_reach(triangles: &[Triangle], horizontal_reach: f64) -> Option<Self> {
        Self::build::<true>(triangles, horizontal_reach)
    }

    fn build<const CLIP: bool>(triangles: &[Triangle], horizontal_reach: f64) -> Option<Self> {
        let mut cells = HashMap::<_, Vec<_>>::new();
        // Include every triangle a short ray can reach from any point in the cell.
        let pad = horizontal_reach + 0.01;
        for (i, &[x, z, ux, uz, vx, vz, area]) in triangles.iter().enumerate() {
            let low = [x.min(x + ux).min(x + vx) - pad, z.min(z + uz).min(z + vz) - pad];
            let high = [x.max(x + ux).max(x + vx) + pad, z.max(z + uz).max(z + vz) + pad];
            if low.into_iter().chain(high).any(|v| !v.is_finite() || v.abs() > 100_000.) {
                return None;
            }
            let [left, near] = low.map(Self::cell);
            let [right, far] = high.map(Self::cell);
            if i64::from(right - left + 1) * i64::from(far - near + 1) > 10_000 {
                return None;
            }
            let corners = [[x, z], [x + ux, z + uz], [x + vx, z + vz]];
            let signed_area = ux * vz - uz * vx;
            let edges: [[f64; 2]; 3] = std::array::from_fn(|k| {
                let [a, b] = corners[k];
                let [c, d] = corners[(k + 1) % 3];
                [(b - d) * area.signum(), (c - a) * area.signum()]
            });
            for cx in left..=right {
                for cz in near..=far {
                    // The initial span already tests the cell axes. Reject a cell
                    // only if its reachable rectangle lies beyond a triangle edge.
                    if CLIP && area != 0. && area == signed_area && corners.iter().zip(edges).any(|(&[a, b], [nx, nz])| {
                        let far = |cell, normal| {
                            f64::from(cell) * Self::CELL_M + if normal >= 0. { Self::CELL_M + pad } else { -pad }
                        };
                        let x = nx * (far(cx, nx) - a);
                        let z = nz * (far(cz, nz) - b);
                        let roundoff = 16. * f64::EPSILON * (1. + x.abs() + z.abs());
                        x + z < -roundoff
                    }) {
                        continue;
                    }
                    cells.entry((cx, cz)).or_default().push(i);
                }
            }
        }
        Some(Self { cells, horizontal_reach })
    }

    pub fn hit(&self, origin: V3, up: V3, reach: f32, planes: &[Plane], triangles: &[Triangle]) -> (V3, V3) {
        let (ground, normal, _) = self.hit_indexed(origin, up, reach, planes, triangles);
        (ground, normal)
    }

    pub(crate) fn hit_indexed(&self, origin: V3, up: V3, reach: f32, planes: &[Plane], triangles: &[Triangle])
        -> (V3, V3, usize)
    {
        let [x, _, z] = origin;
        let [ux, _, uz] = up;
        if [x, z].iter().any(|v| !v.is_finite() || v.abs() > 100_000.)
            || [reach * ux, reach * uz].iter().any(|v| !v.is_finite() || f64::from(v.abs()) > self.horizontal_reach)
        {
            return road_hit_indexed(origin, up, reach, planes, triangles);
        }
        let indices = self.cells.get(&(Self::cell(f64::from(x)), Self::cell(f64::from(z))));
        let candidates = indices.into_iter().flatten().map(|&i| (i, (&planes[i], &triangles[i])));
        road_hit_candidates(origin, up, reach, candidates)
    }
}

fn road_hit_candidates<'a>(
    origin: V3, up: V3, reach: f32, candidates: impl Iterator<Item = (usize, (&'a Plane, &'a Triangle))>,
) -> (V3, V3, usize) {
    let delta = up.map(|a| -(reach * a));
    let mut nearest = f32::INFINITY;
    let mut hit = [f32::NAN; 3];
    let mut normal = hit;
    let mut triangle = usize::MAX;
    for (index, (&[nx, ny, nz, offset], &[cx, cz, ux, uz, vx, vz, area])) in candidates {
        let divisor = (delta[2] * nz + delta[1] * ny) + delta[0] * nx;
        if divisor.abs() < 1e-8 {
            continue;
        }
        let height = ((origin[1] * ny + origin[2] * nz) + origin[0] * nx) + offset;
        let fraction = -height / divisor;
        if !(fraction >= 0.0 && fraction <= 1.0 && fraction < nearest) {
            continue;
        }
        let point = std::array::from_fn(|i| origin[i] + fraction * delta[i]);
        let x = f64::from(point[0]) - cx;
        let z = f64::from(point[2]) - cz;
        let alpha = (x * vz - z * vx) / area;
        let beta = (z * ux - x * uz) / area;
        if alpha >= 0.0 && beta >= 0.0 && alpha + beta <= 1.0 {
            nearest = fraction;
            hit = point;
            normal = [nx, ny, nz];
            triangle = index;
        }
    }
    if nearest.is_finite() {
        let [nx, ny, nz] = normal;
        let squared = (nx * nx + ny * ny) + nz * nz;
        let scale = (if (squared - 1.0).abs() < 1e-8 {
            1.0
        } else {
            1.0 / squared.sqrt()
        })
        .copysign(ny);
        normal = normal.map(|n| n * scale);
    }
    (hit, normal, triangle)
}

#[cfg(test)]
#[test]
fn indexed_ray_keeps_plane_order_at_cell_boundary() {
    let planes = [[0., 1., 0., 0.], [0.25, 1., 0., -2.]];
    let triangles = [[7., -1., 3., 0., 0., 3., 9.]; 2];
    let index = RoadIndex::new(&triangles).unwrap();
    for (origin, up, reach) in [
        ([8., 1., 0.], [0., 1., 0.], 2.),
        ([7.875, 1., 0.], [-0.25, 1., 0.], 2.),
        ([5.5, 1., 0.], [-2.5, 1., 0.], 2.),
    ] {
        let plain = road_hit(origin, up, reach, &planes, &triangles);
        assert!(plain.0[0].is_finite());
        assert_eq!(index.hit(origin, up, reach, &planes, &triangles), plain);
    }
}

#[cfg(test)]
#[test]
fn the_upper_collider_supplies_the_contact_index() {
    let planes = [[0., 1., 0., 0.], [0., 1., 0., -0.25]];
    let triangles = [[0., 0., 3., 0., 0., 3., 9.]; 2];
    let index = RoadIndex::new(&triangles).unwrap();
    let expected = ([1., 0.25, 1.], [0., 1., 0.], 1);
    assert_eq!(road_hit_indexed([1., 1., 1.], [0., 1., 0.], 2., &planes, &triangles), expected);
    assert_eq!(index.hit_indexed([1., 1., 1.], [0., 1., 0.], 2., &planes, &triangles), expected);
}

#[cfg(test)]
#[test]
fn road_index_skips_the_empty_corner_of_a_triangle_bound() {
    let plane = [[0., 1., 0., 0.]];
    let triangles = [[0., 0., 24., 0., 0., 24., 576.]];
    let index = RoadIndex::for_reach(&triangles, 2.).unwrap();
    assert!(!index.cells.contains_key(&(2, 2)));
    assert_eq!(index.cells[&(1, 2)], [0]);
    for (origin, up) in [([16.01, 1., 8.], [0.01, 1., 0.]), ([8., 1., 16.], [0., 1., 0.])] {
        assert_eq!(index.hit_indexed(origin, up, 2., &plane, &triangles),
                   road_hit_indexed(origin, up, 2., &plane, &triangles));
    }
    let vertical = RoadIndex::for_reach(&triangles, 0.).unwrap();
    let origin = [32., 1., 0.1];
    let up = [9., 1., 0.];
    assert!(!vertical.cells.contains_key(&(4, 0)));
    assert_eq!(vertical.hit_indexed(origin, up, 2., &plane, &triangles),
               road_hit_indexed(origin, up, 2., &plane, &triangles));
}
