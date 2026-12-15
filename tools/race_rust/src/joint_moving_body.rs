use crate::body_contact::{BodyRay, Bounds, Primitive, Sweep};
use crate::body_contact_audit::Shape;
use crate::cuda_road::body_rt::{bounds, pack};
use crate::pose::{V3, sub, world};
use serde::Deserialize;
use super::{RouteEvaluation, RouteRelease, SearchResult};

#[derive(Deserialize)]
struct Sphere {
    local: V3,
    radius: f32,
}

#[derive(Deserialize)]
pub(super) struct BodyConstraint {
    hull: Vec<Sphere>,
    shapes: Vec<Shape>,
}

pub(super) struct BodyCheck {
    hull: Vec<Sphere>,
    shapes: Vec<(Bounds, Primitive)>,
}

impl BodyConstraint {
    pub(super) fn compile(self) -> SearchResult<BodyCheck> {
        if self.hull.is_empty() || self.shapes.is_empty() || self.hull.iter().any(|sphere|
            !sphere.radius.is_finite() || sphere.radius <= 0. || sphere.local.iter().any(|x| !x.is_finite()))
        {
            return Err("body constraints require a measured hull and surveyed obstacles".into());
        }
        let radius = self.hull.iter().map(|sphere| sphere.radius).fold(0., f32::max);
        let shapes = self.shapes.iter().map(|shape| {
            let primitive = pack(shape)?.geometry().ok_or("body constraints require qualified static shapes")?;
            Ok((bounds(shape, radius)?, primitive))
        }).collect::<SearchResult<_>>()?;
        Ok(BodyCheck { hull: self.hull, shapes })
    }
}

impl BodyCheck {
    pub(super) fn contacts(&self, run: &RouteEvaluation, release: &RouteRelease) -> usize {
        let initial = release.state.as_ref().expect("a moving body check needs a measured release");
        let mut previous = (initial.position, initial.axes);
        let mut hits = 0;
        for sample in run.trace.as_deref().unwrap_or_default() {
            let [x, z] = sample.position;
            let next = ([x, sample.elevation, z], sample.body_axes);
            for sphere in &self.hull {
                let center = world(sphere.local, previous.1, previous.0);
                let delta = sub(world(sphere.local, next.1, next.0), center);
                let ray = BodyRay { center, delta };
                let sweep = Sweep { center, delta, radius: sphere.radius };
                if self.shapes.iter().any(|(bounds, shape)|
                    bounds.intersects(ray) && shape.sweep(sweep).fraction.is_finite()) {
                    hits += 1;
                }
            }
            previous = next;
        }
        hits
    }
}
