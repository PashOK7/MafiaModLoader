pub struct RoadIndex<'a> {
    pub bounds: [i32; 4],
    pub offsets: &'a [u32],
    pub indices: &'a [u32],
}

impl RoadIndex<'_> {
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
            || [reach * ux, reach * uz].iter().any(|v| !v.is_finite() || v.abs() > 2.)
        {
            return road_hit_indexed(origin, up, reach, planes, triangles);
        }
        let [left, near, width, height] = self.bounds;
        let column = (x * 0.125).floor() as i32 - left;
        let row = (z * 0.125).floor() as i32 - near;
        if column < 0 || column >= width || row < 0 || row >= height {
            return ([f32::NAN; 3], [f32::NAN; 3], usize::MAX);
        }
        let cell = (row * width + column) as usize;
        let ids = &self.indices[self.offsets[cell] as usize..self.offsets[cell + 1] as usize];
        road_hit_candidates(origin, up, reach, ids.iter().map(|&i| {
            let i = i as usize;
            (i, (&planes[i], &triangles[i]))
        }))
    }
}
