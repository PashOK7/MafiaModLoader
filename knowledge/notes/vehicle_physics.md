# A car's physics (C_Vehicle): the step, the wheels, rest

How a car moves, read in 1.2's code and measured in the 1.2 lab (2026-10-15, while fixing what breaks above
62.5 fps; `mods/examples/fps_unlock`). Offsets are the `C_Vehicle`'s (`C_car + 0x70`) unless said; the fields
already in `game.md` "Cars" (position, velocity, speed, steering, gear, engine, fuel) are not repeated. **code**:
read in the disassembly at the address named; **game**: seen in the running game; **probe**: measured with
`fps_unlock.stepprobe` (below). The decompile of `Move` and `DoWheelsCollision` is unreliable (Hex-Rays' stack
analysis failed in both: parameters are misnamed and uses of the step are missing): read the disassembly.

## Local driver transmission (2026-12-23)

The [gearbox service](../../docs/GEARBOX.md) encloses one native player
input call. These are disassembly witnesses from the reference games.
Use the resolved adapter or the source overlay for a running process.

| Witness | Retail 1.2 VA | Retail 1.0 VA | Hf1 RVA |
|---|---:|---:|---:|
| `C_player::AI_drive` | `5917F0` | `4C91F0` | `1A0510` |
| Native gear selection | `4CB070` | `5173A0` | `D4FC0` |
| Native pedal response | `4CB460` | `517790` | `D4C10` |
| Automatic byte in the vehicle | `+4CC` | `+548` | `+5B4` |
| Clutch command float in the vehicle | `+5E0` | `+65C` | `+6C8` |

Both retail driver routines take elapsed time and two input arrays,
with a 12-byte stack pop. Hf1 uses the same driver entry as the first
control measurement. The calls at RVAs `1A0962` and `1A0993` share a
selection target. The clutch call at `1A0880` applies the game's response
to the complement of pedal depression. The switch at `1A0B04` accesses
automatic mode. The driver consumes shift edges 45 through 48 and mode
edge 57. Suppress only the competing edges during its call.

Read back the selected gear after a shift. A damaged transmission can
report success without changing its target. The ratio transmitting torque
can lag the selected gear. In the [live test](../../tests/game/gearbox.py)
both readings moved directly from fourth to second with no third gear.
A real neutral persisted under competing native inputs. The deterministic
[driver fixture](../../ports/tests/gearbox.cpp) covers a broken gearbox
and excessive RPM separately.

## The step, from the frame to the integrator

- **code** `C_car::AI` 0x41F780 (thiscall(car, ms)) sets the controls (`SetPower`, `SetBrake`, `SetSteer`,
  `SetEngineOn`) and calls `C_Vehicle::Tick` 0x4DF9A0 (thiscall(vehicle, ms) -> its flags' low byte, ret 4; 0 ms is
  taken as 1) at 0x41FA2A on `car + 0x70`. The player's input (`C_player::5917F0`) sets the same controls every
  frame. `C_Vehicle::CalmVehicle` 0x4CE960 also calls Tick, with 83 ms, in a loop until the car is calm (or a time
  is up), when cars are put in place (mission start, scripts).
- **code** Tick runs the drivetrain (gears, engine turns, `MotorRot` 0x4E19D0) with `ms * 0.001`, then calls
  `C_Vehicle::Engine` 0x4E1CE0 (thiscall(vehicle, dt s, f1, f2), ret 0xC; 1.0 0x52E6D0) at 0x4E08FC. Engine runs
  `C_Vehicle::Move` 0x4E2090 (thiscall, 6 stack arguments: dt first, ret 0x18) in equal substeps no longer than
  `+0xC24` (0.028 s for the taxi): `n = dt / 0.028 + 1` when dt is longer, one Move of dt otherwise. So at 62.5 fps
  one Move of 16 ms a frame; at 400 fps one of 2.5 ms. At its end Engine stores dt at `+0x4C8` (1.0 `+0x544`).
- **code** `+0x4C8` is read by the controls' ramps, each call: `SetBrake` 0x4CB2D0 and `SetPower` in reverse
  (`+0x3CC += +0x4C8`, the brake's ramp, up to `+0x3D0`), `SetHandbrake` 0x4CB710 (the handbrake's). They are
  called once a frame, so they ramp by the time as long as Engine's step is the frame's.
- **code** Move, in order (the addresses of the parts read so far): the wheels' tyre factors (`+0xC8 += +0xCC * dt`
  per wheel, 0x4E2244..; time-correct), the wheels' contact (`DoWheelsCollision` 0x4E6AF0, twice, at 0x4E65D0 and
  0x4E6913: suspension and contact per wheel), the tyre forces per wheel (0x4E2FEE..0x4E3700, below), the
  angular velocity `+0x420 += torque * dt` (0x4E494A; time-correct), the displacement `v * dt` and the rotation
  `w * dt` (0x4E49A8..), the odometer `+0x5B4 += |v dt|`, the body's collision (`BodyCollision` 0x4E8AF0 at
  0x4E552F, thiscall, 7 arguments; called when the angular speed is over 0.05 rad/s or a flag says so, returns
  whether it touched), the position `+0x320` transformed around the world-space mass centre
  and advanced by displacement, plus one of two candidate contact corrections when shorter than
  0.05 m (`|c|^2 < 0.0025`, 0x4E5EF1, 0x4E5F4C, the second guarded by whether the first applied), the steering
  wheels (`UpdateSteeringWheels` 0x4DDC60 with `dt * 1000`, 0x4E630A), and the rest test (below).

  On the Bolt-Thrower asphalt runs in both builds, integrating the post-impulse planar velocity with
  `vehicle_step_s` closely reconstructs the position. Averaging velocities across the tick adds a turn-dependent
  offset even with the measured speed and course as inputs. The displacement starts at 1.2 `0x4E49A8`
  and 1.0 `0x53206B`. The body origin additionally shifts when the model rotates about the mass centre.
  Its local coordinates are at 1.2 `C_Vehicle+0x3F8` and 1.0 `+0x474`. The updated body transformation
  converts them to world coordinates at 1.2 `0x4E6201–0x4E622B` and 1.0 `0x532C01–0x532C29`.
  Bolt-Thrower reads (-0.018588, 0.448386, -0.018704) m in both builds. In a tick,
  integrate the mass centre by `v * dt` and add the difference between the old and new body-origin
  offsets. This reconstructs the one-second body's transverse position to about one millimetre p95
  from measured velocity and attitude in clean Bolt passes.

## Previous speed and body contact in the Mafia 1.2 race lab

At `0x4E08C6`, `C_Vehicle::Tick` reads speed from `+0x59C` and writes it
to `+0x5A0` at `0x4E08E3` before `Engine`. A pre-tick release can read
both fields. The previous value is needed to evaluate the launch-latch
recapture when speed is falling on the first predicted tick.

The first explicit argument to `BodyCollision` at `0x4E8AF0` points to
a collider container at `C_Vehicle+0x4AC` with begin and end pointers
at `+0x04` and `+0x08`.
The iterator advances by 116 bytes. In its sphere branch the record
supplies local centre at `+0x24`, world sweep delta at `+0x30`, world
centre at `+0x48` and radius at `+0x54`. The shape branch reads the flag
at `+0x58`. The independently exported moving collision grid boxes
describe a different representation.

At the Forest bridge, the body routine called the sphere query thunk
`0x5D5940` from `0x4E938C` with mask arguments `0x2` and `0x80000`.
That call uses the child vector of the current primary record. Each
child is 60 bytes, with local centre at `+0x04`, motion at `+0x10`,
world-space start at `+0x28` and radius at `+0x34`. The Bolt fixture
exports 22 child spheres. Their local coordinates transformed by the
recorded release pose reconstruct the native sweep starts to submillimetre
precision. The separate primary sphere call site at `0x4E90B9` retains
the 116-byte layout above.
The first hit is a front-face contact with the surface 33 wall at
`z = 1069.033447 m`. The deck below is a separate surface 2 box.
The captured sphere sweeps match the wall face at all 264 queries in
the measured window, including eight hits. Test the direction of motion
into the front face and project the contact centre onto the triangle.
For an already penetrating sphere moving into the wall, use the
initial projected point. See the [Forest witness](../../docs/JOURNAL.md#2026-12-01--live-previous-speed-and-forest-wall-sweeps).

The Forest bridge deck is a `0x80` static box. Its local bounds start at
8 and 11 float words and its matrix at word 14 of the primitive. In the
controlled test, `TestSphereB` at `0x5D5940` ignored the nearby surface 33
wall when the static exclusion mask included `0x20000000`. The box query
returned rounded edge and corner hits. A centre initially inside the box
reported no entry. When the sphere overlapped from outside and moved
inward, the engine returned a corrected centre behind its initial position.
See the [box and seam witness](../../docs/JOURNAL.md#2026-12-01--box-and-seam-clearance-with-optix-candidates).

## Steering and powertrain in the sector forecast

`SetSteer` (1.2 `4CB4D0`, 1.0 `517800`) writes the target from the current
lock and the normalized command. `UpdateSteeringWheels` (`4DDC60` / `52A670`)
interpolates the lock and two rate limits by `max(0, 1 - speed / top_speed)`.
`C_player::InputDriving` writes the direct steering flag just before `SetSteer`
(`591B8B` / `4C958B`). Primary steering input clears it and uses the rate
limits. Secondary input uses the curve with `L` at `+0x198` / `+0x218` and
copies the target to the wheel angle at the next wheel update. The normalized
target is `u * (L + (1-L) * abs(u))`. `C_player::UpdateControls` passes the
settings value to `SetSteeringLinearity` (`5942F3` / `4CBCF3`).
Turn-in uses a different rate from returning to centre or reversing.
The ordinary player control path calls the interpolation at the end
of `Update` with seconds (1.2 `4E1156`, 1.0 `52DB3B`). The other
mode updated by `Tick` also passes seconds (`4DFAC4` / `52C4D4`).
The call from `Move` (`4E631D` / `532D0F`) multiplies its step by
1000 and is outside the ordinary player steering path.
`MotorRot` (`4E19D0` / `52E3C0`) computes synchronous engine revs as
effective ratio times speed divided by the native divisor (`+0x5AC` /
`+0x628`). It uses a finite inertia (`+0x41C` / `+0x498`) and a clutch
torque limit. The release rate is `+0x5D8` / `+0x654`, the recovery rate
is `+0x5D4` / `+0x650`, and the live clutch state is `+0x5DC` / `+0x658`.
From a clutch state of one, the Falconer uses 5 and 3.33 per second,
and the Bolt 4 and 1.43 per second, respectively, in both labs. These are
full-range rates. Native ticks and the current clutch state determine the
actual delay. The `ComputeMoment` curve begins at `+0x474` / `+0x4F0`
(`4E1830` / `52E220`) and contributes both throttle torque and overrun drag.
The shift torque cap in `Tick` is gated by automatic gearing at `+0x4CC`
in 1.2 (`4E025A`) and `+0x548` in 1.0 (`52CC6A`). The manual forward
rollout keeps the crank moment for this tick. The moving path applies the
wheel impulse with the current RPM and clutch before MotorRot runs at the
end of `Move` (call at 1.2 `0x4E6AC6`, 1.0 `0x5334B8`). MotorRot consumes
the post-impulse speed. Starting at zero RPM and speed, the first impulse
raises synchronous speed above zero, so the clutch helps spin the engine
up. In the exact-command Bolt trace its first five RPM readings match
60.8609, 81.1478, 101.4348, 121.7217 and 142.0087 in both builds. `SetPower`
writes positive forward power directly (`4CB194` / `5174C4`).
In `Move` the signed wheel torque is bounded by the gear ratio, clutch
state and clutch torque capacity. The rolling speed implied by the engine
is compared with chassis speed. Above a mismatch of 2 m/s the native
forward drive takes a signed clutch limit (`4E2CE5` reads the 1.2 double
at `623758`, 1.0 reads `63B560`). The wheel path divides torque by its
radius (`S_wheel + 0x10C`) and the body integrator divides force by mass
(`+0x5F4` / `+0x670`). The stock Falconer and Bolt have two driven wheels,
with all four radii equal to the vehicle reference radius (`+0x5B0` /
`+0x62C`). `Engine` computes frontal drag from `0.65 * coefficient * area * speed²`
(`+0x538/+0x53C` / `+0x5B4/+0x5B8`). The sector rollout blends the
individual contact forces. `Move` also subtracts rolling resistance from
each wheel using the profile coefficient divided by its radius and multiplied
by suspension normal force (`4E345A–4E34B8` / `52FDDB–52FE39`). The
ordinary profile coefficient is `S_wheel + 0xE0`. A contact material can
override it. At the surveyed asphalt approach the material table agrees
with the stock wheel profile, 0.020 m for Bolt and 0.010 m for Falconer.
The rollout uses the profile coefficients and approximates the combined
normal load by the vehicle weight. Individual contact forces, material
changes and launch special cases remain approximate.

The standing-start clutch has a separate path in `Tick` (1.2
`0x4E063F–0x4E085D`, 1.0 `0x52D04F–0x52D26D`). In both Bolt probes,
`+0x5DC` stays at 0.239 under full input through the first 800 RPM,
which is half the 239 N·m crank moment divided by 500 N·m clutch
capacity. It follows half the rising crank moment until the crank latch.
In 1.2, `0x4E0652` and `0x4E0669` both read `+0x5C8`
(2500 RPM). In 1.0, `0x52D062` reads the synchronous upper bound
`+0x644` (2500 RPM), while `0x52D079` reads `+0x500`, the first
torque curve knee (2600 RPM). On the latch tick coupling jumps from
approximately 0.4 to approximately 0.8 using full crank moment divided
by clutch capacity. On following ticks coupling interpolates with
synchronous crank speed, starting at the lower bound `+0x5C4`
(1.0 `+0x640`) and using the build's crank-latch threshold as the
interpolation endpoint.
The launch bit 4 in `+0x5E8` (1.0 `+0x664`) clears as synchronous
speed reaches the upper bound, at about 8.7 m/s in first gear.
See the native force and clutch receipts in
`build/bolt-native-force-odzj54xf/`.

The Mafia 1.2 launch also has a clutch latch freeze. In the active
launch at `4E063F–4E065D`, the current-speed threshold admits the
launch branch. `4E0742–4E0753` copies the latch at `+0x5CC` into
live coupling at `+0x5DC` when bit 8 of `+0x5E8` is set and a
latch exists. With a latch and bit 8 clear, `4E0755–4E0779` compares
the speed fields `+0x5A0` and `+0x59C`; a drop sets bit 8 and
resets the latch to -1. The capture branch at `4E06E5–4E073D` can
then capture a fresh latch, which subsequent ticks hold. The
Forest overlap witness reached flag `0x2C`, 2502.037 RPM and
coupling 0.422631. The shared Rust model carries forward the entry
speed as `4E08C6–4E08E3` does, keeps coupling on the invalidation
tick and holds the recaptured latch. Legacy snapshots may omit
previous speed. A captured freeze bit still takes effect immediately.
See the [calibration](../../docs/JOURNAL.md#2026-12-01--launch-latch-calibration-and-forest-body-contact).

In 1.2, `SetClutch` (`4CB460`) writes the requested coupling at `+0x5E0`.
Primary controls pass `1 - pedal` linearly. The alternate path applies
the `+0x19C` response curve `input * (input + linearity * (1 - input))`.
A held Bolt pedal of 0.77137655 produced 0.14044605 coupling, consistent
with the measured response at linearity 0.5. `Tick` advances the limit `+0x5E4` toward
the request in both directions at `+0x5D8` per second on the primary
path. If this limit wins over the automatic launch at `4E0807`, `Tick`
caps actual coupling (`+0x5DC`), resets the crank latch (`+0x5CC`) to -1
and clears launch bits 4 and 8 (`+0x5E8`). `MotorRot` uses the actual
coupling in the crank impulse and separately manages shift release and
recovery. The captured 1.2 vehicle basis at `vehAxes` starts with
forward, then right, then up. Their horizontal projections identify
the axles and the angle of planar velocity relative to the body.

In a forward first-gear launch, `Tick` can rearm automatic coupling
after the pedal cap clears it. The Bolt's separate `+0x5C0` threshold
and `+0x5EC` idle speed both measured 13.333334 rps. Above idle,
lifting below the native throttle threshold clears automatic launch
and can set actual coupling directly to the pedal limit. In the
calibration witness this changed 0.32617 to 0.54677 on tick 80.

For the primary forward control path in 1.2, `SetBrake` (`4CB2D0`)
advances `+0x3CC` by the previous engine step `+0x4C8` on each call,
including zero input, and caps it at `+0x3C8`. The normalized ramp times
the pedal goes to `+0x5B8`. `Engine` at `4E1D7F` clears `+0x3CC` when the
applied brake is zero, so a new press starts at one tick of the ramp.
A positive pedal clears the throttle fields. Secondary input sets `+0x4AA`,
and the setter then stores the requested pedal directly in `+0x5B8`.
`Move` at `4E377C` scales this command by each wheel's `+0x118`. Above
the available longitudinal grip it replaces the accumulated force with
one opposing the contact velocity before the final directional cap.

The player selects primary or secondary independently for steering,
accelerator, brake and clutch at `591B8B` through the four flags
`+0x4A8..+0x4AB`. Primary activity latches that axis until its secondary
binding moves far enough to reclaim it. Secondary steering's native
nonlinearity is inverted at the normalized wheel-target boundary in the
race fixture. The secondary clutch's requested coupling limit is direct,
and the gearbox still simulates engagement and recovery.

On a steady manual gearbox in 1.2, releasing the pedal with closed
throttle above idle restores actual coupling before the wheel-force
step. `Tick` tests the manual bit in `+0x5E8` and skips the copy while
either of its two shift bits is set. At `4E05D0–4E05D6` it copies
`+0x5E4` to `+0x5DC` before `Engine`. In the third-gear Bolt
witness the flags stayed at `0x20` and actual coupling went from
0 to 1 on the first pedal-release tick under service braking.
This precedes the subsequent `MotorRot` update.

During a pending manual shift in the 1.2 Bolt, `MotorRot`
tests bit 2 first. At `4E1BC2–4E1BD8` it subtracts the
release rate times the tick from actual coupling without reading
the pedal limit. At or below zero it sets the effective gear and
starts recovery at `4E1BE9–4E1C12`. The recovery branch caps
against the requested pedal limit at `4E1C35–4E1C59`.
In the 3-to-2 witness, increasing pedal travel to 0.654 lowered
the requested limit to 0.233. Coupling still fell from 0.296 to
0.232 during that tick. Applying the pedal cap before the
release rate would have engaged second gear one tick early.

`SetHandbrake` (`4CB710`) ramps `+0x3B8` toward `+0x3B4` and scales it
by `+0x3B0`, storing force in `+0x434`. Release zeros both accumulator
and force. `Move` applies it only to wheels with bit 4 in `+0x120` and
bypasses the ordinary lateral slip-angle shaping above 0.001 N for those
wheels. The ordinary dry path still caps the combined tyre force.
Live Bolt calibration in Mafia 1.2 found 12,000 N front and 9,600 N rear
service scales, a one-second denominator for each ramp and 40,000 N of
uncapped handbrake force at each rear wheel. The ramp and force are separate
from the fraction of available traction. The video bar shows the native
handbrake force divided by that car's full command scale.

## Rest: when a car stops and sleeps

- **code** Move 0x4E6322..0x4E676A: when `|velocity +0x1F90| < 0.01` m/s and `|angular +0x420| < 0.015` rad/s
  (and the byte `+0x394` is set, `+0xC60` is not, and `+0x3A4` < 0.3), it zeroes the velocity, the angular velocity
  and the speed `+0x59C` and sets the flag 2 ("calm") in `+0x1A4` (1.0 `+0x224`).
- **code** Tick's end 0x4E09A0..0x4E0A60: if the car is within 0.15 m of a reference point `+8` (dist^2 < 0.0225)
  a counter `+4` adds the ms, otherwise the point moves to the car and the counter restarts. A second counter
  `+0x1A8` adds the ms while the flag 2 is set and restarts otherwise; at 1000 ms of it, or 4000 ms of `+4`, the
  flag 1 ("awake") is cleared: the car sleeps. `+0x1A4`'s bits seen: 1 awake, 2 calm, 8 off the ground,
  0x1000000 braking by itself, 0x10000000 forced on. Tick clears the flag 2 at its start.
- All of it in m/s and ms: rest itself does not depend on the step. What does is the motion the car has left
  (below).

## The wheels (S_wheel)

- **code** A wheel is 0x1D4 bytes (`new` at 0x4D0DD2, linked into a list by `+0x1D0`); the vehicle keeps an array
  of pointers at `+0xC38` and the count at `+0x4C4`. Read in `Move`, `DoWheelsCollision` and filled by the car's
  table (values of the taxi's front-left wheel, **probe**):
  - `+0x04`, `+0x08`: the wheel's frames (the second is the steered one, `UpdateSteeringWheels` writes its
    rotation `+0x9C` and flags `+0xAC`).
  - `+0x34..+0x3C`: world-space suspension force, formed in 1.2 at `0x4E2723–0x4E277B` by multiplying
    the contact normal at `+0x40` by the scalar at `+0x90`. Its world Y component `+0x38` is about 4400 N
    for the taxi on level ground. The longitudinal and lateral limits at `+0xA0` and `+0xA4` use the
    scalar at `+0x90` (x0.76 and x0.64 standing on asphalt).
  - `+0x4C..+0x54`: the contact point's velocity; `+0x58..+0x60`: the wheel's rolling direction. The velocity's
    part across that direction is the side slip, and `+0x108` the sine of the angle between the two (0x4E2FEE..
    0x4E30A1, `fsin` of the angle 0x60FC7E returns).
  - `+0x7C` through `+0x84`: world-space tyre force at the contact, copied from the solver's stack
    at 1.2 `0x4E3FEB–0x4E3FF8` and added to the body accumulator at `0x4E4106`
    (1.0 `0x530A9C`). Suspension force is added separately. In 1.2 the airborne and detached branches
    at `0x4E2FDD` and `0x4E2FE8` skip the store, so the vector can retain the previous contact's force.
    Read it with the flags from the same solve. `+0x17C` and `+0x180` feed the wheel and driveline logic.
  - `+0x88` the spring's stiffness (68000 N/m), `+0x8C` its free length (0.2 m), `+0x90` the suspension force
    (N: `(free length - compression) * stiffness`, 0x4E83A7, plus the damper: the compression's speed times
    `+0x98` (1400) or `+0x9C` (2600), one or the other by a flag and its sign, 0x4E83D4 / 0x4E86AC), `+0x94` the
    last compression (m); the compression's speed is `(last - now) / dt` (DoWheelsCollision 0x4E7D37: the only
    read of dt there).
  - `+0xB4`: the current native ground material ID as a zero-extended integer in both builds. The wheel solver
    reads the selected primitive's byte `+3` (1.2 `0x4E7762`, 1.0 `0x534153`) and stores it here
    (1.2 `0x4E79C5`, 1.0 `0x534383`). Check flag 8 at `+0x120` before using it. An airborne wheel can
    retain the previous value. After a restore, a grounded 1.0 taxi had -1 here on all four
    wheels, with type 2 and row 38 still active. The first dword of that row was material 4,
    also seen on a fresh start and on 1.2. A restored sleeping 1.2 taxi had 0 on all four
    wheels while retaining that same row 38. Both builds' `world.materials` identify 0
    as Neplatny (invalid) and 4 as Beton. `WheelGroundMaterial` resolves this state from the
    selected row for the SDK and `vehicle.trace`. It validates both native vector ranges
    and never substitutes another wheel's material or writes back into the solver.
  - `+0xB8`..`+0x104`: the tyre's table (12000, 0.157 rad = 9 degrees: the slip angle of full grip, 0.9, 11.1,
    0.7, ...). `+0xAC` selects the signed tyre type. Nonpositive types use these inline values. For positive types,
    `+0xB0` selects the collider row in the chosen type's table. The table lookup in 1.2
    `0x4E268B` and 1.0 `0x52FCAB` reads the global pointer at `0x63D9C8` and `0x656320`
    respectively, the pointer at `global + 40 * type + 0x24`, then the row array pointer at
    `table + 4`. On a change of material, `DoWheelsCollision` scans the 92-byte rows backwards,
    matching the material ID stored at the start of each row (1.2 `0x4E7774–0x4E77DC`,
    1.0 `0x53415A–0x5341B4`). Dry asphalt is material ID 1. It occupies zero-based row 41 for
    tyre types 2 and 3 and row 42 for tyre type 4. A positive type with no matching row
    gets `+0xB0 = -1` and contact flag 8 is cleared for that hit. The row's inflated
    coefficients include force cap `+0x04`, full-grip divisor `+0x08`, locked multiplier `+0x0C`,
    longitudinal coefficient `+0x18`, lateral coefficient `+0x24` and rolling distance `+0x2C`.
  - `+0x120` flags: 8 usable ground contact (cleared when the suspension force is not positive, 0x4E8401),
    4 a wheel operated by the handbrake (the input force lives at vehicle `+0x434`), 0x40 at the compression
    stop (`0x4E7D74–0x4E7D84`), 0x40000000 detached, 0x80000000 punctured (`0x423A17–0x423A26` sets
    it and calls `TyreBreakSnd`). 0x10000 flips the sign of a force (0x4E34B8), meaning not known.
  - `+0x128` a byte, `+0x12C..+0x134` zeroed at creation; `+0x18C`, `+0x190` the tyre's health (100).
- **code and native force probe** The tyre's side force (0x4E2FEE..0x4E33C2): the vector opposing the transverse
  contact velocity, with magnitude limited to 1 m/s; times the slip's sine over the full-grip angle
  (`+0xBC`, or `+0xE8` when the flag 0x80000000
  of `+0x120` is set; a surface's own value from the `[0x63D9C8]` tables when the wheel stands on a material),
  capped at 1; times the side limit `+0xA4`. On the measured Bolt dry-asphalt contact the full-grip
  divisor is 0.13962623 in both builds. The orthogonal component of the final wheel force matches this
  formula to 0.08 N p95 during the sampled drive. The combined rolling and lateral force also goes
  through a directional cap at 1.2 `0x4E3D30–0x4E3F65` and 1.0 `0x5306CF` onward.

### Contact cache and force application points

`Move` sums the suspension force using the ground lever (`S_wheel+0x28`)
and the tyre force using the hub lever (`+0x1C`), both relative to the
world mass centre (`C_Vehicle+0x398` in 1.2, `+0x414` in 1.0).
The separate torque arms are visible around 1.2 `0x4E408F–0x4E4147`
and 1.0 `0x530A25–0x530AD1`. The body-space inverse inertia at `+0x438`
in 1.2 and `+0x4B4` in 1.0 converts the moment before it is transformed
back to world axes. Bolt uses about 2300, 2500 and 1600 kg·m². Its stock
constant downwards force is `15750 N` on `1575 kg`. Native downforce acts
at two body points and adds `0.00138667 * speed² m/s²` along negative body
up. Below 3 m/s the powered path cancels a fraction `1 - speed / 3` of
the lateral support and constant force in body coordinates, with the
correction bounded by the available side grip.

For dry ground, `DoWheelsCollision` projects the rigid-body velocity at
the **hub** onto the ground plane with two float32 cross products. Applying
this sequence reproduced the cached tangent velocity bit for bit in over
95% of the 3328 wheel samples per build. The wheel angles used by the force
loop were prepared by the preceding wheel solve. They match the scalar
steer angle two trace rows back, plus the per-wheel steering split. Using
the scalar angle from one trace row back introduces a visible extra turn
at a command edge. Similarly, `Move` uses the prepared spring load. The
damper's current and previous lengths come from consecutive collision
solves. Reading the nearby post-tick compression as the damper's pre-solve
value produces about 0.52 kN p95 error on these traces.

`tools/race_contact_dynamics.py` implements the powered dry-road step
from the wheel inputs through separate force arms, gravity, aero and
body-space inverse inertia. The proof is in
`build/bolt-contact-impulse-5z7xszen/`. Predicted tyre-force error p95 is
0.0026 N with measured hubs, rolling directions, contact normals,
spring state and driveline inputs. A ray from each native wheel mount
along body down recovers its road point from the scanned mesh within
0.48 mm p95. Predicted road points are checked separately from the force
result because small changes in wheel travel feed the damper on the next tick.

### Angular acceleration and hub precision

The inertia transform has two implementations. At `0x531239–0x531326`
in 1.0, `Move` scales the columns of the inverse frame's linear block
by the inverse inertia, leaves the translation row intact, composes the
result with the forward frame, then applies the composed affine matrix
to the moment. The translations cancel in real arithmetic. In native
float32 the composition can leave an offset in the angular acceleration.
At `0x4E48C5–0x4E4949` in 1.2, `Move` transforms the moment into the
inverse frame, scales the resulting components, then transforms them
back. The two matrices in that path have zero translation in the Bolt
traces. `S_matrix::SetDir3` builds these axes by projecting and
normalizing up, then crossing the projected up with the input forward.
It sums the vector's squared components in Z, Y, X order. For a
world-space downforce point, `S_vector::operator*` adds translation to
the X contribution before adding the Y and Z contributions.

The four 832-tick tapes in `build/bolt-controlled-live-7ou9ka7n/`
capture the native moment, both matrices and the transformed
acceleration. Reconstructing the matrix basis from the native body axes,
inverting it and applying the build's transform reproduces all 9,984
acceleration components bit for bit with the recorded moment. Separately,
forming the moment from the native wheel forces and world points,
including the downforce point's addition order, leaves at most
0.0032 N·m per component in these traces. Updating the standalone
integration arithmetic still leaves centimetres over the entire drive
when its geometry and forces come from the rollout.

Supplying only the recorded hub-minus-centre lever to that angular
calculation gives a 1.88–5.00 mm finish error. All forces, linear impulse,
orientation and contact preparation still come from the rollout. For
asphalt ray hits, both `DoWheelsCollision` implementations store the
hub as `((ground - mount) + effective_radius * body_up) + mount`, with
each vector operation in float32. The grounded path is in `0x4E6AF0`
for 1.2 and `0x5334E0` for 1.0. Both builds then transform the hub with the
inverse affine world matrix and subtract its local Y from the mount's
local Y to get spring length. `build/bolt-hub-geometry-audit.py` matches
all 13,312 recorded hub vectors and spring lengths from the recorded
ground hits and body state, using the known stream's radius. Directly
projecting the mount-to-hub vector onto body up differs by about 0.010 mm
p95 on the same inputs. The diagnostic supplies future wheel draws and
measured levers only for attribution.

`Move` projects the world angular displacement into the inverse frame's
linear block using `S_vector::operator*`. In 1.0 the angular projection
clears the translation even though the inertia transform uses the full
affine frame. The pose projection returns at `0x531534` in 1.0 and
`0x4E4B52` in 1.2. `S_quat::Make` rounds the scalar for storage and
uses the still-extended cosine to compute its square for normalization.
The three quaternions compose in right, up, forward order. `Move`
rotates the up and forward vectors, derives right and up by cross
products, and normalizes the three stored vectors. It applies
`(T(-centre) * R) * T(centre)` to the body origin with the in-place
vector operator, then adds the linear displacement. The pivot is
applied at `0x531C96` and `0x4E5266` respectively. The new mass centre
is the local rotation centre transformed by the resulting world frame.
Both builds' measured-state steps match this arithmetic bit for bit in
the four full tapes in `build/bolt-controlled-live-a_zam9r5/`.

At low speed, `DoWheelsCollision` recomputes the cached plane constant
from the last world hit and its normal. Its numerator uses Z, Y, X
products and its ray denominator uses X, Z, Y products. It accepts the
rounded world hit by squared displacement from the mount, allowing a
negative ray fraction within reach. The cached hub adds X mount and
radius before the ray offset. Y and Z add the offset to the radius
before adding the mount. The full-ray hub uses the latter order for
all axes. The cache ray and hub match the recorded launch steps when
given their native body and previous wheel state. See `0x4E6C65–0x4E7047`
and `0x533640–0x533A35` and `build/bolt-native-cache-audit.py`.

With recorded forces, `build/bolt-linear-step-audit.py` reproduces the
complete velocity and torque vectors for the 3,328 powered steps in
`build/bolt-controlled-live-c5iylny5/`. `Engine` multiplies each aero
area-coefficient product by the squared speed, then by the float32
density factor 0.65. `Move` accumulates the aero forces first, then
each wheel's support and tyre force in reverse wheel order. It applies
the low-speed correction and adds gravity before the velocity update.
The two separate moment additions per wheel are explicit on every
axis in both builds also.

## Small rotations are lost (the cause of what breaks above 62.5 fps)

- **code** Move turns the body each substep by the angular velocity: its parts in the body's axes times dt, made
  quaternions by `S_quat::Make` (LS3DF `?Make@S_quat@@QAGXABUS_vector@@M@Z`, 0x1002EE00: `w = cos(a/2)`, the axis
  times `sin(a/2)`, normalized), combined, made a matrix by `S_quat::RotationMatrix` (LS3DF
  `?RotationMatrix@S_quat@@QBG?AUS_matrix@@XZ`, 0x1002EC00, stdcall(quat, out matrix) -> out, ret 8; called at
  0x4E4D5D and 0x4E5991) and applied to the axes `+0xC3C` (forward: the model frame's z row), `+0xC48` (right: its
  x row), `+0xC54` (up: its y row) (`S_vector *= S_matrix`; **game**: read against the frame's world matrix; in 1.0
  `+0xCB8`, `+0xCC4`, `+0xCD0`, and the angular velocity `+0x49C`: 1.0's fields from `+0x1A4` on are 1.2's plus
  0x7C where checked).
- **code** `RotationMatrix` builds the matrix only when `|w| < 1` and returns the identity otherwise. A small
  rotation's `w = cos(a/2)` is exactly 1.0 as a float once `(a/2)^2 / 2` is under half a float's step below 1
  (2.98e-8): any turn under about 0.00049 rad is dropped whole, though its vector part is not zero.
- **probe** `Move` composes local right, up and forward rotations, each independently rounded as float32,
  before `RotationMatrix` checks the final scalar. Testing only the norm of the step misses compound turns
  when each axis rounds to unity. In the 832-tick Bolt traces in `build/native-roughness-branch-xp8yc015/`,
  the composition reproduces all 224/219 frozen-forward-axis ticks (1.0/1.2) with the measured angular
  velocity and starting axes. The yaw increment error p95 is below `5.2e-8` rad in both builds.
- **wheel frames** `UpdateSteeringWheels` (`4DDC60` / `52A670`) writes a quaternion to the frame at wheel
  `+0x08`, explicitly normalizes it after `Make`, and marks the matrix dirty. The wheel frame still rejects
  small angles with the `fps_unlock` body rotation fix active. Normalization matters near unity: a scalar
  below 1 can return to 1 in float32. For example, about 0.000903 rad can disappear while about 0.000677 rad
  survives. The Bolt force tapes reproduce this in both builds.
- **probe** Measured: from one creeping state, in 4 ms steps the axes stayed the same to the last bit for 54 steps
  with an angular speed of 0.07..0.12 rad/s, and moved only in the steps where `|w| * dt` passed 0.00049; in 16 ms
  steps they moved until `|w|` fell under 0.03 rad/s (0.03 * 0.016 = 0.00049), then froze too.
- So the body cannot turn slower than 0.00049 rad a step: 0.03 rad/s at 62.5 fps (hardly visible), 0.2 rad/s at
  400 fps. The car's slow yaw (steering a little: a dead zone) and its rocking on the springs are not applied; its
  angular velocity grows unanswered (the springs never see the turn that would damp it), so a stopped car never
  falls under the 0.015 rad/s of rest and creeps.
- **The fix** (fps_unlock `fix_rotation`): the export hooked; a quaternion with `|w|` rounded to 1 (at most 2 float
  steps above it) and a short vector part (`|v|^2 < 1e-6`) gets its matrix by the game's own formula (`1 - 2(y^2 +
  z^2)`, `2(xy - wz)`, ..., checked against the game's function at load on a quaternion it builds); everything else
  goes to the game's function. With it, the frame's own steps give 62.5 fps's stop and steering (the numbers in
  `game.md`, "The frame rate"): no other change to the car's physics was needed for them.
- **code** Every caller of `RotationMatrix` (through the import thunk 0x60FC84 in 1.2, 0x624316 in 1.0; 26 sites in
  1.2, 35 in 1.0), 1.2's by function: `C_airplane::AI_fly` 0x40AE30, `C_airplane::GetEnginesPos`, `C_bottle::AI` /
  `PhysStep` 0x4123F0, `box_track_record_key`, `C_car_ex`'s property callback, `C_detector::CreateColls` and its
  dummy callback, `C_traffic_element::Tick` 0x452CD0 / `Activate` / `SetAnim` (pedestrians and trams), `C_PhThing::
  MoveCount` 0x45DDB0 (physical things), `C_program::Process` (three script commands), 0x4BC830 (twice, unnamed),
  `vehicle_init_strip_and_smoke_emitters`, `C_Vehicle::Move` (twice), `C_Vehicle::DoWheelsCollision` 0x4E6AF0,
  `ai_action_manager::NewPoliceCall`, `C_human::SaveGameLoad`, `C_human::PoseInterpolate` 0x578EE0 (three times),
  0x5BB570 (unnamed). **game** (`tap`, the freeride, no police): driving calls it from `Move` only (0x4E4D5D: the
  body's turn), walking adds `PoseInterpolate`'s three a frame, which convert a bone's absolute rotation to read its
  direction and turn it by `ms * 0.00314` rad (by the time): there the fix makes a near-identity rotation exact
  instead of the identity (under 0.00049 rad of difference). Those that turn by a step's angle and may have the
  car's limit, not watched: the airplane, `C_PhThing::MoveCount`, the bottle's physics, the traffic's `Tick`.

## What depends on the step (above 62.5 fps), measured

- **game** A stopped car creeps: at 400 fps the taxi circles at 0.01..0.03 m/s for 8 s after stopping, at
  62.5 fps it is zeroed 0.07..0.75 s after; the motion left is the body rocking on its springs (angular speed
  0.07..0.16 rad/s around the pitch and roll axes, turning with a period of about 4.5 s), above the 0.015 rad/s of
  rest. The engine's idle does not cause it (it creeps the same with the engine off).
- **game** Steering (2026-10-15, the taxi from the stop test's place, 3 s of throttle with 0.15 of `Steer Right`,
  the velocity read along the body's right axis `+0xC48`): the yaw rate over the third second was 0.161 rad/s at
  62.5 fps and 0.019..0.055 at 350 fps unfixed, the sideways velocity -0.002 and +0.15 m/s: the slow yaw was lost.
  (A first measurement read -1.86 against -0.49 m/s "sideways": by its size the world's x velocity, which is the
  heading as much as the slip.) Fixed (above): 0.161..0.167 rad/s, -0.02..-0.01 m/s.
- **probe** From one state, one 16 ms Tick against four of 4 ms: the body's velocity and angular velocity change
  the same (to the integration's error) both driving and creeping, with the rotation fix too (driving and steering
  at 6.7 m/s: the angular velocity -0.0225 / -0.0241, the speed +0.0429 / +0.0422 m/s); the wheels' spin fields
  (`+0x7C`, `+0x84`, `+0x17C`) and the vehicle's `+0x548`, `+0x54C`, `+0xE5C`, `+0xE60` change differently (up to
  4 times as much in the four short steps). Whether they are integrated once a call or only oscillate fast (a
  phase difference from one state) is not known; the car's speed, stop and turn measured the same over seconds.
  Next to read: Move 0x4E3C00..0x4E3FA0, and their means over a drive (`fps_unlock.path` with `dump_wheel`).

## In the SDK (2026-10-15)

- `game_build.h`, both builds, each checked in their code by `tools/check_builds.py`: `vehicleTick`, `vehicleEngine`,
  `vehicleMove`, `vehicleWheelsColl` (to hook or call), `vehicleFlags`, `vehicleStepTime`, `vehSubstepMax`,
  `vehAxes`, `vehTurn` (the angular velocity), `vehWheels`, `vehWheelCount`, `carSize`; LS3DF's `quatMake`,
  `quatRotationMatrix`, `matrixSetRot3` (each its export, and the two |w| tests).
- `game.h`: `Car::Vehicle`, `AngularVelocity`, `Forward` / `Right` / `Up`, `Flags`, `Awake`, `Calm`, `StepTime`,
  `SubstepMax`, `WheelCount`, `Wheel(i)`; the wheel's `kWheel*` fields (the suspension's checked in both builds' code;
  the frames and the load seen in both games); `mathx.h` `QuatMatrix`, RotationMatrix's formula without its loss.
- The core's `car` command lists the body (`body`: awake, calm, angular velocity, axes, step) and each wheel
  (frame, on the ground, load, force, compression, spring): seen the same in the 1.2 and 1.0 labs on the
  freeride's taxi.
- **code** `S_matrix::SetRot3` (LS3DF 1.2 0x1002E070, about 90 callers, LS3DF's own frames among them) and `SetRot`
  (it calls SetRot3) have the same loss: the identity when `|w| >= 0.99999999`, for a float `w == 1`. Their callers
  were not read: where one builds a matrix from an absolute rotation, a rotation within 0.00049 rad of none is made
  none at every frame rate; where one turns by a step's angle, it has the car's limit. Not fixed.

## Tools for this (fps_unlock)

- `fps_unlock.path {"start": true, "vehicle_offset": n, "dump_wheel": i, "dump_bytes": n}`: the player's car
  every frame (position, speed, velocity, 3 floats of the vehicle at an offset); a wheel's (or the vehicle's)
  memory every frame, read back as each float's mean over a window (`{"dump_from": s, "dump_to": s}`, `"dump_keep":
  true` keeps it as the reference, a later read lists what differs by more than 10 %).
- `fps_unlock.stepprobe {"ms": 16, "n": 1, "ms2": 4, "n2": 4, "show": [offsets]}`, then `fps_unlock.stepprobe`:
  at the player's car's next Tick, its state is copied (the vehicle 0x21AC bytes, each wheel 0x1D4, the body's and
  wheels' frames), Tick runs n x ms, the state goes back, n2 x ms2, back again; the floats whose changes differ are
  listed. Checked: 16 x 1 against 16 x 1 differ nowhere (the copy is whole). Sounds, skid marks and dents made
  inside are not undone.

## GetRVelMassJ's matrices are not the same in both builds (read 2026-10-17)

`C_Vehicle::GetRVelMassJ` (1.2 `0x4CC4B0`, 1.0 `0x518500`; check_builds.py's witness for game_build.h's
`vehInertiaA`, `vehInertiaB`) reads two 4x4 matrices: 1.2 the pair at `+0xD68`, `+0xDA8` (after the body's matrix
`+0xCE8` and its inverse `+0xD28`; it multiplies through `0x60FC54`), 1.0 the pair at `+0xD64`, `+0xDA4`, which are
1.0's body matrix and its inverse (game_build.h `vehMatrix`; 1.0 keeps the step before's pair at the C_Vehicle's
start, `vehMatrixPrev` `+0x68`; it copies 16 dwords with `rep movsd`). So the two offsets of each name are what each
build's function reads, not one field: what 1.2's pair holds was not read. Found while carrying st0rm94's fields
(tools/kb_structs.py leaves both out of knowledge/structs).

## Native usability and external wheel support (2026-11-11)

`C_car::IsCarUsable` is 1.2 `0x429850`, 1.0 `0x470D30`. Both take a byte-sized check mask
in one stack slot, thiscall, ret 4, and return a bool in AL. The false return at entry +0x15C
uses `xor al, al`, leaving upper EAX bytes unspecified. Reading the return as a full int can
report success for a false result. Both entry and return witnesses are checked by check_builds.py.

Mask bit 1 checks damage and detached wheels. Bit 2, when the native scalar speed is below 1,
requires at least three wheels with `S_wheel+0x120` bit 8. Bit 4 requires supported, attached wheels
in both native index-parity groups, left and right on the starter car. ISCARUSABLE passes 255.

Jolt's car/body response changes the car's motion after native physics. Its contacts were absent
from that gameplay predicate. The optional owner-scoped `vehicle_support_hook` supplies a measured
native wheel-index mask while the original predicate runs. The temporary additions to bit 8 are
restored before returning. The native suspension state and Jolt contact forces retain their
respective ownership. Providers must clear support when it ends or their world is reset.

## Driving replay and transmission mode

`C_player::InputDriving` in 1.2 (0x5917F0) and 1.0 (0x4C91F0) handles the
pressed action in slot 57 for Manual/Auto Gearing. It flips the player's
manual-mode byte at +0xADB and writes its inverse to the occupied car's
automatic-gearing byte at actor +0x53C in 1.2 or +0x5B8 in 1.0. Gear
Up/Down use pressed slots 45–46 and 47–48. The replay fixture checks those
mode bytes after using the native toggle and compares requested and observed
gear changes on native ticks.

`C_Vehicle::SetGear` (1.2 `4CB070`, 1.0 `5173A0`) rejects a forward
gear request when live engine revolutions per second multiplied by
`target_ratio / effective_ratio` exceeds the engine redline. Equality
passes. The 1.2 comparison is at `4CB0CF–4CB0F6`: effective gear
`+0x55C`, ratios `+0x570`, live RPS `+0x548`, and redline `+0x1F9C`.
The 1.0 fields are `+0x5D8`, `+0x5EC`, `+0x5C4`, and `+0x1F18`.
The setter writes the selected gear. MotorRot handles the clutch and
engagement using the effective gear until that transition completes.

Loading the same vehicle save is insufficient evidence of replay
equivalence. In the manual taxi cases, the first discrepancy was the wheel
compression field at wheel +0x94 while pose, angular and linear velocity,
steering, gear, RPM and wheel loads were still equal. The native wheel
solver writes this field from the computed wheel position and uses its
previous value for damping.

`DoWheelsCollision` can reuse each wheel's cached support plane from
`+0x28` (point) and `+0x40` (normal). In 1.2 the speed, wheel tangent
velocity squared and accumulated hub displacement squared checks are
`0x4E6B60`, `0x4E6BAC` and `0x4E6BDA`. In 1.0 they are
`0x533550`, `0x53359C` and `0x5335CA`. The thresholds are
1.5626 m/s, (1.25 m/s)^2 and (0.05 m)^2 in both builds. The cache
translates its hub movement accumulator at wheel `+0x70` by the
latest hub displacement. The full ray clears the accumulator. Direct
triangle raycasts at the recorded pose can disagree with the cached
support heights near release by more than 3 mm.

Both builds deliberately simulate road roughness. `C_Vehicle::Update`
(1.2 0x4E0A70, 1.0 0x52D480) uses three draws from the executable's
shared pseudo-random stream to choose the next flat distance, bump length
and signed bump offset. The ranges come from the selected surface or the
wheel's own settings. The five consecutive floats on `S_wheel` starting
at +0x1B8 are the flat distance, bump length, active offset, pending offset
and accumulated travel. `Engine` adds the vehicle's step distance to the
last field. `DoWheelsCollision` uses the active offset in the suspension
ray and wheel position. The distance is added after Move has prepared
the wheel contacts. Update then selects the pending offset if travel
reaches the flat distance, with the next wheel solve using that offset.
When travel exceeds the flat distance plus bump length, Update
evaluates the old offset at the wrapped distance and resets travel to
zero while drawing the next cycle. Neither vehicle save routine
includes the five roughness floats or the executable's shared random
state. Bolt's restored wheel phase has zero lengths until the first
powered tick. The stock material 1 entry in both builds has a flat
range of 5–8 m, a bump range of 0.3–8 m and a maximum offset of
0.012 m, with a minimum absolute offset of 0.006 m after clamping.

On the countryside bridge the powered Falconer contacts native
material 2 across the deck. At the first transition in the
`build/falconer-stable-traces-129.json` witness, a front wheel's
next flat distance was about 0.424 m and the pending offset was
0.0171 m. Both are outside the material 1 ranges. The
`build/falconer-material-step-audit-130.json` audit measures the
single-material rollout discrepancy around the material transition.

The generator in both builds advances a 32-bit state by
`state * 0x343FD + 0x269EC3` and returns bits 16–30. Its entry is 0x610791
in 1.2 and 0x6253A1 in 1.0. A known state and draw order determine the next
sample. Other native callers share the stream, so a fresh draw in a future
physics step cannot be treated as known from the wheel snapshot alone.
The traced controlled replay confirms that even matching the initial
generator state and roughness can leave a different draw order. In both
builds an additional call from the game's general `rnd(int)` helper
consumed the draw the other run used in `C_Vehicle::Update`.
The one-tick read-only probe in `tests/game/road_roughness.py` measures what
can be inferred from the current sample and the observed vehicle speed.
The earlier memory comparisons in `build/wheel-replay-probe-begktbh0/`
also show other unsaved vehicle and wheel fields already differing before
the first tick after an in-place restore.

The controlled Bolt branch probe uses the six instruction sites just
after `rand()` inside `C_Vehicle::Update`: 1.2 `0x4E0E68`, `0x4E0E9D`,
`0x4E0ED2`, `0x4E1003`, `0x4E1059`, `0x4E1098`; 1.0 `0x52D84F`,
`0x52D884`, `0x52D8B9`, `0x52D9E6`, `0x52DA3C`, `0x52DA7B`.
`ESI` identifies the wheel and `EAX` carries the draw. The lab probe
substitutes the return for just the four selected wheels while the real
generator still advances. In addition to matching the wheels' initial
roughness, synchronizing the global state at `0x63A200` / `0x651BE0` just
before release eliminated the early compression discrepancy in the
repeat. The matching control and changed-stream branch receipts are in
`build/native-roughness-branch-ynaq7we8/`. These lab measurements expose
the sensitivity to unknown draws under a fixed command sequence.

### Float32 contact-step arithmetic

The velocity length and normalized direction use `(X² + Y²) + Z²`
(`0x4E654B` and `0x4E688E` in 1.2, `0x533280` in 1.0).
The roughness phase uses the length of the componentwise rounded
`velocity * dt` in the order `(Z² + Y²) + X²`. The squared length
snaps to zero below `1e-8` and snaps to one within `1e-8` of one.
For suspension support, multiply each normal component by the spring
load and then multiply by the rounded reciprocal of `(Z + Y) + X`
for the stored support weights. Both tyre grip caps round the
load-times-grip product before applying the force limit.

The outside front wheel uses the steering split before making the game
quaternion. Right steering uses a negative angle around the local
positive Y axis. The front lateral axis is body up crossed with wheel
forward. The rear uses the raw body right axis. The rolling direction
is normalized in Z/Y/X order in 1.0 and X/Y/Z order in 1.2.
The trace's contact axes use the steering scalar recorded two samples
earlier. Native wheel-frame updates have a separate small rotation
threshold from the body rotation fix.

The primary input target uses the lock stored before the impulse.
`UpdateSteeringWheels` recalculates both the lock and the rate
interpolation fraction from speed after the impulse. Its interpolation,
comparison and angle update use float32 arithmetic in both builds.
For the direct setting, the native curve forms
`(1 - abs(command)) * linearity + abs(command)` before multiplying
by the signed command and the lock. This operation order is visible
at `0x4CB515–0x4CB560` and `0x517845–0x517890`.

The tyre's transverse direction starts as
`rolling * dot(contact_velocity, rolling) - contact_velocity` with
the dot summed Z/Y/X. The side length adds Y/Z/X. The stored slip
sine matches the float32 square root of the rounded product
`(1 - cosine) * (1 + cosine)`, where `cosine` is the output of the
normalized dot inside `S_vector::AngleTo`. The rolling resistance
vector and drive vector are added to the side force in separate steps.
The final vector's directional cap starts at `0x4E3D30` in 1.2 and
`0x5306CF` in 1.0.

The separate pre-combination drive cap in 1.2 compares the selected
gear with vehicle field `+0x224` at `0x4E3AB9`. A stock Bolt-Thrower
read 20 in this field and has three forward gears, so its drive force
reaches the final directional cap without this preliminary clipping.
When the preliminary cap is active, the comparison at
`0x4E3AF8–0x4E3B06` retains the original force if its square root is
unordered. The calibrated scene now records the native gear field.

Hard service braking sets wheel flag `0x20` when the applied force
exceeds the available longitudinal grip. On the next step `Move`
uses the material's reduced long and side coefficients before forming
the final force cap. The Bolt dry asphalt table at material 1, tyre
type 3 and row 41, measured a multiplier of 0.800000012. Over four held
full-pressure ticks, the predicted longitudinal acceleration error
dropped from 2.211 to 0.000113 m/s² p95 when this state was restored.

In the stock forward moving path, the synchronizing threshold passed
to `MotorRot` starts at zero in `Move` and accumulates
`longitudinal_limit * nominal_radius` for each driven wheel. The sum
is stored at `+0x554` in 1.2 and `+0x5D0` in 1.0. `MotorRot` divides
the threshold by the effective gear ratio and caps it by the clutch's
torque capacity. The angular integration divides by inertia times
the native float32 value of 2π. The overshoot limit is 0.1 rev/s when
the corresponding clutch branch allows it.

During the initial launch ramp the clutch's half-torque branch uses
the shaft moment divided by twice the ratio-scaled clutch capacity.
Round both operands before the division. After the rev threshold
the latch stores the full quotient, clamped to one. For the speed
blend, compute the synchronous revs as `(speed / divisor) * ratio`.
Assemble the blend fraction as `1 - (end - sync) / (end - start)`
before multiplying by `1 - latched_clutch` and adding the latch.
The full-moment threshold and blend end use the first torque-curve
knee in 1.0 and the clutch's launch end setting in 1.2. The
vehicle's separate launch-exit gate still uses the launch end
setting in both builds.

`g_collision::_TestLineV` returns the plane normal after normalizing
with `(X² + Y²) + Z²`. See `0x5C6E95–0x5C6EAD` in 1.2 and
`0x581FC5–0x581FDD` in 1.0. The hit point uses the original stored
plane and is computed before this normalization. On the lab route
one front wheel reaches a plane that appears to have unit length
when summed in Z/Y/X order. In the game it receives the rounded
reciprocal length and changes both the contact tangent and the next
body impulse.

In 1.2, `DoWheelsCollision` at `0x4E6AF0` uses wheel flag `0x40`
for the compression stop. For a newly bottomed wheel with closing
normal velocity, it solves a normal impulse at the ground contact
using inverse mass and body-space inverse inertia. The accumulated
impulses change linear and angular velocity after wheel preparation.
While the stop remains engaged, the spring retains its static load
and the compression damper is disabled. A negative stored spring
load clears the wheel's loaded flag and contributes no tyre or
suspension force. The dry Bolt rollout uses these rules when the
starting state carries the measured wheel-stop flags.

### Grip on the tick after a spin or skid

In both builds, Move sets wheel flag `0x80` on a loaded driven wheel
when the magnitude of shaft speed minus vehicle speed exceeds 2 m/s
and the drive force exceeds the wheel's longitudinal limit. The next
Move calculates shaft speed as `(rps / ratio) * divisor`. For a loaded
wheel with the previous flag, it clamps the target `(shaft - speed) /
wheel[0xC4]` to 0–1. The ramp at `+0xC8` rises by `dt * wheel[0xCC]`
up to that target and drops immediately to a lower target. The inflated
material row subtracts `ramp * row[0x1C]` and `ramp * row[0x28]` from
its longitudinal and lateral grip factors. Without the flag this step
uses the base coefficients and leaves the stored ramp alone.

The separate flag `0x100` also reduces both limits on the next step.
Move sets it on the ordinary lateral tyre path when transverse
contact speed is above 1 m/s, slip sine exceeds 0.6 and squared contact
speed exceeds 225 (m/s)². In 1.2 the comparisons and flag write are at
`0x4E316F–0x4E31BA`. The 1.0 Move at `0x52EA80` uses the same
constants from `0x63B33C` and `0x63C274`. The reduced grip multiplies
the stored load-based limit, as it does for flag `0x20`.

### Substep sampling in both retail builds

`C_Vehicle::Move` at 1.2 `0x4E2090` and 1.0 `0x52EA80` consumes the prepared
geometry before calling DoWheelsCollision again. The observer retains entry
flags, geometry, material and suspension load. After a successful return it
checks the car and wheel identities and takes force, limits and result bits
`0x1B0` from that solve. Unsupported wheels skip the tyre stores. Zero those
outputs even when the subsequent collision query has found support again.

The handbrake also bypasses the slip store on a supported wheel. Vehicle
offsets `0x434` and `0x4B0` are compared against float 0.001 at `0x6233B0`
and `0x63B348`. At or above that threshold, wheel bit 4 takes the branch
from `0x4E3092` to `0x4E3398` or from `0x52FA01` to `0x52FD10`.
The skipped sine stores are `0x4E30A1` and `0x52FA10`. The ordinary brake
input is at vehicle offset `0x5B8` or `0x634`. See `tools/check_builds.py`
and the live handbrake and two-landing test in `tests/game/test_vehicle_telemetry.py`.
