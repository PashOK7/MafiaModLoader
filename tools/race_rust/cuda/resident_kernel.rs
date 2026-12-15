#![no_std]
#![feature(abi_ptx, stdarch_nvptx, core_intrinsics)]
#![allow(internal_features, dead_code)]

mod device_float {
    unsafe extern "C" {
        fn rr_atan2f(y: f32, x: f32) -> f32;
        fn rr_atanf(x: f32) -> f32;
        fn rr_tanf(x: f32) -> f32;
        fn rr_acos(x: f64) -> f64;
        fn rr_tan(x: f64) -> f64;
        fn rr_sin(x: f64) -> f64;
        fn rr_cos(x: f64) -> f64;
    }

    pub trait Float32 {
        fn sqrt(self) -> f32;
        fn floor(self) -> f32;
        fn powi(self, power: i32) -> f32;
        fn atan2(self, x: f32) -> f32;
        fn atan(self) -> f32;
        fn tan(self) -> f32;
    }

    impl Float32 for f32 {
        fn sqrt(self) -> f32 { core::intrinsics::sqrtf32(self) }
        fn floor(self) -> f32 { core::intrinsics::floorf32(self) }
        fn powi(self, power: i32) -> f32 {
            assert_eq!(power, 2);
            self * self
        }
        fn atan2(self, x: f32) -> f32 { unsafe { rr_atan2f(self, x) } }
        fn atan(self) -> f32 { unsafe { rr_atanf(self) } }
        fn tan(self) -> f32 { unsafe { rr_tanf(self) } }
    }

    pub trait Float64 {
        fn sqrt(self) -> f64;
        fn exp(self) -> f64;
        fn acos(self) -> f64;
        fn tan(self) -> f64;
        fn sin(self) -> f64;
        fn cos(self) -> f64;
    }

    impl Float64 for f64 {
        fn sqrt(self) -> f64 { core::intrinsics::sqrtf64(self) }
        fn exp(self) -> f64 { core::intrinsics::expf64(self) }
        fn acos(self) -> f64 { unsafe { rr_acos(self) } }
        fn tan(self) -> f64 { unsafe { rr_tan(self) } }
        fn sin(self) -> f64 { unsafe { rr_sin(self) } }
        fn cos(self) -> f64 { unsafe { rr_cos(self) } }
    }
}

include!(env!("MML_RESIDENT_MODEL"));

// Stackless spatial traversal. The sparse list is owned by this ray.
#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_indexed_body_candidates(
    rays: *const body_contact::BodyRay, nodes: *const body_contact::BodyNode,
    counts: *mut u32, candidates: *mut u32, stride: u32, count: u32,
) {
    let ray_index = body_thread();
    if ray_index >= count { return; }
    unsafe {
        let ray = *rays.add(ray_index as usize);
        let end = (*nodes).skip;
        let mut node_index = 0;
        let mut found = 0;
        while node_index < end {
            let node = *nodes.add(node_index as usize);
            if node.bounds.intersects(ray) {
                if node.primitive != u32::MAX {
                    if found < stride {
                        candidates.add(ray_index as usize * stride as usize + found as usize).write(node.primitive);
                    }
                    found += 1;
                }
                node_index += 1;
            } else {
                node_index = node.skip;
            }
        }
        counts.add(ray_index as usize).write(found);
    }
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_sparse_body_contacts(
    sweeps: *const body_contact::Sweep, shapes: *const body_contact::PackedPrimitive,
    candidates: *const u32, counts: *const u32, output: *mut body_contact::BodyResult,
    stride: u32, count: u32, horizon: f32,
) {
    let ray = body_thread();
    if ray >= count { return; }
    unsafe {
        let found = *counts.add(ray as usize);
        let mut result = body_contact::BodyResult {
            fraction: f32::INFINITY, clearance: horizon, primitive: u32::MAX, unknown: 0,
        };
        if found > stride {
            result.unknown = u32::MAX;  // Invalidate a truncated result.
        } else {
            let sweep = *sweeps.add(ray as usize);
            let row = candidates.add(ray as usize * stride as usize);
            for i in 0..found as usize {
                let id = *row.add(i);
                if let Some(shape) = (*shapes.add(id as usize)).geometry() {
                    let contact = shape.sweep(sweep);
                    result.clearance = result.clearance.min(contact.clearance);
                    if contact.fraction.is_finite() && (contact.fraction < result.fraction
                        || contact.fraction == result.fraction && id < result.primitive)
                    {
                        result.fraction = contact.fraction;
                        result.primitive = id;
                    }
                } else {
                    result.unknown = 1;
                }
            }
        }
        output.add(ray as usize).write(result);
    }
}

fn body_thread() -> u32 {
    (unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    }) as u32
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_body_bounds(
    rays: *const body_contact::BodyRay, bounds: *const body_contact::Bounds, output: *mut u32,
    bounds_count: u32, words_per_ray: u32, word_count: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < word_count {
        let ray = unsafe { *rays.add((index / words_per_ray) as usize) };
        let start = (index % words_per_ray) * 32;
        let mut bits = 0_u32;
        for primitive in start..(start + 32).min(bounds_count) {
            if unsafe { (*bounds.add(primitive as usize)).intersects(ray) } {
                bits |= 1 << (primitive - start);
            }
        }
        unsafe { output.add(index as usize).write(bits); }
    }
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_body_sweeps(
    sweeps: *const body_contact::Sweep, shapes: *const body_contact::Primitive,
    output: *mut body_contact::Contact, face_count: u32, pair_count: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < pair_count {
        unsafe {
            let shape = *shapes.add((index % face_count) as usize);
            output.add(index as usize).write(shape.sweep(*sweeps.add((index / face_count) as usize)));
        }
    }
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    unsafe { core::arch::nvptx::trap() }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_rollouts_v17(batch: *const rollout::Batch, results: *mut rollout::Outcome, count: u32) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    };
    if (index as u32) < count {
        let index = index as usize;
        unsafe { results.add(index).write((*batch).run_case(index)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_guarded_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, split_gate: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        unsafe { results.add(index as usize).write((*batch).run_guarded(index as usize, split_gate)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_preview_route_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::Outcome, count: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        let index = index as usize;
        unsafe { results.add(index).write((*batch).run_case_with_tracking::<true>(index)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_preview_guarded_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, split_gate: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        let index = index as usize;
        unsafe { results.add(index).write((*batch).run_guarded_with_tracking::<true>(index, split_gate)); }
    }
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_observed_preview_v2(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32,
    driver: *const rollout::PreviewMemory, actions: *const rollout::PreviewAction,
    transition: f32, trace: *mut rollout::PreviewStep, broadcast_policy: u32,
) {
    unsafe { observed_preview(batch, results, count, driver, actions, transition, trace, broadcast_policy, 0,
        core::ptr::null_mut(), core::ptr::null(), core::ptr::null_mut()) }
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_observed_preview_split_v1(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32,
    driver: *const rollout::PreviewMemory, actions: *const rollout::PreviewAction,
    transition: f32, trace: *mut rollout::PreviewStep, broadcast_policy: u32, split_gate: u32,
) {
    unsafe { observed_preview(batch, results, count, driver, actions, transition, trace, broadcast_policy, split_gate,
        core::ptr::null_mut(), core::ptr::null(), core::ptr::null_mut()) }
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_observed_passages_v1(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32,
    driver: *const rollout::PreviewMemory, actions: *const rollout::PreviewAction,
    transition: f32, trace: *mut rollout::PreviewStep, broadcast_policy: u32, split_gate: u32,
    speeds: *mut rollout::ObservedSpeeds,
) {
    unsafe { observed_preview(batch, results, count, driver, actions, transition, trace, broadcast_policy, split_gate,
        speeds, core::ptr::null(), core::ptr::null_mut()) }
}

#[unsafe(no_mangle)]
pub(crate) unsafe extern "ptx-kernel" fn resident_observed_join_v1(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32,
    driver: *const rollout::PreviewMemory, actions: *const rollout::PreviewAction,
    transition: f32, trace: *mut rollout::PreviewStep, broadcast_policy: u32, split_gate: u32,
    speeds: *mut rollout::ObservedSpeeds, probe: *const rollout::JoinProbe, motion: *mut rollout::JoinMotion,
) {
    unsafe { observed_preview(batch, results, count, driver, actions, transition, trace, broadcast_policy, split_gate,
        speeds, probe, motion) }
}

#[inline(always)]
unsafe fn observed_preview(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32,
    driver: *const rollout::PreviewMemory, actions: *const rollout::PreviewAction,
    transition: f32, trace: *mut rollout::PreviewStep, broadcast_policy: u32, split_gate: u32,
    speeds: *mut rollout::ObservedSpeeds, probe: *const rollout::JoinProbe, motion: *mut rollout::JoinMotion,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        unsafe {
            let batch = &*batch;
            let index = index as usize;
            let steps = if trace.is_null() { &mut [] }
            else { core::slice::from_raw_parts_mut(trace.add(index * batch.max_ticks), batch.max_ticks) };
            let case = if broadcast_policy != 0 { 0 } else { index };
            let mut observed = rollout::ObservedSpeeds::default();
            let capture = (!speeds.is_null()).then_some(&mut observed);
            let mut observed_motion = rollout::JoinMotion::default();
            let join = probe.as_ref().map(|probe| (probe, &mut observed_motion));
            results.add(index).write(batch.run_observed_preview(case, *driver, *actions.add(index), transition, steps, split_gate, capture, join));
            if !speeds.is_null() { speeds.add(index).write(observed); }
            if !motion.is_null() { motion.add(index).write(observed_motion); }
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_flying_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, start_gate: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        unsafe { results.add(index as usize).write((*batch).run_flying(index as usize, start_gate)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_surface_flying_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, start_gate: u32,
    allowed_materials: u64,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        let index = index as usize;
        unsafe {
            results.add(index).write((*batch).run_flying_with_brake(index, start_gate, 0, &[], allowed_materials));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_flying_speed_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::FlyingSpeedOutcome, count: u32, start_gate: u32,
    allowed_materials: u64,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        let index = index as usize;
        unsafe { results.add(index).write((*batch).run_flying_with_speed(index, start_gate, 0, &[], allowed_materials)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_joint_exit_rollouts_v1(
    batch: *const rollout::Batch, results: *mut rollout::FlyingSpeedOutcome, count: u32,
    start_gate: u32, allowed_materials: u64, flags: u32, exits: *mut core::mem::MaybeUninit<rollout::GateExit>,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        unsafe {
            let batch = &*batch;
            let index = index as usize;
            let releases = batch.releases.len;
            let gates = batch.gates.len;
            // Policy-major results capture gate state for the nominal release only.
            let row = if index % releases == 0 {
                core::slice::from_raw_parts_mut(exits.add(index / releases * gates), gates)
            } else { &mut [] };
            let result = batch.run_flying_with_exits(index, start_gate, allowed_materials, flags, row);
            if let Some(tail) = row.get_mut(result.result.outcome.gates as usize..) {
                for exit in tail { exit.write(rollout::GateExit::default()); }
            }
            results.add(index).write(result);
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_adaptive_steering_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::FlyingSpeedOutcome, count: u32, start_gate: u32,
    allowed_materials: u64, steering_from: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        let index = index as usize;
        unsafe { results.add(index).write((*batch).run_flying_adaptive(index, start_gate, allowed_materials, steering_from)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_preview_tracking_rollouts(
    batch: *const rollout::Batch, results: *mut rollout::FlyingSpeedOutcome, count: u32, start_gate: u32,
    allowed_materials: u64, flags: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        let index = index as usize;
        unsafe { results.add(index).write((*batch).run_flying_configured(index, start_gate, allowed_materials, flags)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_tick_brake(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, start_gate: u32,
    pressures: *const f32, first_tick: u32, length: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as usize;
    if index < count as usize {
        let length = length as usize;
        unsafe {
            let schedule = core::slice::from_raw_parts(pressures.add(index * length), length);
            results.add(index).write((*batch).run_flying_with_brake(0, start_gate, first_tick as usize, schedule, 1 << 1));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_joint_tick_brake(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, start_gate: u32,
    pressures: *const f32, first_tick: u32, length: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as usize;
    if index < count as usize {
        let length = length as usize;
        unsafe {
            let schedule = core::slice::from_raw_parts(pressures.add(index * length), length);
            results.add(index).write((*batch).run_flying_with_brake(index, start_gate, first_tick as usize, schedule, 1 << 1));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_surface_tick_brake(
    batch: *const rollout::Batch, results: *mut rollout::GuardedOutcome, count: u32, start_gate: u32,
    pressures: *const f32, first_tick: u32, length: u32, allowed_materials: u64,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as usize;
    if index < count as usize {
        let length = length as usize;
        unsafe {
            let schedule = core::slice::from_raw_parts(pressures.add(index * length), length);
            let profile = if (*batch).profiles.len == 1 { 0 } else { index };
            results.add(index).write((*batch).run_flying_with_brake(profile, start_gate,
                first_tick as usize, schedule, allowed_materials));
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_capture_flying_prefix(
    batch: *const rollout::Batch, prefix: *mut rollout::Prefix, start_gate: u32, allowed: u64,
) {
    unsafe {
        core::ptr::addr_of_mut!((*prefix).count).write(0);
        (*batch).capture_flying_prefix(&mut *prefix, start_gate, allowed);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_flying_branches(
    batch: *const rollout::Batch, prefix: *const rollout::Prefix, results: *mut rollout::FlyingBranchOutcome,
    count: u32, start_gate: u32, allowed: u64,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        unsafe { results.add(index as usize).write((*batch).run_flying_branch(index as usize, &*prefix, start_gate, allowed)); }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_capture_prefix(batch: *const rollout::Batch, prefix: *mut rollout::Prefix) {
    unsafe {
        core::ptr::addr_of_mut!((*prefix).count).write(0);
        (*batch).capture_prefix(&mut *prefix);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "ptx-kernel" fn resident_branches(
    batch: *const rollout::Batch, prefix: *const rollout::Prefix,
    results: *mut rollout::BranchOutcome, count: u32,
) {
    let index = unsafe {
        core::arch::nvptx::_block_idx_x() * core::arch::nvptx::_block_dim_x() + core::arch::nvptx::_thread_idx_x()
    } as u32;
    if index < count {
        unsafe { results.add(index as usize).write((*batch).run_branch(index as usize, &*prefix)); }
    }
}

macro_rules! standing_checkpoints {
    ($capture:ident, $branch:ident, $preview:literal) => {
        #[unsafe(no_mangle)]
        pub unsafe extern "ptx-kernel" fn $capture(
            batch: *const rollout::Batch, prefixes: *mut rollout::Prefix, count: u32,
        ) {
            // Each release advances serially. Separate blocks let the releases run on different SMs.
            let i = unsafe { core::arch::nvptx::_block_idx_x() } as u32;
            if i < count {
                unsafe {
                    let prefix = prefixes.add(i as usize);
                    core::ptr::addr_of_mut!((*prefix).count).write(0);
                    (*batch).capture_standing_prefix::<$preview>(i as usize, &mut *prefix);
                }
            }
        }

        #[unsafe(no_mangle)]
        pub unsafe extern "ptx-kernel" fn $branch(
            batch: *const rollout::Batch, prefixes: *const rollout::Prefix,
            results: *mut rollout::BranchOutcome, count: u32,
        ) {
            let i = body_thread();
            if i < count {
                unsafe {
                    let prefix = &*prefixes.add(i as usize % (*batch).releases.len);
                    results.add(i as usize).write((*batch).run_standing_branch::<$preview>(i as usize, prefix));
                }
            }
        }
    };
}

standing_checkpoints!(resident_capture_standing_prefixes_v2, resident_standing_branches_v2, false);
standing_checkpoints!(resident_preview_capture_standing_prefixes_v2, resident_preview_standing_branches_v2, true);
