// Continuous clearance of a moving body sphere against static scenery.
use crate::pose::{Axes, V3, cross, scale, sub};

#[repr(C)]
#[derive(Clone, Copy, serde::Deserialize)]
pub(crate) struct Sweep {
    pub(crate) center: V3,
    pub(crate) delta: V3,
    pub(crate) radius: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct BodyRay {
    pub(crate) center: V3,
    pub(crate) delta: V3,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Bounds {
    pub(crate) low: V3,
    pub(crate) high: V3,
}

impl Bounds {
    pub(crate) fn intersects(self, ray: BodyRay) -> bool {
        let mut enter = 0_f32;
        let mut leave = 1_f32;
        for i in 0..3 {
            let origin = ray.center[i];
            if ray.delta[i] == 0. {
                if origin < self.low[i] || origin > self.high[i] { return false; }
                continue;
            }
            let a = (self.low[i] - origin) / ray.delta[i];
            let b = (self.high[i] - origin) / ray.delta[i];
            enter = enter.max(a.min(b));
            leave = leave.min(a.max(b));
            if enter > leave { return false; }
        }
        true
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct BodyNode {
    pub(crate) bounds: Bounds,
    pub(crate) skip: u32,
    pub(crate) primitive: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Face {
    pub(crate) corners: [V3; 3],
    pub(crate) normal: V3,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct OrientedBox {
    pub(crate) center: V3,
    pub(crate) half: V3,
    pub(crate) axes: Axes,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) enum Primitive {
    Triangle(Face),
    Box(OrientedBox),
}

impl Primitive {
    pub(crate) fn sweep(self, sweep: Sweep) -> Contact {
        match self {
            Self::Triangle(face) => sweep_face(sweep, face),
            Self::Box(bounds) => sweep_box(sweep, bounds),
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct PackedPrimitive {
    pub(crate) kind: u32,
    pub(crate) data: [V3; 5],
}

impl PackedPrimitive {
    pub(crate) fn geometry(self) -> Option<Primitive> {
        let [a, b, c, d, e] = self.data;
        match self.kind {
            1 => Some(Primitive::Triangle(Face { corners: [a, b, c], normal: d })),
            2 => Some(Primitive::Box(OrientedBox { center: a, half: b, axes: [c, d, e] })),
            _ => None,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct BodyResult {
    pub(crate) fraction: f32,
    pub(crate) clearance: f32,
    pub(crate) primitive: u32,
    pub(crate) unknown: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Contact {
    pub(crate) fraction: f32,
    pub(crate) clearance: f32,
}

impl Contact {
    pub(crate) const CLEAR: Self = Self { fraction: f32::INFINITY, clearance: f32::INFINITY };
}

fn dot(a: V3, b: V3) -> f32 {
    (a[0] * b[0] + a[1] * b[1]) + a[2] * b[2]
}

// Intersect a tick interval with a linear half-space along the sweep.
fn clip(span: &mut [f32; 2], start: f32, delta: f32) -> bool {
    if delta > 0. {
        span[0] = span[0].max(-start / delta);
    } else if delta < 0. {
        span[1] = span[1].min(-start / delta);
    } else if start < 0. {
        return false;
    }
    span[0] <= span[1]
}

// Each feature owns a time interval. Within it, the separation vector is affine.
fn feature(contact: &mut Contact, span: [f32; 2], origin: V3, delta: V3, radius: f32) {
    let metric = dot(delta, delta);
    let approach = dot(origin, delta);
    let centre = if metric > 0. { -approach / metric } else { span[0] };
    let nearest = sub(origin, scale(delta, -centre.clamp(span[0], span[1])));
    let nearest_sq = dot(nearest, nearest);
    contact.clearance = contact.clearance.min(nearest_sq.sqrt() - radius);
    let radius_sq = radius * radius;
    if nearest_sq > radius_sq || metric == 0. || centre < span[0] {
        return;
    }
    let at_centre = sub(origin, scale(delta, -centre));
    let radial = (radius_sq - dot(at_centre, at_centre)).max(0.);
    let time = (centre - (radial / metric).sqrt()).max(span[0]);
    contact.fraction = contact.fraction.min(time.min(span[1]));
}

pub(crate) fn sweep_face(sweep: Sweep, face: Face) -> Contact {
    let mut contact = Contact::CLEAR;
    let [a, b, c] = face.corners;
    let p = sub(sweep.center, a);
    let d = sweep.delta;
    let front = dot(p, face.normal);
    let motion = dot(d, face.normal);
    let mut span = [0., 1.];
    if !clip(&mut span, front, motion) {
        return contact;
    }

    let vertices = [[0.; 3], sub(b, a), sub(c, a)];
    let mut interior = span;
    let mut crosses_interior = true;
    for i in 0..3 {
        let local = sub(p, vertices[i]);
        let edge = sub(vertices[(i + 1) % 3], vertices[i]);
        let side = cross(face.normal, edge);
        crosses_interior &= clip(&mut interior, dot(local, side), dot(d, side));

        let edge_sq = dot(edge, edge);
        let along = dot(local, edge);
        let rate = dot(d, edge);
        let mut edge_span = span;
        if clip(&mut edge_span, along, rate) && clip(&mut edge_span, edge_sq - along, -rate) {
            feature(&mut contact, edge_span, sub(local, scale(edge, along / edge_sq)),
                    sub(d, scale(edge, rate / edge_sq)), sweep.radius);
        }
        feature(&mut contact, span, local, d, sweep.radius);
    }
    if crosses_interior {
        feature(&mut contact, interior, scale(face.normal, front), scale(face.normal, motion), sweep.radius);
        // A sweep already penetrating the plane reports contact even when its motion is tangential.
        if interior[0] == 0. && motion == 0. && front < sweep.radius && dot(d, d) > 0. {
            contact.fraction = 0.;
        }
    }
    contact
}

fn sweep_box(sweep: Sweep, bounds: OrientedBox) -> Contact {
    let relative = sub(sweep.center, bounds.center);
    let point = bounds.axes.map(|axis| dot(relative, axis));
    let motion = bounds.axes.map(|axis| dot(sweep.delta, axis));
    let mut breaks = [1.; 8];
    breaks[0] = 0.;
    let mut count = 2;
    // At a slab crossing an axis enters or leaves the active closest-point set.
    for i in 0..3 {
        if motion[i] != 0. {
            for side in [-bounds.half[i], bounds.half[i]] {
                let time = (side - point[i]) / motion[i];
                if 0. < time && time < 1. {
                    let mut index = count - 1;
                    while index > 0 && breaks[index - 1] > time {
                        breaks[index] = breaks[index - 1];
                        index -= 1;
                    }
                    breaks[index] = time;
                    count += 1;
                }
            }
        }
    }
    let mut contact = Contact::CLEAR;
    for i in 0..count - 1 {
        let span = [breaks[i], breaks[i + 1]];
        let mut origin = [0.; 3];
        let mut delta = [0.; 3];
        let middle = (span[0] + span[1]) * 0.5;
        for axis in 0..3 {
            let value = point[axis] + middle * motion[axis];
            let bound = value.clamp(-bounds.half[axis], bounds.half[axis]);
            if value != bound {
                origin[axis] = point[axis] - bound;
                delta[axis] = motion[axis];
            }
        }
        feature(&mut contact, span, origin, delta, sweep.radius);
    }
    // The native box sweep reports entry from outside. Clearance still exposes an initial overlap.
    if point.into_iter().zip(bounds.half).all(|(value, half)| value.abs() <= half) {
        contact.fraction = f32::INFINITY;
    }
    contact
}

#[cfg(test)]
mod tests {
    use super::*;

    const FACE: Face = Face { corners: [[0., 0., 0.], [2., 0., 0.], [0., 2., 0.]], normal: [0., 0., 1.] };

    fn query(center: V3, delta: V3) -> Contact {
        sweep_face(Sweep { center, delta, radius: 0.5 }, FACE)
    }

    #[test]
    fn fast_sweep_hits_between_endpoints() {
        let contact = query([0.6, 0.6, 1.], [0., 0., -2.]);
        assert_eq!(contact.fraction, 0.25);
        assert_eq!(contact.clearance, -0.5);
    }

    #[test]
    fn finite_wall_keeps_a_millimetre_clear_pass() {
        let contact = query([0.25, -0.501, 0.], [1., 0., 0.]);
        assert!(!contact.fraction.is_finite());
        assert!((contact.clearance - 0.001).abs() < 1e-7);
    }

    #[test]
    fn finds_edge_and_corner_while_face_projection_misses() {
        let edge = query([1., -0.3, 1.], [0., 0., -1.]);
        let corner = query([-0.3, -0.3, 1.], [0., 0., -1.]);
        assert!((edge.fraction - 0.6).abs() < 1e-6);
        assert!((corner.fraction - (1. - 0.07_f32.sqrt())).abs() < 1e-6);
    }

    #[test]
    fn front_face_ignores_a_receding_overlap_and_the_back_face() {
        assert!(!query([0.5, 0.5, -1.], [0., 0., -1.]).fraction.is_finite());
        let receding = query([0.5, 0.5, 0.49], [0., 0., 0.2]);
        assert!(!receding.fraction.is_finite());
        assert!(receding.clearance < 0.);
        assert_eq!(query([0.5, 0.5, 0.49], [0., 0., -0.2]).fraction, 0.);
    }

    #[test]
    fn a_penetrating_parallel_start_hits_before_the_seam() {
        assert_eq!(query([0.25, 0.25, 0.499], [1., 0., 0.]).fraction, 0.);
        assert!(!query([0.25, 0.25, 0.501], [1., 0., 0.]).fraction.is_finite());
    }

    #[test]
    fn box_corner_uses_the_sphere_radius_in_three_dimensions() {
        let bounds = OrientedBox { center: [0.; 3], half: [1.; 3],
            axes: [[1., 0., 0.], [0., 1., 0.], [0., 0., 1.]] };
        let contact = |center, delta| sweep_box(Sweep { center, delta, radius: 0.5 }, bounds);
        let clear = contact([2., 1.36, 1.36], [-2., 0., 0.]);
        assert!(!clear.fraction.is_finite() && clear.clearance > 0.);
        let touch = contact([2., 1.3, 1.3], [-2., 0., 0.]);
        assert!((touch.fraction - (1. - 0.07_f32.sqrt()) * 0.5).abs() < 1e-6);
        let exits = contact([0.; 3], [2., 0., 0.]);
        assert!(!exits.fraction.is_finite() && exits.clearance == -0.5);
    }

    #[test]
    fn closed_bounds_include_inside_points_and_both_endpoints() {
        let bounds = Bounds { low: [-1.; 3], high: [1.; 3] };
        let hit = |center, delta| bounds.intersects(BodyRay { center, delta });
        assert!(hit([0.; 3], [0.; 3]));
        assert!(hit([0.; 3], [0.1, 0.2, 0.]));
        assert!(hit([1., 0., 0.], [1., 0., 0.]));
        assert!(hit([2., 1., 1.], [-1., 0., 0.]));
        assert!(!hit([2., 1.00001, 1.], [-1., 0., 0.]));
    }
}
