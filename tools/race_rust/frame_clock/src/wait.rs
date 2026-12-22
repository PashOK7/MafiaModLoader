//! Exact intervals for native WAIT and SOUNDFADE. Their bytecode arguments,
//! comparison and serialized command age remain whole milliseconds.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Wait {
    program: u64,
    code: u64,
    frame: u64,
    pc: u32,
    expected: u32,
    fraction: u32,
    age: f32,
}

const MS: u32 = 1_000_000;

#[unsafe(no_mangle)]
pub extern "C" fn mml_wait_step(
    state: &mut Wait,
    program: u64,
    code: u64,
    frame: u64,
    pc: u32,
    age: u32,
    budget: u32,
) -> u32 {
    // An event return, seek, new program or externally changed command
    // age starts from the game's value. A completed command clears frame.
    let same = state.program == program
        && state.code == code
        && state.frame != 0
        && state.frame.wrapping_add(1) == frame
        && state.pc == pc
        && state.expected == age;
    let ns = u64::from(budget) + if same { u64::from(state.fraction) } else { 0 };
    let whole = (ns / u64::from(MS)) as u32;
    let fraction = (ns % u64::from(MS)) as u32;
    let expected = age.wrapping_add(whole);
    *state = Wait {
        program,
        code,
        frame,
        pc,
        expected,
        fraction,
        age: (f64::from(expected) + f64::from(fraction) * 1.0e-6) as f32,
    };
    whole
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wait_has_its_own_phase() {
        let mut state = Wait::default();
        let mut age = 0;
        for i in 1..=340 {
            age += mml_wait_step(&mut state, 10, 4, i, 9, age, 500_000);
            assert_eq!(age, (i / 2) as u32);
            assert_eq!(state.age, i as f32 * 0.5);
            assert_eq!(age >= 170, i == 340);
        }
    }

    #[test]
    fn partial_intervals_stay_with_the_waiting_instruction() {
        for k in 0..6 {
            let mut s = Wait::default();
            assert_eq!(mml_wait_step(&mut s, 2, 4, 6, 8, 10, 875_000), 0);
            let mut args = [2, 4, 7, 8, 10];
            if k < 5 {
                args[k] += 1;
            } else {
                s.frame = 0;
            }
            let [program, code, frame, pc, age] = args;
            assert_eq!(
                mml_wait_step(&mut s, program, code, frame, pc as u32, age as u32, 125_000),
                0
            );
            assert_eq!(s.fraction, 125_000);
        }
    }

    #[test]
    fn variable_frames_finish_at_first_crossing() {
        let mut s = Wait::default();
        let mut age = 0;
        let mut elapsed = 0u64;
        for (i, &ns) in [125000, 50123000, 175111, 950311, 275000]
            .iter()
            .cycle()
            .take(1000)
            .enumerate()
        {
            elapsed += u64::from(ns);
            age += mml_wait_step(&mut s, 10, 20, i as u64 + 1, 2, age, ns);
            assert_eq!(u64::from(age) * 1_000_000 + u64::from(s.fraction), elapsed);
        }
    }
}
