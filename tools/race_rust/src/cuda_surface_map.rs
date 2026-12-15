//! Offline OptiX surface-map experiment. The indexed CUDA query remains authoritative.
use super::*;
use serde::Serialize;

const UNKNOWN: u32 = u32::MAX;
// Includes f32 rounding at the index's coordinate limit of 100 km.
const PAD: f64 = 0.02;
const TILE: i32 = 8;

#[derive(Serialize)]
struct Probe {
    origin: V3,
    up: V3,
    reach: f32,
}

fn load_asphalt(scene: &str) -> Result<Asphalt> {
    let asphalt: Asphalt = serde_json::from_slice(&fs::read(scene)?)?;
    if asphalt.planes.len() != asphalt.triangles.len() || asphalt.triangles.len() >= UNKNOWN as usize {
        return Err("invalid scene triangle count".into());
    }
    Ok(asphalt)
}

fn overlaps(vertices: [[f64; 2]; 3], orientation: f64, x: i32, z: i32) -> bool {
    let low = [f64::from(x) - PAD, f64::from(z) - PAD];
    let high = [f64::from(x) + 1. + PAD, f64::from(z) + 1. + PAD];
    for (a, b) in vertices.iter().zip(vertices.iter().cycle().skip(1)) {
        let nx = (a[1] - b[1]) * orientation;
        let nz = (b[0] - a[0]) * orientation;
        let support_x = if nx >= 0. { high[0] } else { low[0] };
        let support_z = if nz >= 0. { high[1] } else { low[1] };
        if nx * (support_x - a[0]) + nz * (support_z - a[1]) < -1e-8 * (1. + nx.abs() + nz.abs()) {
            return false;
        }
    }
    true
}

fn candidate_cells(asphalt: &Asphalt) -> Result<BTreeMap<(i32, i32), u32>> {
    let mut cells = BTreeMap::new();
    let mut work = 0_u64;
    for (id, &[x, z, ux, uz, vx, vz, area]) in asphalt.triangles.iter().enumerate() {
        let vertices = [[x, z], [x + ux, z + uz], [x + vx, z + vz]];
        let actual_area = ux * vz - uz * vx;
        if vertices.iter().flatten().any(|v| !v.is_finite() || v.abs() > 100_000.)
            || !area.is_finite() || area == 0. || actual_area != area
        {
            return Err("invalid static surface triangle".into());
        }
        let bounds = |axis| {
            let values = vertices.map(|p| -> f64 { p[axis] });
            let min = values.into_iter().fold(f64::INFINITY, f64::min);
            let max = values.into_iter().fold(f64::NEG_INFINITY, f64::max);
            ((min - PAD).floor() as i32, (max + PAD).floor() as i32)
        };
        let (left, right) = bounds(0);
        let (near, far) = bounds(1);
        work += (right - left + 1) as u64 * (far - near + 1) as u64;
        if work > 10_000_000 {
            return Err("surface map cell build budget exceeded".into());
        }
        for cx in left..=right {
            for cz in near..=far {
                if overlaps(vertices, area.signum(), cx, cz) {
                    cells.entry((cx, cz)).and_modify(|previous| *previous = UNKNOWN).or_insert(id as u32);
                }
            }
        }
    }
    Ok(cells)
}

fn probe_cells<'a>(asphalt: &'a Asphalt, cells: &'a BTreeMap<(i32, i32), u32>)
    -> impl Iterator<Item = ((i32, i32), u32, Probe)> + 'a
{
    cells.iter().filter_map(|(&(x, z), &id)| {
        let &[nx, ny, nz, offset] = asphalt.planes.get(id as usize)?;
        let (px, pz) = (x as f32 + 0.5, z as f32 + 0.5);
        let py = -(px * nx + pz * nz + offset) / ny + 1.;
        py.is_finite().then_some(((x, z), id, Probe { origin: [px, py, pz], up: [0., 1., 0.], reach: 2. }))
    })
}

pub fn probes(scene: &str) -> Result<()> {
    let asphalt = load_asphalt(scene)?;
    let cells = candidate_cells(&asphalt)?;
    let rays: Vec<_> = probe_cells(&asphalt, &cells).map(|(_, _, ray)| ray).collect();
    println!("{}", serde_json::to_string(&json!({"rays": rays}))?);
    Ok(())
}

fn tile_id(grid: &Grid, x: i32, z: i32) -> Option<usize> {
    let cx = x.div_euclid(TILE) - grid.left;
    let cz = z.div_euclid(TILE) - grid.near;
    (cx >= 0 && cz >= 0 && cx < grid.width && cz < grid.height)
        .then_some((cz * grid.width + cx) as usize)
}

fn slot(x: i32, z: i32) -> usize {
    (z.rem_euclid(TILE) * TILE + x.rem_euclid(TILE)) as usize
}

pub fn bench(scene: &str, fixture: &str, suggestions: &str, cubin: &str) -> Result<()> {
    let asphalt = load_asphalt(scene)?;
    let QueryFixture::Explicit { rays } = serde_json::from_slice(&fs::read(fixture)?)? else {
        return Err("surface map requires an explicit ray fixture".into());
    };
    if rays.is_empty() || rays.iter().any(|ray| {
        !ray.reach.is_finite() || ray.reach <= 0. ||
        ray.origin.iter().any(|v| !v.is_finite()) ||
        !(0.999..=1.001).contains(&ray.up.iter().map(|v| v * v).sum::<f32>())
    }) {
        return Err("expected nonempty finite road rays with unit up vectors and positive reach".into());
    }
    let suggestions: Vec<u32> = serde_json::from_slice(&fs::read(suggestions)?)?;
    let index = RoadIndex::new(&asphalt.triangles).ok_or("road index could not be constructed")?;
    let (mut grid, offsets, indices) = Grid::from_index(&index)?;
    let start = Instant::now();
    let cells = candidate_cells(&asphalt)?;
    let probes = probe_cells(&asphalt, &cells);
    if probes.count() != suggestions.len() {
        return Err("surface map proposals and probes differ in count".into());
    }
    let mut tiles = vec![UNKNOWN; (grid.width * grid.height) as usize];
    let mut surface = Vec::new();
    let mut certified = 0;
    for (((x, z), id, _), proposed) in probe_cells(&asphalt, &cells).zip(&suggestions) {
        if id != *proposed {
            continue;
        }
        let Some(tile) = tile_id(&grid, x, z) else { continue };
        let candidates = &indices[offsets[tile] as usize..offsets[tile + 1] as usize];
        if candidates.binary_search(&id).is_err() {
            continue;
        }
        if tiles[tile] == UNKNOWN {
            tiles[tile] = surface.len().try_into()?;
            surface.resize(surface.len() + (TILE * TILE) as usize, UNKNOWN);
        }
        surface[tiles[tile] as usize + slot(x, z)] = id;
        certified += 1;
    }
    if surface.is_empty() { surface.push(UNKNOWN); }
    let cert_ms = start.elapsed().as_secs_f64() * 1_000.;
    let mut map_rays = 0;
    let mut removed_candidates = 0;
    for ray in &rays {
        let [ox, _, oz] = ray.origin;
        let (dx, dz) = (-(ray.reach * ray.up[0]), -(ray.reach * ray.up[2]));
        if dx.abs() > 2. || dz.abs() > 2. || ox.abs() > 100_000. || oz.abs() > 100_000. {
            continue;
        }
        let (x, z) = (ox.floor() as i32, oz.floor() as i32);
        if (ox + dx).floor() as i32 != x || (oz + dz).floor() as i32 != z { continue; }
        let Some(tile) = tile_id(&grid, x, z) else { continue };
        if tiles[tile] != UNKNOWN && surface[tiles[tile] as usize + slot(x, z)] != UNKNOWN {
            map_rays += 1;
            removed_candidates += offsets[tile + 1] - offsets[tile] - 1;
        }
    }
    let _context = Context::open()?;
    let module = Module::load(&fs::read(cubin)?)?;
    let kernels = [module.function(c"road_hits")?, module.function(c"road_hits_map")?];
    let planes = DeviceBuffer::from_slice(&asphalt.planes)?;
    let triangles = DeviceBuffer::from_slice(&asphalt.triangles)?;
    let offset_buffer = DeviceBuffer::from_slice(&offsets)?;
    let index_buffer = DeviceBuffer::from_slice(&indices)?;
    let tile_buffer = DeviceBuffer::from_slice(&tiles)?;
    let map_buffer = DeviceBuffer::from_slice(&surface)?;
    let mut measurements = Vec::new();
    let mut diffs = 0;
    for size in [96, 4096, rays.len(), 524_288] {
        let batch: Vec<_> = rays.iter().copied().cycle().take(size).collect();
        let input = DeviceBuffer::from_slice(&batch)?;
        let output = DeviceBuffer::allocate(size * size_of::<Hit>())?;
        let mut dispatch = |path: usize| -> io::Result<()> {
            let mut count = batch.len() as u32;
            let mut triangle_count = asphalt.triangles.len() as u32;
            let mut addresses = [input.address, planes.address, triangles.address, offset_buffer.address,
                                 index_buffer.address, output.address, tile_buffer.address, map_buffer.address];
            let address = addresses.as_mut_ptr();
            unsafe {
                let mut parameters = [
                    address.cast(), (&mut count as *mut u32).cast(),
                    address.add(1).cast(), address.add(2).cast(), (&mut triangle_count as *mut u32).cast(),
                    (&mut grid as *mut Grid).cast(), address.add(3).cast(), address.add(4).cast(),
                    address.add(5).cast(), address.add(6).cast(), address.add(7).cast(),
                ];
                check(cuLaunchKernel(kernels[path], count.div_ceil(128), 1, 1, 128, 1, 1, 0,
                                     null_mut(), parameters.as_mut_ptr(), null_mut()), "dispatch surface rays")?;
                check(cuCtxSynchronize(), "wait for surface rays")
            }
        };
        dispatch(0)?;
        dispatch(1)?;
        let mut times = [Vec::new(), Vec::new()];
        for sample in 0..15 {
            for path in [sample % 2, 1 - sample % 2] {
                let start = Instant::now();
                dispatch(path)?;
                times[path].push(start.elapsed().as_secs_f64() * 1_000.);
            }
        }
        let [direct_ms, mapped_ms] = times.map(|mut samples| {
            samples.sort_by(f64::total_cmp);
            samples[samples.len() / 2]
        });
        let mut hits = [vec![Hit::default(); size], vec![Hit::default(); size]];
        for (path, result) in hits.iter_mut().enumerate() {
            dispatch(path)?;
            output.download(result)?;
        }
        let differences = hits[0].iter().zip(&hits[1]).filter(|(a, b)| {
            a.point.map(f32::to_bits) != b.point.map(f32::to_bits)
                || a.normal.map(f32::to_bits) != b.normal.map(f32::to_bits)
        }).count();
        diffs += differences;
        measurements.push(json!({"queries": size, "direct_ms": direct_ms, "mapped_ms": mapped_ms, "differences": differences}));
    }
    println!("{}", serde_json::to_string_pretty(&json!({
        "geometry_triangles": asphalt.triangles.len(), "rays": rays.len(), "map_rays": map_rays,
        "removed_candidate_visits": removed_candidates, "probes": suggestions.len(),
        "certified_cells": certified, "ambiguous_cells": cells.values().filter(|&&id| id == UNKNOWN).count(),
        "map_bytes": size_of_val(tiles.as_slice()) + size_of_val(surface.as_slice()),
        "certification_ms": cert_ms, "batches": measurements
    }))?);
    if diffs != 0 { return Err("surface map changed exact road hits".into()); }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cell_overlap_is_conservative_at_diagonal_and_negative_coordinates() {
        let triangle = [[-4., -4.], [0., -4.], [-4., 0.]];
        assert!(overlaps(triangle, 1., -4, -4));
        assert!(overlaps(triangle, 1., -3, -1));
        assert!(!overlaps(triangle, 1., -2, -1));
        assert_eq!(slot(-1, -8), 7);
        assert_eq!(slot(-8, -1), 56);
    }
}
