//! Continuous-time versions of conditional rolls from the game's AI.
//! Only branches that can reroll every update use this path. Choices of
//! what to do on entry to a state still use the game's ordinary generator.
unsafe extern "C" {
    fn log(x: f64) -> f64;
    fn exp(x: f64) -> f64;
}

const OUTCOMES: u32 = 1 << 15; // Hf1's CRT rand()
const HZ: f64 = 62.5; // calibration of the original probability, never a tick rate

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Count {
    draws: u64,
    hits: u64,
    time_ms: f64,
    expected: f64,
}

// A test uses either rnd(n) == value, or rnd(n) < value. Preserve the
// native remainder bias, which matters for 10000 and 16000, and even for
// n > RAND_MAX. Partition the 32768 possible draws into wins then losses.
// The order within each partition is the order of the raw CRT values.
// This permutation preserves each original decision at its reference
// interval and changes only the boundary as the duration varies.
fn partition(n: u32, value: u32, equal: bool, raw: u32) -> (u32, u32) {
    let count = |end: u32| {
        if equal {
            if value >= n { 0 } else { end / n + u32::from(end % n > value) }
        } else {
            end / n * value.min(n) + value.min(end % n)
        }
    };
    let wins = count(OUTCOMES);
    let before = count(raw);
    let win = if equal { raw % n == value } else { raw % n < value };
    (wins, if win { before } else { wins + raw - before })
}

fn threshold(wins: u32, ms: f64) -> f64 {
    let size = OUTCOMES as f64;
    if wins == 0 || ms <= 0. { return 0.; }
    if wins == OUTCOMES || ms == 16. { return wins as f64; }
    // Survival of a Poisson clock. Subdividing any eligible time span
    // leaves exactly the same probability of no event over that span.
    let rate = unsafe { log(1. - wins as f64 / size) } * (HZ / 1000.);
    (1. - unsafe { exp(ms * rate) }) * size
}

fn decide(n: u32, value: u32, equal: bool, ms: f64, mut next: impl FnMut() -> u32,
          count: Option<&mut Count>) -> u32 {
    if n == 0 { return 0; }
    let raw = next();
    let (wins, rank) = partition(n, value, equal, raw);
    let target = threshold(wins, ms);
    let boundary = target - rank as f64;
    // Refine only the one ambiguous bin. A 15-bit roll on its own
    // would drop rare decisions altogether at sub-millisecond intervals.
    let hit = boundary >= 1. || (boundary > 0. &&
        (next() as f64 + 0.5) < boundary * OUTCOMES as f64);
    if let Some(c) = count {
        c.draws += 1;
        c.hits += u64::from(hit);
        c.time_ms += ms;
        c.expected += target / OUTCOMES as f64;
    }
    let original = raw % n;
    if (if equal { original == value } else { original < value }) == hit { return original; }
    // The audited callers only inspect the comparison. A changed
    // decision still returns a member of the native sample space.
    match (equal,hit) {
        (true,true) | (false,false) => value,
        (true,false) => u32::from(value == 0),
        (false,true) => 0,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn mml_ai_trial(n: i32, value: u32, equal: u32, ms: f64,
                                     random: extern "C" fn(i32) -> u32, report: *mut Count) -> u32 {
    decide(n.max(0) as u32, value, equal != 0, ms, || random(OUTCOMES as i32),
           unsafe { report.as_mut() })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn exact_original_decisions_and_complete_permutation() {
        for (n,v,eq) in [(16,6,true),(300,111,true),(100,0,true),(16000,100,true),
                (16000,15900,true),(16000,16000,true),(10000,500,false),(800,799,false),
                (800,0,false),(90000,34000,false),(1,0,true),(2,2,false)] {
            let mut seen = [false; OUTCOMES as usize];
            let mut original = 0;
            for x in 0..OUTCOMES {
                let (wins,rank) = partition(n,v,eq,x);
                assert!(!seen[rank as usize]);
                seen[rank as usize] = true;
                let wanted = if eq { x % n == v } else { x % n < v };
                original += u32::from(wanted);
                assert_eq!(rank < wins,wanted);
                assert_eq!(decide(n,v,eq,16.,||x,None),x % n);
            }
            assert_eq!(partition(n,v,eq,0).0,original);
        }
    }

    #[test]
    fn survival_is_independent_of_subdivision() {
        for n in [1,2,109,328,2048,32000] {
            let survive = |ms| 1. - threshold(n,ms)/OUTCOMES as f64;
            let single = survive(48.);
            assert!((single - survive(16.).powi(3)).abs() < 1e-13);
            assert!((single - survive(0.5).powi(96)).abs() < 1e-13);
            let mixed: f64 = [0.125,7.375,3.8,36.7].into_iter().map(survive).product();
            assert!((single - mixed).abs() < 1e-13);
        }
    }

    #[test]
    fn sub_bin_roll_is_still_possible() {
        let q = threshold(2,0.5);
        assert!(q > 0. && q < 1.);
        let mut draws = [1234,0,1234,32767].into_iter();
        let mut c = Count::default();
        for hit in [true,false] {
            let result = decide(16000,1234,true,0.5,||draws.next().unwrap(),Some(&mut c));
            assert_eq!(result == 1234,hit);
        }
        assert_eq!((c.draws,c.hits,c.time_ms),(2,1,1.));
        assert_eq!(decide(0,0,false,2.,||unreachable!(),None),0);
    }
}
