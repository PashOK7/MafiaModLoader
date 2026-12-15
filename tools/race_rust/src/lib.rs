mod body_contact;
pub mod body_contact_audit;
mod contacts;
#[cfg(all(feature = "cuda-road-bench", windows, target_arch = "x86_64"))]
pub mod cuda_road;
pub mod fleet;
#[cfg(all(windows, target_arch = "x86"))]
mod fleet_audio;
mod fleet_speed;
mod impulse;
pub mod line_tracking;
pub mod native_search;
mod pose;
mod power;
pub mod rollout;
pub mod route_bound;
pub mod search_telemetry;
mod suspension;

use pose::{Axes, V3};
use std::slice;

// Revisit after the general optimizer beats the owner's native run-up from a matched release.
pub const FAIR_PLAY_REQUIRE_FRESH_RUN_UP: bool = true;

#[unsafe(no_mangle)]
pub extern "C" fn mml_race_kernel_version() -> u32 {
    6
}

/// # Safety
/// The pointers must refer to readable and writable nine-float matrices respectively.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_frame_axes(axes: *const Axes, result: *mut Axes) {
    unsafe { *result = pose::frame_axes(*axes) };
}

/// # Safety
/// Inputs and outputs must point to aligned values with their declared dimensions.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_inverse_frame(
    axes: *const Axes,
    position: *const V3,
    inverse: *mut Axes,
    shift: *mut V3,
) {
    let (matrix, translation) = unsafe { pose::inverse_frame(*axes, *position) };
    unsafe {
        *inverse = matrix;
        *shift = translation;
    }
}

/// # Safety
/// Inputs and outputs must point to aligned values with their declared dimensions.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_advance_pose(
    position: *const V3,
    centre: *const V3,
    axes: *const Axes,
    velocity: *const V3,
    angular: *const V3,
    dt: f32,
    offset: *const V3,
    keep_small: u8,
    position_out: *mut V3,
    centre_out: *mut V3,
    axes_out: *mut Axes,
) {
    let (pos, center, basis) = unsafe {
        pose::advance(
            *position,
            *centre,
            *axes,
            *velocity,
            *angular,
            dt,
            *offset,
            keep_small != 0,
        )
    };
    unsafe {
        *position_out = pos;
        *centre_out = center;
        *axes_out = basis;
    }
}

/// # Safety
/// Matrices must be readable. The wheel arrays and output must contain `count` elements.
/// The output must not alias the inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_wheel_rolling(
    axes: *const Axes,
    basis: *const Axes,
    normals: *const V3,
    steered: *const u8,
    outside: *const u8,
    count: usize,
    angle: f32,
    lock: f32,
    split: f32,
    build_10: u8,
    output: *mut V3,
) {
    if count == 0 {
        return;
    }
    let (axes, basis, normals, steered, outside, output) = unsafe {
        (
            *axes,
            *basis,
            slice::from_raw_parts(normals, count),
            slice::from_raw_parts(steered, count),
            slice::from_raw_parts(outside, count),
            slice::from_raw_parts_mut(output, count),
        )
    };
    for i in 0..count {
        output[i] = pose::rolling(
            axes,
            basis,
            normals[i],
            angle,
            steered[i] != 0,
            outside[i] != 0,
            lock,
            split,
            build_10 != 0,
        );
    }
}

/// # Safety
/// Each input and the output must point to an array of `count` items.
/// The output must not alias the inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_tyre_force(
    velocity: *const V3,
    rolling: *const V3,
    load: *const f32,
    thrust: *const f32,
    ratio: *const f32,
    long: *const f32,
    side: *const f32,
    count: usize,
    grip: f32,
    output: *mut V3,
) {
    for i in 0..count {
        unsafe {
            *output.add(i) = contacts::tyre(
                *velocity.add(i),
                *rolling.add(i),
                *load.add(i),
                *thrust.add(i),
                *ratio.add(i),
                *long.add(i),
                *side.add(i),
                grip,
            );
        }
    }
}

/// # Safety
/// Every array has `count` elements. The output must not alias any input.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_tyre_force_braked(
    velocity: *const V3,
    rolling: *const V3,
    load: *const f32,
    thrust: *const f32,
    ratio: *const f32,
    long: *const f32,
    side: *const f32,
    service: *const f32,
    count: usize,
    grip: f32,
    output: *mut V3,
) {
    for i in 0..count {
        unsafe {
            *output.add(i) = contacts::tyre_with_brakes(
                *velocity.add(i), *rolling.add(i), *load.add(i), *thrust.add(i),
                *ratio.add(i), *long.add(i), *side.add(i), grip, *service.add(i), 0., None,
            ).0;
        }
    }
}

/// # Safety
/// Both mesh arrays must have `triangle_count` elements and all wheel arrays `wheel_count`.
/// The outputs must not alias each other or any input.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_road_hits(
    mounts: *const V3,
    up: *const V3,
    reaches: *const f32,
    wheel_count: usize,
    planes: *const [f32; 4],
    triangles: *const contacts::Triangle,
    triangle_count: usize,
    hits: *mut V3,
    normals: *mut V3,
) {
    let (planes, triangles) = unsafe {
        (
            slice::from_raw_parts(planes, triangle_count),
            slice::from_raw_parts(triangles, triangle_count),
        )
    };
    for i in 0..wheel_count {
        unsafe {
            let (point, normal) =
                contacts::road_hit(*mounts.add(i), *up, *reaches.add(i), planes, triangles);
            *hits.add(i) = point;
            *normals.add(i) = normal;
        }
    }
}

/// # Safety
/// All state and setup pointers must be valid and aligned. The five wheel inputs
/// contain `count` entries. The two outputs must not alias each other or the inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_body_impulse(
    setup: *const impulse::Setup,
    position: *const V3,
    centre: *const V3,
    axes: *const Axes,
    velocity: *const V3,
    angular: *const V3,
    direction: *const V3,
    speed: f32,
    dt: f32,
    build_10: u8,
    ground: *const V3,
    hubs: *const V3,
    support: *const V3,
    tyre: *const V3,
    side: *const f32,
    count: usize,
    velocity_out: *mut V3,
    angular_out: *mut V3,
) {
    unsafe {
        let wheels = impulse::Wheels {
            ground: slice::from_raw_parts(ground, count),
            hubs: slice::from_raw_parts(hubs, count),
            support: slice::from_raw_parts(support, count),
            tyre: slice::from_raw_parts(tyre, count),
            side_limits: slice::from_raw_parts(side, count),
        };
        let (next_velocity, next_angular) = impulse::apply(
            &*setup,
            wheels,
            *position,
            *centre,
            *axes,
            *velocity,
            *angular,
            *direction,
            speed,
            dt,
            build_10 != 0,
        );
        *velocity_out = next_velocity;
        *angular_out = next_angular;
    }
}

/// # Safety
/// The lever, normal and output arrays contain `count` entries. Velocity and
/// angular velocity each contain one vector. The output must not alias any input.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_wheel_velocity(
    velocity: *const V3,
    angular: *const V3,
    arms: *const V3,
    normals: *const V3,
    count: usize,
    output: *mut V3,
) {
    for i in 0..count {
        unsafe {
            *output.add(i) =
                impulse::wheel_velocity(*velocity, *angular, *arms.add(i), *normals.add(i));
        }
    }
}

/// # Safety
/// The config and result must be valid, and the curve must contain at least two knots.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_power_prepare(
    config: *const power::Power,
    curve: *const [f32; 2],
    count: usize,
    rpm: f64,
    speed: f32,
    gas: f32,
    clutch: f32,
    ratio: f32,
    divisor: f32,
    latch: f32,
    launching: u8,
    result: *mut [f32; 7],
) {
    unsafe {
        *result = power::prepare(
            &*config,
            slice::from_raw_parts(curve, count),
            rpm,
            speed,
            gas,
            clutch,
            ratio,
            divisor,
            latch,
            launching != 0,
        );
    }
}

/// # Safety
/// The config and result must be valid, aligned and nonoverlapping.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_power_finish(
    config: *const power::Power,
    rpm: f64,
    speed: f32,
    ratio: f32,
    divisor: f32,
    motor: f32,
    clutch: f32,
    dt: f32,
    grip: f32,
    waiting: u8,
    launch: u8,
    launch_clutch: f32,
    result: *mut [f32; 3],
) {
    unsafe {
        *result = power::finish(
            &*config,
            rpm,
            speed,
            ratio,
            divisor,
            motor,
            clutch,
            dt,
            grip,
            waiting != 0,
            launch != 0,
            launch_clutch,
        );
    }
}

/// # Safety
/// All per-wheel pointers contain `count` entries, mesh pointers contain `triangle_count`
/// entries, and output has `20 * count` floats and does not alias the inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_race_prepare_contacts(
    wheels: *const suspension::Wheel,
    previous_ground: *const V3,
    previous_hubs: *const V3,
    previous_normals: *const V3,
    previous_velocity: *const V3,
    previous_travel: *const V3,
    length: *const f32,
    offset: *const f32,
    loaded: *const u8,
    steered: *const u8,
    outside: *const u8,
    count: usize,
    position: *const V3,
    centre: *const V3,
    axes: *const Axes,
    velocity: *const V3,
    angular: *const V3,
    speed: f64,
    angle: f32,
    lock: f32,
    split: f32,
    dt: f32,
    build_10: u8,
    planes: *const [f32; 4],
    triangles: *const contacts::Triangle,
    triangle_count: usize,
    output: *mut f32,
) -> u8 {
    unsafe {
        let prior = suspension::Previous {
            ground: slice::from_raw_parts(previous_ground, count),
            hubs: slice::from_raw_parts(previous_hubs, count),
            normals: slice::from_raw_parts(previous_normals, count),
            velocity: slice::from_raw_parts(previous_velocity, count),
            travel: slice::from_raw_parts(previous_travel, count),
            length: slice::from_raw_parts(length, count),
            offset: slice::from_raw_parts(offset, count),
            loaded: slice::from_raw_parts(loaded, count),
        };
        suspension::prepare(
            slice::from_raw_parts(wheels, count),
            prior,
            slice::from_raw_parts(steered, count),
            slice::from_raw_parts(outside, count),
            *position,
            *centre,
            *axes,
            *velocity,
            *angular,
            speed,
            angle,
            lock,
            split,
            dt,
            build_10 != 0,
            slice::from_raw_parts(planes, triangle_count),
            slice::from_raw_parts(triangles, triangle_count),
            slice::from_raw_parts_mut(output, 20 * count),
            None,
            None,
            None,
            None,
        )
        .into()
    }
}
