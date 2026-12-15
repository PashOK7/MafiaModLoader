#[repr(C)]
pub struct Gate {
    centre: [f64; 2],
    forward: [f64; 2],
    bounds: [f64; 2],
}

impl Gate {
    fn crossing(&self, from: [f64; 2], to: [f64; 2]) -> Option<f64> {
        let [dx, dz] = self.forward;
        let local = |[x, z]: [f64; 2]| {
            let (x, z) = (x - self.centre[0], z - self.centre[1]);
            (x * dx + z * dz, x * dz - z * dx)
        };
        let ((entry, left), (exit, right)) = (local(from), local(to));
        if !(entry < 0.0 && exit >= 0.0) {
            return None;
        }
        let fraction = -entry / (exit - entry);
        let side = left + fraction * (right - left);
        (self.bounds[0]..=self.bounds[1]).contains(&side).then_some(fraction)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn mml_ghost_gate_crossing(gate: &Gate, ax: f32, az: f32, bx: f32, bz: f32) -> f64 {
    gate.crossing([f64::from(ax), f64::from(az)], [f64::from(bx), f64::from(bz)]).unwrap_or(-1.)
}

#[repr(C)]
#[derive(Default)]
pub struct ManualLap {
    previous: [f64; 2],
    clock_ms: f64,
    start_ms: f64,
    pub lap_ms: f64,
    pub speed_kmh: f32,
    pub grass: u32,
    pub off_asphalt: u32,
    pub grass_seen: u32,
    pub off_asphalt_seen: u32,
    pub gates_passed: u32,
    pub phase: u32, // 0 waiting, 1 timed, 2 finished
    primed: u32,
    finish_armed: u32,
}

impl ManualLap {
    fn step(&mut self, gates: &[Gate], position: [f64; 2], dt_ms: u32, speed: f32,
            grass: u32, off_asphalt: u32) {
        self.speed_kmh = speed.abs() * 3.6;
        self.grass = grass;
        self.off_asphalt = off_asphalt;
        if self.primed == 0 {
            self.previous = position;
            self.primed = 1;
            return;
        }

        if let Some(line) = gates.first() {
            let crossing = line.crossing(self.previous, position);
            let step = f64::from(dt_ms);
            if self.phase == 0 {
                if let Some(fraction) = crossing {
                    self.phase = 1;
                    self.start_ms = self.clock_ms + step * fraction;
                    self.grass_seen = 0;
                    self.off_asphalt_seen = 0;
                }
            } else if self.phase == 1 {
                // The final approach arms the physical finish even when an intermediate
                // control gate was missed. The ordered progress reports that separately.
                if gates.last().filter(|_| gates.len() > 1)
                    .and_then(|gate| gate.crossing(self.previous, position)).is_some()
                {
                    self.finish_armed = 1;
                }
                if gates.get(self.gates_passed as usize + 1)
                    .and_then(|gate| gate.crossing(self.previous, position)).is_some()
                {
                    self.gates_passed += 1;
                }
                if let Some(fraction) = crossing.filter(|_| self.finish_armed != 0) {
                    self.lap_ms = self.clock_ms + step * fraction - self.start_ms;
                    self.phase = 2;
                    self.grass_seen |= grass;
                    self.off_asphalt_seen |= off_asphalt;
                }
            }
            if self.phase == 1 {
                self.lap_ms = self.clock_ms + step - self.start_ms;
            }
        }
        if self.phase != 2 {
            self.grass_seen |= grass;
            self.off_asphalt_seen |= off_asphalt;
        }
        self.clock_ms += f64::from(dt_ms);
        self.previous = position;
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_manual_lap_step(
    state: &mut ManualLap, gates: *const Gate, gate_count: usize,
    x: f32, z: f32, dt_ms: u32, speed: f32, grass: u32, off_asphalt: u32,
) {
    let gates = if gate_count == 0 { &[] } else {
        // The game-thread caller owns a contiguous, immutable array for this call.
        unsafe { std::slice::from_raw_parts(gates, gate_count) }
    };
    state.step(gates, [f64::from(x), f64::from(z)], dt_ms, speed, grass, off_asphalt);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn times_physical_lines_and_keeps_lap_surface_and_gate_status() {
        let gate = |x, dx| Gate { centre: [x, 0.], forward: [dx, 0.], bounds: [-2., 2.] };
        let gates = [gate(0., 1.), gate(2., 1.), gate(-4., -1.)];
        let mut state = ManualLap::default();
        state.step(&gates, [-1., 0.], 0, 0., 0, 0);
        state.step(&gates, [-0.5, 0.], 16, 5., 1, 0);
        state.step(&gates, [0.5, 0.], 16, 10., 0, 2);
        assert_eq!((state.lap_ms, state.grass_seen, state.off_asphalt_seen), (8., 0, 2));
        state.step(&gates, [4., 6.], 16, 10., 0, 0);
        state.step(&gates, [-5., 0.], 16, 10., 0, 0);
        state.step(&gates, [1., 0.], 12, 10., 0, 0);
        assert_eq!((state.phase, state.lap_ms, state.gates_passed), (2, 50., 0));
        state.step(&gates, [2., 0.], 16, 20., 4, 0);
        assert_eq!((state.lap_ms, state.grass, state.grass_seen, state.speed_kmh), (50., 4, 0, 72.));
    }
}
