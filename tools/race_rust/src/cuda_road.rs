//! Offline comparison against the production indexed CPU road query.
use crate::contacts::{RoadIndex, Triangle};
use crate::pose::{V3, frame_axes, world};
use crate::suspension::Wheel;
use serde::Deserialize;
use serde_json::json;
use std::collections::BTreeMap;
use std::error::Error;
use std::ffi::{CStr, c_int, c_uint, c_void};
use std::fs;
use std::io;
use std::mem::size_of_val;
use std::ptr::null_mut;
use std::time::Instant;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
type Handle = *mut c_void;

#[link(name = "cuda")]
unsafe extern "system" {
    fn cuInit(flags: c_uint) -> c_int;
    fn cuDeviceGet(device: *mut c_int, ordinal: c_int) -> c_int;
    #[cfg(feature = "cuda-resident-bench")]
    fn cuDeviceGetAttribute(value: *mut c_int, attribute: c_int, device: c_int) -> c_int;
    fn cuCtxCreate_v2(context: *mut Handle, flags: c_uint, device: c_int) -> c_int;
    fn cuCtxDestroy_v2(context: Handle) -> c_int;
    fn cuCtxSynchronize() -> c_int;
    #[cfg(feature = "cuda-resident-bench")]
    fn cuCtxSetLimit(limit: c_int, value: usize) -> c_int;
    fn cuModuleLoadData(module: *mut Handle, image: *const c_void) -> c_int;
    fn cuModuleUnload(module: Handle) -> c_int;
    fn cuModuleGetFunction(function: *mut Handle, module: Handle, name: *const i8) -> c_int;
    #[cfg(feature = "cuda-resident-bench")]
    fn cuFuncGetAttribute(value: *mut c_int, attribute: c_int, function: Handle) -> c_int;
    #[cfg(feature = "cuda-resident-bench")]
    fn cuOccupancyMaxActiveBlocksPerMultiprocessor(
        blocks: *mut c_int, function: Handle, block_size: c_int, dynamic_smem: usize,
    ) -> c_int;
    fn cuMemAlloc_v2(address: *mut u64, bytes: usize) -> c_int;
    fn cuMemFree_v2(address: u64) -> c_int;
    fn cuMemcpyHtoD_v2(address: u64, host: *const c_void, bytes: usize) -> c_int;
    fn cuMemcpyDtoH_v2(host: *mut c_void, address: u64, bytes: usize) -> c_int;
    fn cuLaunchKernel(
        function: Handle, grid_x: c_uint, grid_y: c_uint, grid_z: c_uint,
        block_x: c_uint, block_y: c_uint, block_z: c_uint, shared: c_uint,
        stream: Handle, arguments: *mut *mut c_void, extra: *mut *mut c_void,
    ) -> c_int;
}

fn check(code: c_int, operation: &str) -> io::Result<()> {
    if code == 0 { Ok(()) } else { Err(io::Error::other(format!("{operation}: CUDA error {code}"))) }
}

struct Context(Handle);

impl Context {
    fn open() -> io::Result<Self> {
        let mut device = 0;
        let mut context = null_mut();
        unsafe {
            check(cuInit(0), "initialize driver")?;
            check(cuDeviceGet(&mut device, 0), "select device")?;
            check(cuCtxCreate_v2(&mut context, 0, device), "create context")?;
        }
        Ok(Self(context))
    }
}

impl Drop for Context {
    fn drop(&mut self) { unsafe { cuCtxDestroy_v2(self.0); } }
}

struct Module(Handle);

impl Module {
    fn load(image: &[u8]) -> io::Result<Self> {
        let mut module = null_mut();
        unsafe { check(cuModuleLoadData(&mut module, image.as_ptr().cast()), "load road kernel")?; }
        Ok(Self(module))
    }

    fn function(&self, name: &CStr) -> io::Result<Handle> {
        let mut function = null_mut();
        unsafe { check(cuModuleGetFunction(&mut function, self.0, name.as_ptr()), "find kernel")?; }
        Ok(function)
    }
}

impl Drop for Module {
    fn drop(&mut self) { unsafe { cuModuleUnload(self.0); } }
}

struct DeviceBuffer { address: u64, bytes: usize }

impl DeviceBuffer {
    fn allocate(bytes: usize) -> io::Result<Self> {
        let mut address = 0;
        unsafe { check(cuMemAlloc_v2(&mut address, bytes), "allocate device buffer")?; }
        Ok(Self { address, bytes })
    }

    fn upload<T>(&self, source: &[T]) -> io::Result<()> {
        let bytes = size_of_val(source);
        assert!(bytes <= self.bytes);
        unsafe { check(cuMemcpyHtoD_v2(self.address, source.as_ptr().cast(), bytes), "upload device buffer") }
    }

    fn download<T: Copy>(&self, destination: &mut [T]) -> io::Result<()> {
        let bytes = size_of_val(destination);
        assert!(bytes <= self.bytes);
        unsafe { check(cuMemcpyDtoH_v2(destination.as_mut_ptr().cast(), self.address, bytes), "read device buffer") }
    }

    fn from_slice<T>(slice: &[T]) -> io::Result<Self> {
        let bytes = size_of_val(slice);
        let buffer = Self::allocate(bytes.max(1))?;
        if bytes != 0 { buffer.upload(slice)?; }
        Ok(buffer)
    }
}

impl Drop for DeviceBuffer {
    fn drop(&mut self) { unsafe { cuMemFree_v2(self.address); } }
}

#[cfg(feature = "cuda-resident-bench")]
pub(crate) fn body_bounds(
    image: &[u8], rays: &[crate::body_contact::BodyRay], bounds: &[crate::body_contact::Bounds],
    output: &mut [u32],
) -> io::Result<f64> {
    let _context = Context::open()?;
    let module = Module::load(image)?;
    let kernel = module.function(c"resident_body_bounds")?;
    let rays = DeviceBuffer::from_slice(rays)?;
    let bounds_gpu = DeviceBuffer::from_slice(bounds)?;
    let output_gpu = DeviceBuffer::allocate(size_of_val(output))?;
    let (mut input, mut geometry, mut result) = (rays.address, bounds_gpu.address, output_gpu.address);
    let mut bounds_count = u32::try_from(bounds.len()).map_err(io::Error::other)?;
    let mut words_per_ray = bounds_count.div_ceil(32);
    let mut word_count = u32::try_from(output.len()).map_err(io::Error::other)?;
    let mut args = [(&mut input as *mut u64).cast(), (&mut geometry as *mut u64).cast(),
                    (&mut result as *mut u64).cast(), (&mut bounds_count as *mut u32).cast(),
                    (&mut words_per_ray as *mut u32).cast(), (&mut word_count as *mut u32).cast()];
    let block = 128;
    let mut launch = || -> io::Result<()> {
        unsafe {
            check(cuLaunchKernel(kernel, word_count.div_ceil(block), 1, 1, block, 1, 1, 0, null_mut(),
                                 args.as_mut_ptr(), null_mut()), "launch body bounds kernel")?;
            check(cuCtxSynchronize(), "synchronize body bounds")
        }
    };
    launch()?;
    let mut timings = [0.; 9];
    for time in &mut timings {
        let started = Instant::now();
        launch()?;
        *time = started.elapsed().as_secs_f64() * 1000.;
    }
    timings.sort_by(f64::total_cmp);
    output_gpu.download(output)?;
    Ok(timings[4])
}

#[cfg(feature = "cuda-resident-bench")]
pub(crate) fn body_sweeps(
    image: &[u8], sweeps: &[crate::body_contact::Sweep], shapes: &[crate::body_contact::Primitive],
    output: &mut [crate::body_contact::Contact],
) -> io::Result<f64> {
    let _context = Context::open()?;
    let module = Module::load(image)?;
    let kernel = module.function(c"resident_body_sweeps")?;
    let sweeps = DeviceBuffer::from_slice(sweeps)?;
    let shapes_gpu = DeviceBuffer::from_slice(shapes)?;
    let output_gpu = DeviceBuffer::allocate(size_of_val(output))?;
    let (mut input, mut geometry, mut result) = (sweeps.address, shapes_gpu.address, output_gpu.address);
    let mut shape_count = u32::try_from(shapes.len()).map_err(io::Error::other)?;
    let mut pair_count = u32::try_from(output.len()).map_err(io::Error::other)?;
    let mut args = [(&mut input as *mut u64).cast(), (&mut geometry as *mut u64).cast(),
                    (&mut result as *mut u64).cast(), (&mut shape_count as *mut u32).cast(),
                    (&mut pair_count as *mut u32).cast()];
    let block = 128;
    let started = Instant::now();
    unsafe {
        check(cuLaunchKernel(kernel, pair_count.div_ceil(block), 1, 1, block, 1, 1, 0, null_mut(),
                             args.as_mut_ptr(), null_mut()), "launch body sweep kernel")?;
        check(cuCtxSynchronize(), "synchronize body sweeps")?;
    }
    let wall_ms = started.elapsed().as_secs_f64() * 1000.;
    output_gpu.download(output)?;
    Ok(wall_ms)
}

#[repr(C)]
#[derive(Clone, Copy, Deserialize)]
struct Ray { origin: V3, up: V3, reach: f32 }

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Hit { point: V3, normal: V3 }

#[repr(C)]
struct Grid { left: i32, near: i32, width: i32, height: i32 }

impl Grid {
    fn from_index(index: &RoadIndex) -> Result<(Self, Vec<u32>, Vec<u32>)> {
        let left = index.cells.keys().map(|&(x, _)| x).min().ok_or("empty road")?;
        let right = index.cells.keys().map(|&(x, _)| x).max().unwrap();
        let near = index.cells.keys().map(|&(_, z)| z).min().unwrap();
        let far = index.cells.keys().map(|&(_, z)| z).max().unwrap();
        let (width, height) = (right - left + 1, far - near + 1);
        if i64::from(width) * i64::from(height) > 1_000_000 {
            return Err("road index is too sparse for this dense benchmark grid".into());
        }
        let (mut offsets, mut indices) = (vec![0], Vec::new());
        for z in near..=far {
            for x in left..=right {
                if let Some(cell) = index.cells.get(&(x, z)) {
                    indices.extend(cell.iter().map(|&id| id as u32));
                }
                offsets.push(indices.len().try_into()?);
            }
        }
        Ok((Self { left, near, width, height }, offsets, indices))
    }
}

#[derive(Deserialize)]
struct Asphalt {
    wheels: [Wheel; 4],
    planes: Vec<[f32; 4]>,
    triangles: Vec<Triangle>,
}

#[derive(Deserialize)]
struct Witness { raw: Vec<Vec<u32>> }

#[derive(Deserialize)]
#[serde(untagged)]
enum QueryFixture {
    Explicit { rays: Vec<Ray> },
    Native(BTreeMap<String, Witness>),
}

fn capture_rays(witness: &Witness, wheels: &[Wheel; 4]) -> Result<Vec<Ray>> {
    let mut rays = Vec::with_capacity(witness.raw.len() * wheels.len());
    for sample in &witness.raw {
        if sample.len() != 171 { return Err("expected the 1.2 Bolt native trace words".into()); }
        let vec_at = |start: usize| std::array::from_fn(|j| f32::from_bits(sample[start + j]));
        let axes = [vec_at(15), vec_at(18), vec_at(12)];
        let basis = frame_axes(axes);
        for (i, wheel) in wheels.iter().enumerate() {
            let offset = f32::from_bits(sample[62 + 34 * i]);
            rays.push(Ray { origin: world(wheel.mount, basis, vec_at(0)), up: axes[1],
                            reach: (wheel.radius + wheel.free) + offset });
        }
    }
    if rays.is_empty() { return Err("no native rays".into()); }
    Ok(rays)
}

fn cpu(index: &RoadIndex, asphalt: &Asphalt, rays: &[Ray], hits: &mut [Hit], workers: usize) {
    let chunk = rays.len().div_ceil(workers);
    std::thread::scope(|scope| {
        for (queries, output) in rays.chunks(chunk).zip(hits.chunks_mut(chunk)) {
            scope.spawn(move || {
                for (ray, hit) in queries.iter().zip(output) {
                    let (point, normal) = index.hit(ray.origin, ray.up, ray.reach, &asphalt.planes, &asphalt.triangles);
                    *hit = Hit { point, normal };
                }
            });
        }
    });
}

fn median_ms(operation: impl FnMut() -> io::Result<()>) -> io::Result<f64> {
    median_repeated_ms(9, operation)
}

fn median_repeated_ms(samples: usize, mut operation: impl FnMut() -> io::Result<()>) -> io::Result<f64> {
    operation()?;
    let mut times = Vec::with_capacity(samples);
    for _ in 0..samples {
        let start = Instant::now();
        operation()?;
        times.push(start.elapsed().as_secs_f64() * 1000.);
    }
    times.sort_by(f64::total_cmp);
    Ok(times[times.len() / 2])
}

pub fn reference_hits(scene: &str, fixture: &str) -> Result<()> {
    let asphalt: Asphalt = serde_json::from_slice(&fs::read(scene)?)?;
    if asphalt.planes.len() != asphalt.triangles.len() { return Err("road planes and triangles differ in count".into()); }
    let QueryFixture::Explicit { rays } = serde_json::from_slice(&fs::read(fixture)?)? else {
        return Err("reference hits require an explicit ray fixture".into());
    };
    let index = RoadIndex::new(&asphalt.triangles).ok_or("road index could not be constructed")?;
    let hits: Vec<_> = rays.iter().map(|ray| {
        let (point, normal, primitive) = index.hit_indexed(ray.origin, ray.up, ray.reach, &asphalt.planes, &asphalt.triangles);
        point[0].is_finite().then_some((primitive, point, normal))
    }).collect();
    println!("{}", serde_json::to_string(&hits)?);
    Ok(())
}

pub fn run(scene: &str, trace: &str, cubin: &str, measured_reach: bool) -> Result<()> {
    let asphalt: Asphalt = serde_json::from_slice(&fs::read(scene)?)?;
    if asphalt.planes.len() != asphalt.triangles.len() { return Err("road planes and triangles differ in count".into()); }
    let fixture: QueryFixture = serde_json::from_slice(&fs::read(trace)?)?;
    let (mut original, input_kind) = match fixture {
        QueryFixture::Explicit { rays } => (rays, "explicit"),
        QueryFixture::Native(witnesses) => {
            let mut rays = Vec::new();
            for witness in witnesses.values() {
                rays.extend(capture_rays(witness, &asphalt.wheels)?);
            }
            (rays, "native")
        }
    };
    if original.is_empty() || original.iter().any(|ray| {
        !ray.reach.is_finite() || ray.reach <= 0. ||
            ray.origin.iter().any(|value| !value.is_finite()) ||
            !(0.999..=1.001).contains(&ray.up.iter().map(|value| value * value).sum::<f32>())
    }) {
        return Err("expected nonempty finite road rays with unit up vectors and positive reach".into());
    }
    let input_rays = original.len();
    let shifted: Vec<_> = original.iter().step_by(16).map(|ray| {
        let mut ray = *ray;
        ray.origin[0] += 9.;
        ray
    }).collect();
    original.extend(shifted);
    let before = RoadIndex::new(&asphalt.triangles).ok_or("road index could not be constructed")?;
    let lateral_reach = |ray: &Ray| f64::from((ray.reach * ray.up[0]).abs().max((ray.reach * ray.up[2]).abs()));
    let reach = if measured_reach {
        original.iter().map(lateral_reach).fold(0., f64::max).min(RoadIndex::RAY_M)
    } else { RoadIndex::RAY_M };
    let index = if measured_reach {
        let index = RoadIndex::for_reach(&asphalt.triangles, reach).ok_or("measured road index could not be constructed")?;
        for ray in &original {
            let hit = |index: &RoadIndex| {
                let (point, normal, id) = index.hit_indexed(ray.origin, ray.up, ray.reach, &asphalt.planes, &asphalt.triangles);
                point[0].is_finite().then(|| (point.map(f32::to_bits), normal.map(f32::to_bits), id))
            };
            if hit(&before) != hit(&index) { return Err("measured road index changed a primitive, point or normal".into()); }
        }
        index
    } else { before };
    let (mut grid, offsets, indices) = Grid::from_index(&index)?;
    let index_references = indices.len();
    let workers = std::thread::available_parallelism().map_or(1, usize::from);
    let _context = Context::open()?;
    let module = Module::load(&fs::read(cubin)?)?;
    let kernel = module.function(c"road_hits")?;
    let planes = DeviceBuffer::from_slice(&asphalt.planes)?;
    let triangles = DeviceBuffer::from_slice(&asphalt.triangles)?;
    let offsets = DeviceBuffer::from_slice(&offsets)?;
    let indices = DeviceBuffer::from_slice(&indices)?;
    let mut results = Vec::new();
    for size in [96_usize, 4096, 32_768, 131_072, 524_288] {
        let rays: Vec<_> = original.iter().copied().cycle().take(size).collect();
        let (mut expected, mut actual) = (vec![Hit::default(); size], vec![Hit::default(); size]);
        let input = DeviceBuffer::from_slice(&rays)?;
        let output = DeviceBuffer::allocate(size_of_val(actual.as_slice()))?;
        let cpu_ms = median_ms(|| { cpu(&index, &asphalt, &rays, &mut expected, workers); Ok(()) })?;
        let mut dispatch = || -> io::Result<()> {
            let mut count = size as u32;
            let mut plane_count = asphalt.planes.len() as u32;
            let (mut rays, mut planes, mut triangles) = (input.address, planes.address, triangles.address);
            let (mut offsets, mut indices, mut hits) = (offsets.address, indices.address, output.address);
            let mut parameters = [
                (&mut rays as *mut u64).cast(), (&mut count as *mut u32).cast(),
                (&mut planes as *mut u64).cast(), (&mut triangles as *mut u64).cast(),
                (&mut plane_count as *mut u32).cast(), (&mut grid as *mut Grid).cast(),
                (&mut offsets as *mut u64).cast(), (&mut indices as *mut u64).cast(),
                (&mut hits as *mut u64).cast(),
            ];
            unsafe {
                check(cuLaunchKernel(kernel, count.div_ceil(128), 1, 1, 128, 1, 1, 0,
                                     null_mut(), parameters.as_mut_ptr(), null_mut()), "dispatch road rays")?;
                check(cuCtxSynchronize(), "wait for road rays")
            }
        };
        let gpu_resident_ms = median_ms(&mut dispatch)?;
        let gpu_roundtrip_ms = median_ms(|| { input.upload(&rays)?; dispatch()?; output.download(&mut actual) })?;
        let (mut misses, mut classification_diff, mut bit_diff) = (0, 0, 0);
        let (mut point_error, mut normal_error) = (0_f32, 0_f32);
        for (expected, actual) in expected.iter().zip(&actual) {
            let host_hit = expected.point[0].is_finite();
            let gpu_hit = actual.point[0].is_finite();
            misses += usize::from(!host_hit);
            classification_diff += usize::from(host_hit != gpu_hit);
            if !(host_hit && gpu_hit) { continue; }
            for i in 0..3 {
                point_error = point_error.max((expected.point[i] - actual.point[i]).abs());
                normal_error = normal_error.max((expected.normal[i] - actual.normal[i]).abs());
            }
            bit_diff += usize::from((expected.point, expected.normal) != (actual.point, actual.normal));
        }
        results.push(json!({
            "queries": size, "cpu_ms": cpu_ms, "gpu_resident_ms": gpu_resident_ms, "gpu_roundtrip_ms": gpu_roundtrip_ms,
            "reference_misses": misses, "classification_diff": classification_diff, "different_hits": bit_diff,
            "max_point_error_m": point_error, "max_normal_component_error": normal_error,
        }));
    }
    println!("{}", serde_json::to_string_pretty(&json!({
        "geometry_triangles": asphalt.triangles.len(), "cpu_workers": workers,
        "indexed_horizontal_reach_m":reach,"index_references":index_references,
        "input_kind": input_kind, "input_rays": input_rays,
        "native_rays": if input_kind == "native" { input_rays } else { 0 },
        "shifted_rays": original.len() - input_rays, "batches": results,
    }))?);
    Ok(())
}

#[cfg(feature = "cuda-resident-bench")]
#[path = "cuda_resident.rs"]
pub mod resident;

#[cfg(feature = "cuda-resident-bench")]
#[path = "body_rt.rs"]
pub mod body_rt;

#[path = "cuda_tensor.rs"]
pub mod tensor;

#[path = "cuda_surface_map.rs"]
pub mod surface_map;
