use super::*;

#[derive(Deserialize)]
struct Fixture {
    rows: Vec<[f32; 16]>,
    weights: [[f32; 16]; 16],
}

fn launch_scores(kernel: Handle, blocks: u32, mut input: u64, mut weights: u64, mut output: u64) -> io::Result<()> {
    let mut args = [(&mut input as *mut u64).cast(), (&mut weights as *mut u64).cast(),
        (&mut output as *mut u64).cast()];
    unsafe {
        check(cuLaunchKernel(kernel, blocks, 1, 1, 32, 1, 1, 0, null_mut(),
            args.as_mut_ptr(), null_mut()), "dispatch candidate scores")?;
        check(cuCtxSynchronize(), "complete candidate scores")
    }
}

#[cfg(feature = "cuda-resident-bench")]
pub(crate) struct Decoder<const N: usize> {
    input: DeviceBuffer,
    weights: DeviceBuffer,
    output: DeviceBuffer,
    kernels: [Handle; 2],
    _module: Module,
}

#[cfg(feature = "cuda-resident-bench")]
impl<const N: usize> Decoder<N> {
    // The caller owns the current rollout CUDA context and keeps it alive.
    pub(crate) fn load(image: &std::path::Path, weights: &[[f32; 16]; 16]) -> Result<Self> {
        if N == 0 || !N.is_multiple_of(16) {
            return Err("proposal batch must contain complete 16-row WMMA tiles".into());
        }
        let module = Module::load(&fs::read(image)?)?;
        Ok(Self {
            input: DeviceBuffer::allocate(size_of::<[[f32; 16]; N]>())?,
            weights: DeviceBuffer::from_slice(weights)?,
            output: DeviceBuffer::allocate(size_of::<[[f32; 16]; N]>())?,
            kernels: [module.function(c"score_fp32")?, module.function(c"score_tensor")?],
            _module: module,
        })
    }

    pub(crate) fn update_weights(&mut self, weights: &[[f32; 16]; 16]) -> Result<()> {
        Ok(self.weights.upload(weights)?)
    }

    pub(crate) fn decode(&self, rows: &[[f32; 16]; N], tensor: bool) -> Result<([[f32; 16]; N], [f64; 2])> {
        let mut output = [[0.; 16]; N];
        let transfer = Instant::now();
        self.input.upload(rows)?;
        let start = Instant::now();
        launch_scores(self.kernels[usize::from(tensor)], (N / 16).try_into()?,
            self.input.address, self.weights.address, self.output.address)?;
        let synchronized = start.elapsed().as_secs_f64();
        self.output.download(&mut output)?;
        Ok((output, [transfer.elapsed().as_secs_f64(), synchronized]))
    }
}

pub fn run(fixture: &str, image: &str) -> Result<()> {
    let fixture: Fixture = serde_json::from_slice(&fs::read(fixture)?)?;
    if fixture.rows.is_empty() || fixture.rows.len() > 262_144
        || fixture.rows.iter().flatten().chain(fixture.weights.iter().flatten())
            .any(|value| !value.is_finite() || value.abs() > 65_504.)
    {
        return Err("expected nonempty finite scoring rows representable in FP16".into());
    }
    let mut rows = fixture.rows.clone();
    rows.resize(rows.len().next_multiple_of(16), [0.; 16]);
    let blocks = u32::try_from(rows.len() / 16)?;
    let _context = Context::open()?;
    let module = Module::load(&fs::read(image)?)?;
    let input = DeviceBuffer::from_slice(&rows)?;
    let weights = DeviceBuffer::from_slice(&fixture.weights)?;
    let device_scores = DeviceBuffer::allocate(size_of_val(rows.as_slice()))?;
    let mut results = Vec::new();
    let mut timings = Vec::new();
    for name in [c"score_fp32", c"score_tensor"] {
        let kernel = module.function(name)?;
        let mut scores = vec![[0_f32; 16]; rows.len()];
        let dispatch = || launch_scores(kernel, blocks, input.address, weights.address, device_scores.address);
        let resident_ms = median_ms(dispatch)?;
        let roundtrip_ms = median_ms(|| {
            input.upload(&rows)?;
            dispatch()?;
            device_scores.download(&mut scores)
        })?;
        scores.truncate(fixture.rows.len());
        results.push(scores);
        timings.push(json!({"kernel": name.to_str()?, "resident_ms": resident_ms, "roundtrip_ms": roundtrip_ms}));
    }
    let maximum_error = results[0].iter().flatten().zip(results[1].iter().flatten())
        .map(|(expected, actual)| (expected - actual).abs()).fold(0., f32::max);
    println!("{}", serde_json::to_string(&json!({"rows": fixture.rows.len(), "timings": timings,
        "maximum_score_error": maximum_error, "fp32": results[0], "tensor": results[1]}))?);
    Ok(())
}
