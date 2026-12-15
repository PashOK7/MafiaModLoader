use crate::contacts::{RoadIndex, Triangle, road_hit_indexed};
use crate::impulse::wheel_velocity;
use crate::pose::{Axes, V3, ZERO, add, cross, frame_axes, inverse_frame, rolling, scale, sub, transform, world};

#[repr(C)]
#[derive(serde::Deserialize)]
pub struct Wheel {
    pub mount: V3,
    pub radius: f32,
    pub free: f32,
    pub stiffness: f32,
    pub compression: f32,
    pub rebound: f32,
}

pub struct Airborne<'a> {
    pub mounts: &'a [[f64; 3]],
    pub radii: &'a [f64],
    pub free: &'a [f64],
}

pub struct Previous<'a> {
    pub ground: &'a [V3],
    pub hubs: &'a [V3],
    pub normals: &'a [V3],
    pub velocity: &'a [V3],
    pub travel: &'a [V3],
    pub length: &'a [f32],
    pub offset: &'a [f32],
    pub loaded: &'a [u8],
}

fn squared_zyx([x, y, z]: V3) -> f32 {
    (z * z + y * y) + x * x
}

fn dot_zyx(a: V3, b: V3) -> f32 {
    (a[2] * b[2] + a[1] * b[1]) + a[0] * b[0]
}

pub fn compression_stop_impulse(
    axes: Axes, lever: V3, normal: V3, velocity: V3, angular: V3,
    mass: f32, inverse_inertia: V3,
) -> (V3, V3) {
    let contact = add(velocity, cross(lever, angular));
    let dot = |a: V3, b: V3| (a[0] * b[0] + a[1] * b[1]) + a[2] * b[2];
    let normal_speed = dot(contact, normal);
    if normal_speed >= 0.0 {
        return (ZERO, ZERO);
    }
    let basis = frame_axes(axes);
    let (inverse, _) = inverse_frame(basis, ZERO);
    let apply_inertia = |v| {
        let local = transform(v, inverse, ZERO);
        transform(std::array::from_fn(|i| local[i] * inverse_inertia[i]), basis, ZERO)
    };
    let inverse_mass = 1.0 / mass;
    let angular_response = apply_inertia(cross(lever, normal));
    let denominator = dot(cross(angular_response, lever), normal) + inverse_mass;
    let denominator = if f64::from(denominator.abs()) < 1e-6 { 1e-6 } else { denominator };
    let impulse = -normal_speed / denominator;
    (scale(normal, inverse_mass * impulse), scale(angular_response, -impulse))
}

#[cfg(test)]
#[test]
fn compression_stop_cancels_inward_normal_velocity_at_the_wheel() {
    let axes = [[1., 0., 0.], [0., 1., 0.], [0., 0., 1.]];
    let lever = [1., 0., 0.];
    let normal = [0., 1., 0.];
    let velocity = [3., -2., 0.];
    let (linear, angular) = compression_stop_impulse(
        axes, lever, normal, velocity, ZERO, 1000., [0.001; 3],
    );
    let contact = add(add(velocity, linear), cross(lever, angular));
    assert!((contact[1]).abs() < 1e-6);
    assert_eq!(contact[0], velocity[0]);
    assert!(angular[2] < 0.);
}

fn cached_hit(mount: V3, last: V3, normal: V3, ray: V3) -> Option<V3> {
    let height = dot_zyx(mount, normal) - dot_zyx(last, normal);
    let projection = (ray[0] * normal[0] + ray[2] * normal[2]) + ray[1] * normal[1];
    if projection.abs() < 1e-8 {
        return None;
    }
    let hit = add(mount, scale(ray, -height / projection));
    let [x, y, z] = sub(hit, mount);
    ((y * y + z * z) + x * x <= squared_zyx(ray)).then_some(hit)
}

pub fn prepare(
    wheels: &[Wheel],
    prior: Previous<'_>,
    steered: &[u8],
    outside: &[u8],
    position: V3,
    centre: V3,
    axes: Axes,
    velocity: V3,
    angular: V3,
    speed: f64,
    angle: f32,
    lock: f32,
    split: f32,
    dt: f32,
    build_10: bool,
    planes: &[[f32; 4]],
    triangles: &[Triangle],
    output: &mut [f32],
    airborne: Option<Airborne<'_>>,
    mut bottomed: Option<&mut [bool]>,
    road_index: Option<&RoadIndex>,
    mut hit_indices: Option<&mut [usize]>,
) -> bool {
    let basis = frame_axes(axes);
    let (inverse, origin) = inverse_frame(basis, position);
    let up = axes[1];
    let reuse = speed < f64::from(1.5626_f32)
        && !prior.velocity.iter().any(|v| squared_zyx(*v) > 1.5625)
        && !prior.travel.iter().any(|v| squared_zyx(*v) > 0.0025);
    let n = wheels.len();
    for (i, wheel) in wheels.iter().enumerate() {
        let mount = world(wheel.mount, basis, position);
        let reach = (wheel.radius + wheel.free) + prior.offset[i];
        let reused = if reuse && prior.loaded[i] != 0 {
            cached_hit(mount, prior.ground[i], prior.normals[i], scale(up, -reach))
        } else {
            None
        };
        let (mut ground, mut normal, triangle) = match reused {
            Some(hit) => (hit, prior.normals[i], usize::MAX),
            None => match road_index {
                Some(index) => index.hit_indexed(mount, up, reach, planes, triangles),
                None => road_hit_indexed(mount, up, reach, planes, triangles),
            },
        };
        if let Some(indices) = &mut hit_indices {
            indices[i] = triangle;
        }
        let grounded = ground[0].is_finite();
        if !grounded {
            let Some(air) = &airborne else { return false };
            let [x, y, z] = air.mounts[i];
            let reach = (air.radii[i] + f64::from(prior.offset[i])) + air.free[i];
            ground = std::array::from_fn(|j| {
                let displacement = (x * f64::from(axes[0][j]) + y * f64::from(axes[1][j]))
                    + z * f64::from(axes[2][j]);
                ((f64::from(position[j]) + displacement) - reach * f64::from(up[j])) as f32
            });
            normal = up;
        }
        let radius = scale(up, wheel.radius + prior.offset[i]);
        let offset = sub(ground, mount);
        let mut hub = add(add(offset, radius), mount);
        if reused.is_some() {
            hub[0] = (mount[0] + radius[0]) + offset[0];
        }
        let local_hub = world(hub, inverse, origin);
        let length = (wheel.mount[1] - local_hub[1]).max(0.0);
        let rate = (prior.length[i] - length) / dt;
        let on_stop = grounded && length == 0.0 && bottomed.is_some();
        if let Some(flags) = &mut bottomed {
            flags[i] = on_stop;
        }
        let damping = if rate < 0.0 {
            wheel.rebound
        } else if on_stop {
            0.0
        } else {
            wheel.compression
        };
        let load = if grounded {
            let force = (wheel.free - length) * wheel.stiffness + rate * damping;
            if bottomed.is_some() { force } else { force.max(0.0) }
        } else {
            0.0
        };
        let tangent = rolling(
            axes,
            basis,
            normal,
            angle,
            steered[i] != 0,
            outside[i] != 0,
            lock,
            split,
            build_10,
        );
        let hub_velocity = wheel_velocity(velocity, angular, sub(hub, centre), normal);
        let travel = if reused.is_some() {
            add(prior.travel[i], sub(hub, prior.hubs[i]))
        } else {
            ZERO
        };
        for (group, vector) in [
            (0, ground),
            (3, hub),
            (6, normal),
            (9, tangent),
            (12, hub_velocity),
            (17, travel),
        ] {
            let start = group * n + i * 3;
            output[start..start + 3].copy_from_slice(&vector);
        }
        output[15 * n + i] = length;
        output[16 * n + i] = load;
    }
    true
}
