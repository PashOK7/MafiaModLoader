use crate::pose::{
    Axes, V3, ZERO, add, cross, frame_axes, inverse_frame, scale, sub, transform, world,
};

pub const AIR_DENSITY: f32 = 0.65;

#[repr(C)]
#[derive(serde::Deserialize)]
pub struct Setup {
    pub mass: f32,
    pub drag_per_density: f32,
    pub gravity: V3,
    pub inverse_inertia: V3,
    pub downforce_per_density: [f32; 2],
    pub aero_points: [V3; 2],
}

pub struct Wheels<'a> {
    pub ground: &'a [V3],
    pub hubs: &'a [V3],
    pub support: &'a [V3],
    pub tyre: &'a [V3],
    pub side_limits: &'a [f32],
}

fn component_product(a: V3, b: V3) -> V3 {
    std::array::from_fn(|i| a[i] * b[i])
}

pub fn apply(
    setup: &Setup,
    wheels: Wheels<'_>,
    position: V3,
    centre: V3,
    axes: Axes,
    velocity: V3,
    angular: V3,
    direction: V3,
    speed: f32,
    dt: f32,
    build_10: bool,
) -> (V3, V3) {
    let basis = frame_axes(axes);
    let speed_squared = speed * speed;
    let density = AIR_DENSITY;
    let aero_forces = setup
        .downforce_per_density
        .map(|coefficient| scale(axes[1].map(|x| -x), (coefficient * speed_squared) * density));
    let aero_torques: [V3; 2] = std::array::from_fn(|i| {
        let arm = sub(world(setup.aero_points[i], basis, position), centre);
        cross(aero_forces[i], arm)
    });
    let drag = (setup.drag_per_density * speed_squared) * density;
    let mut total_force = sub(add(aero_forces[0], aero_forces[1]), scale(direction, drag));
    let mut torque = add(aero_torques[0], aero_torques[1]);
    let mut normal_force = ZERO;
    let mut side_cap = 0.0;
    // Native Move accumulates wheels in reverse storage order, force then tyre.
    for i in (0..wheels.ground.len()).rev() {
        let support = wheels.support[i];
        let tyre = wheels.tyre[i];
        torque = add(
            add(torque, cross(support, sub(wheels.ground[i], centre))),
            cross(tyre, sub(wheels.hubs[i], centre)),
        );
        total_force = add(add(total_force, support), tyre);
        normal_force = add(normal_force, support);
        side_cap += wheels.side_limits[i];
    }
    let origin = if build_10 { position } else { ZERO };
    let (inverse, translation) = inverse_frame(basis, origin);
    let lateral = world(normal_force, inverse, ZERO)[0] + world(setup.gravity, inverse, ZERO)[0];
    // np.clip also accepts inverted/nonfinite bounds without panicking.
    let lateral = if lateral.is_nan() || side_cap.is_nan() {
        f32::NAN
    } else {
        lateral.max(-side_cap).min(side_cap)
    };
    let damp = (1.0_f32 - speed * (1.0_f32 / 3.0)).max(0.0);
    let correction = transform([-damp * lateral, 0.0, 0.0], basis, ZERO);
    let force = add(add(total_force, correction), setup.gravity);
    let velocity = add(velocity, scale(force, dt / setup.mass));
    let inertia = setup.inverse_inertia;
    let acceleration = if build_10 {
        let linear = inverse.map(|row| world(component_product(row, inertia), basis, ZERO));
        transform(torque, linear, world(translation, basis, origin))
    } else {
        let local = component_product(transform(torque, inverse, translation), inertia);
        transform(local, basis, origin)
    };
    (velocity, add(angular, scale(acceleration, dt)))
}

pub fn wheel_velocity(velocity: V3, angular: V3, hub_lever: V3, normal: V3) -> V3 {
    let hub_velocity = add(velocity, cross(hub_lever, angular));
    cross(normal, cross(hub_velocity, normal))
}
