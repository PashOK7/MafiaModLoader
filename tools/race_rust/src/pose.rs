pub type V3 = [f32; 3];
pub type Axes = [V3; 3];
pub const ZERO: V3 = [0.0; 3];

pub fn add(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}

pub fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

pub fn scale(a: V3, n: f32) -> V3 {
    [a[0] * n, a[1] * n, a[2] * n]
}

pub fn cross([x, y, z]: V3, [u, v, w]: V3) -> V3 {
    [y * w - z * v, z * u - x * w, x * v - y * u]
}

fn norm_scale(squared: f32) -> f32 {
    if (squared - 1.0).abs() < 1e-8 {
        1.0
    } else {
        1.0 / squared.sqrt()
    }
}

fn dot_zyx(a: V3, b: V3) -> f32 {
    (a[2] * b[2] + a[1] * b[1]) + a[0] * b[0]
}

fn squared_xyz([x, y, z]: V3) -> f32 {
    (x * x + y * y) + z * z
}

fn normalize_zyx(v: V3) -> V3 {
    scale(v, norm_scale(dot_zyx(v, v)))
}

pub fn frame_axes([_, up, forward]: Axes) -> Axes {
    let facing = normalize_zyx(forward);
    let projected = sub(up, scale(facing, dot_zyx(up, facing)));
    [
        normalize_zyx(cross(projected, forward)),
        normalize_zyx(projected),
        facing,
    ]
}

pub fn inverse_frame([x, y, z]: Axes, position: V3) -> (Axes, V3) {
    let [a, b, c] = [cross(y, z), cross(z, x), cross(x, y)];
    let determinant = (x[0] * a[0] + x[1] * a[1]) + x[2] * a[2];
    let reciprocal = 1.0 / determinant;
    let inverse = [
        scale([a[0], b[0], c[0]], reciprocal),
        scale([a[1], b[1], c[1]], reciprocal),
        scale([a[2], b[2], c[2]], reciprocal),
    ];
    let [x, y, z] = weighted(position, inverse);
    let shift = [
        -(x[0] + z[0] + y[0]),
        -(y[1] + z[1] + x[1]),
        -(y[2] + x[2] + z[2]),
    ];
    (inverse, shift)
}

fn weighted([x, y, z]: V3, [a, b, c]: Axes) -> Axes {
    [scale(a, x), scale(b, y), scale(c, z)]
}

pub fn world(point: V3, axes: Axes, origin: V3) -> V3 {
    let [x, y, z] = weighted(point, axes);
    add(add(add(x, origin), y), z)
}

pub fn transform(point: V3, axes: Axes, origin: V3) -> V3 {
    let [x, y, z] = weighted(point, axes);
    add(
        [
            (z[0] + y[0]) + x[0],
            (z[1] + x[1]) + y[1],
            (z[2] + x[2]) + y[2],
        ],
        origin,
    )
}

type Quaternion = (f32, V3);

fn quaternion(axis: V3, angle: f32) -> Quaternion {
    let half = f64::from(angle * 0.5);
    let (sin, cos) = (half.sin(), half.cos());
    let vector = axis.map(|a| (sin * f64::from(a)) as f32);
    let factor = norm_scale(squared_xyz(vector) + (cos * cos) as f32);
    (cos as f32 * factor, scale(vector, factor))
}

fn multiply((lw, lv): Quaternion, (rw, rv): Quaternion) -> Quaternion {
    let [x, y, z] = [lv[0] * rv[0], lv[1] * rv[1], lv[2] * rv[2]];
    (
        lw * rw - ((x + y) + z),
        add(add(scale(lv, rw), scale(rv, lw)), cross(lv, rv)),
    )
}

fn rotation((scalar, v @ [x, y, z]): Quaternion, keep_small: bool) -> Axes {
    let squared = squared_xyz(v);
    let tiny = scalar.abs() <= 1.0 + 2.5e-7 && squared > 0.0 && squared < 1e-6;
    if !(scalar.abs() < 1.0 || keep_small && tiny) {
        return [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];
    }
    let (x2, y2, z2) = (x + x, y + y, z + z);
    let (xx, xy, xz, yy, yz, zz) = (x2 * x, x2 * y, z2 * x, y2 * y, y2 * z, z2 * z);
    let (wx, wy, wz) = (x2 * scalar, y2 * scalar, z2 * scalar);
    [
        [1.0 - (zz + yy), xy - wz, wy + xz],
        [wz + xy, 1.0 - (zz + xx), yz - wx],
        [xz - wy, wx + yz, 1.0 - (yy + xx)],
    ]
}

pub fn advance(
    position: V3,
    centre: V3,
    axes: Axes,
    velocity: V3,
    angular: V3,
    dt: f32,
    offset: V3,
    keep_small: bool,
) -> (V3, V3, Axes) {
    let (inverse, _) = inverse_frame(frame_axes(axes), ZERO);
    let [x, y, z] = world(scale(angular, dt), inverse, ZERO);
    let turn = rotation(
        multiply(
            multiply(quaternion(axes[0], x), quaternion(axes[1], y)),
            quaternion(axes[2], z),
        ),
        keep_small,
    );
    // The game composes two pivot translations before applying the linear displacement.
    let pivot = add(world(centre.map(|a| -a), turn, ZERO), centre);
    let position = add(transform(position, turn, pivot), scale(velocity, dt));
    let forward = transform(axes[2], turn, ZERO);
    let up = transform(axes[1], turn, ZERO);
    let right = cross(up, forward);
    let axes =
        [right, cross(forward, right), forward].map(|v| scale(v, norm_scale(squared_xyz(v))));
    let centre = world(offset, frame_axes(axes), position);
    (position, centre, axes)
}

pub fn rolling(
    axes: Axes,
    basis: Axes,
    normal: V3,
    angle: f32,
    steered: bool,
    outside: bool,
    lock: f32,
    split: f32,
    build_10: bool,
) -> V3 {
    let lateral = if steered {
        let correction = if outside {
            ((angle.abs() / lock) * split).copysign(angle)
        } else {
            0.0
        };
        let (scalar, vector) = quaternion([0.0, 1.0, 0.0], -(angle - correction));
        let factor = 1.0 / (squared_xyz(vector) + scalar * scalar).sqrt();
        let forward = world(
            rotation((scalar * factor, scale(vector, factor)), false)[2],
            basis,
            ZERO,
        );
        cross(axes[1], scale(forward, norm_scale(squared_xyz(forward))))
    } else {
        axes[0]
    };
    let tangent = cross(lateral, normal);
    let squared = if build_10 {
        dot_zyx(tangent, tangent)
    } else {
        squared_xyz(tangent)
    };
    scale(tangent, norm_scale(squared))
}
