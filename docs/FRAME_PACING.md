# Frame pacing and the game clock

## Scope and evidence

This work targets the pinned Toiko 1.0 Hf1 x64 lab only. The retail 1.0 and
1.2 fps_unlock implementations have their own timing patches. See
[the original observations](../knowledge/notes/game.md) and
[vehicle physics](../knowledge/notes/vehicle_physics.md).

The local Mafia-RE revision 14886ebaaf749c2330ed6742c48dbcf425942357 describes
retail 1.2. Its comparison scores describe that executable and include partial
matches. The x64 build has additional code. Verify the x64 addresses, actual
calling conventions, layout and behavior before relying on any finding here.
Keep game sources, binaries and extracts outside version control.

## Investigation

* Inventory the runtime source trees, including inline code. Group candidates
  by owning clock and inspect draw-time side effects separately.
* Remove the floor in the owned native loops and retain the original
  long-frame bounds. Keep accelerated load startup separate.
* Expose frame pacing and observations as optional host services. The mod
  owns the user's settings. Use a single owner and release on disable, unload
  and fault. Keep the retail ABI prefix intact.
* Compare native and higher rates on the same scenes. Report simulation
  steps, wall time, rendered poses, presented frames and residuals separately.
  Exercise menu, mission, pause and loading transitions. Do not equate repeated
  Presents with motion or source candidates with confirmed defects.

## Reproducible inventory

Run `python -B tools/audit_hf1_timing.py` from the repository. The default tree
is re/ext/mafia-re. Use --json for line locations, --kind clock for clock reads
or --draw-review for renderer candidates. The tool strips comments and
literals, keeps unmarked inline code, and associates a nearby comparison
marker when available. It cannot resolve virtual dispatch or distinguish a
local counter from persistent game state. Treat the results as review leads.

At the revision above, the survey reads all 414 runtime C/C++ source and
header files under game, ls3df, ijoy, rw_data and common. It excludes setup,
third-party code and platform-specific additions absent from the reconstruction.
Comparison rows excluding vtables give 4,257 full, 309 partial and seven missing
functions for Game.exe, 1,361 full for LS3DF, 97 for IJoy and 62 for rw_data.
The inventory flags 162 clock lines, 289 frame-counter candidates, 74 visibility
lines, 183 driver/time references, 440 random-call candidates, 403 constant
increments and 1,126 possible damping expressions. Use --kind short_interval
for 153 tests against zero or one and --kind whole_time for 40 rounding
candidates. Categories overlap. A zero argument can also be a deliberate
pose evaluation, a paused animation or an explicitly zero duration.

### Loop boundaries verified in Hf1

| Loop | GetTimer call | Native ms | Render | Present | SDK loop |
|---|---|---|---|---|---|
| Single player | 1cb179 | 16 to 83 | 1cb62d | 1cb6b6 | GAME |
| Race and replay | 14f9af | 1 to 83 | 14ff14 | 14ff44 | GAME |
| Menu and pause | 1f98c2 | 16 to 249 | 1f9bfd | 1f9c0d | MENU |
| Credits | 21728a | 1 to 200 | Direct 2D | 217328 | MENU |

These are Game.exe RVAs, not retail addresses. The executable contains four
reviewed calls through IGraph slot 0x200. The game loop samples its input before
GetTimer, the menu and race sample after it. The owned loop uses a monotonic
nanosecond interval. There is one original input, update, render and submission
sequence. No additional renders are scheduled. Use a fractional carry when
crossing an integer timer ABI. A 500 us interval gives two distinct 0.0005 s
SDK updates per millisecond and one millisecond total for integer countdowns.
A positive initial interval is required by the original intro. The diagnostic
environment pair MML_HF1_STATE and MML_HF1_STEP_US supplies steady gameplay
intervals for reproducible tests without changing the display rate.

### Native review checklist

| Review area | Reference path or symbol | Treatment |
|---|---|---|
| Player movement and collision | C_human movement, contacts, stairs, curbs, walls | Check short sweeps, contact tolerances and gravity |
| Vehicles | C_Vehicle solve, steering, wheel and brake integration, rest tests | Check the minimum step, quaternion rounding, steering, acceleration, braking and sleep |
| Pedestrians, traffic, pursuit, weapons and effects | C_entity::Process, C_person_traffic, C_sledovacka, C_trf_c, C_human hit | Review trials, hit gates and cooldowns separately from visibility |
| Missions and animation | C_mission::Tick, C_game::Tick, C_program::Process, C_records, cutscene time scale | Review counters, startup skips, actor sleep and zero whole milliseconds |
| Menu, input and HUD | GM_Menu::TickCamera, G_IndicatorsClass::Tick, DirectInput, IJoy | Review spring, integration, relative input, hotkeys and held actions |
| Listener and sound regions | I3D_driver::Render | Preserve listener and sound-area updates |
| Weather, particles and animated materials | I3D_scene::m_UpdateWeatherSystem, I3D_emitor::Tick, I3D_anim_material | Review snow drift and hidden drop respawns. Emission and material delays already use game time |
| Camera and meshes | I3D_frame::UpdateChildren, I3D_camera, I3D_singlemesh | Measure native poses and camera change on real updates |
| Renderer and media | IGraph::Present, IShow, texture thread, clocks in ISound and BaseClasses | Device presentation and cache serials advance per draw. Video playback, voice cursors, device loss and loading timeouts retain their own clocks |

The renderer's latest visibility result is visible to game code. C_game::Tick
samples the scene render number and compares it for equality with actor stamps.
Preserve the renderer's stamp updates. Rewinding only the scene counter breaks
those comparisons.

### Rendering review

The draw review returns 38 candidates. The game scene callback draws lines,
clears the transient line queue, draws indicators, the active window and the
console. A line submitted once for debugging can therefore disappear on
another pass. The grid's step of two selects alternate rows. Radar, wingman
rows, text and face group counters are iteration or vertex output positions.
Lens flare visibility follows its own elapsed milliseconds. Animated material
random selection requires a new driver time and a delay. The driver advances
that time on Tick. Weather warrants separate review. The
background video and texture thread counters are outside the scene pump.
This is a manual review of candidates, not an exhaustive control flow proof.

### First live motion controls, 2026-12-22

The timer alone, engine AF369C3A8DC7, reproduced a blocked curb at 144
and 210 FPS on save 290. The stairs stopped at 2.00 m instead of reaching
2.22 m. With 500 us supplied to the clock, only 2,289 of 4,605 walking
poses changed. The taxi used a 1 ms body step on both halves of each
millisecond and reached 9.93 m/s in two seconds.

The first motion build's signature lengths failed the host's runtime
minimum and the adapter declined pacing. Require the same lengths offline.
With engine 9C1496ADE3AE, the 144 FPS run climbed both obstacles and held
the wall at z = -158.9122. At 500 us the curb pass had 4,548 changes
in 4,607 frames. The 500 us taxi had 13,186 real updates, 6,593 zero
integer deltas and 13,186 matching drawn positions. Peak speed was
5.095 m/s and final velocity was zero. One challenge with comparing a
diagnostic interval and wall time is that residual velocity at the start
of a test may differ. Use elapsed simulation time to separate trials.

### Motion sites

All numbers below are RVAs in the pinned Hf1 files. The profile supplies
signatures. The offline checks also follow instructions, constants and
operands. Activation requires every member of the group.

* Game 18d608, e9862 and eaf36 consume seconds. The latter two have a
  separate minimum whole millisecond. Restore the integer input for their
  timers, then supply the real float interval for integration.
* LS3DF 30ba0 can discard a real turn when the scalar component of a
  quaternion rounds to one. Compare a nontrivial rotation to the native
  matrix and keep the narrow small-vector case on the same convention.
* Game 1e4a40 and 1e5280 solve the swept legs, torso and head. Keep the
  sum of release and radius fixed. Scale the approach and release with
  elapsed time. The owner-local cast has a different origin. Standing
  ground checks remain fixed. On a hit the airborne cast commits its
  endpoint, so its minimum distance and landing threshold are velocities
  times elapsed time.
* Game 136e0 selects the root keys and updates animation blends. LS3DF
  35fc0 and 1ea50 evaluate a model and an interpolator set. Add the
  retained time fraction at the existing position, rotation and scale
  interpolation sites for elapsed-time callers only. A zero-length
  command that applies an explicit pose remains a seek. The integer
  timeline still triggers the note callbacks.
* Game 1fc050 advances the menu camera. Integrate its coupled position
  and speed recurrence by the fractional power of its transition matrix.
  Keep an unrounded state between matching samples. Native code applies
  the circular offset and look direction once. Game 1ad740 also needs
  the delta on the recorder's absolute track to avoid truncating every
  small scaled update independently.
* Game 18d65c consumes the mean of the acceleration ramp, including a
  partial step at saturation. 18df09 splits jump motion at the native
  40 cm clearance check. Track the rounding left over from an accepted
  displacement in world coordinates. Discard it on a blocked step,
  teleport, changed model or discontinuous clock. A single supporting
  plane permits a tangential residual. Game 1c4aac measures the prior
  displacement before actor updates, so use the prior duration too.
* Game 1fe70b and 1fe8e5 use fractional time for the camera. The two
  VM execution contexts use their own duration at 79655 (GETTICKTIME).
  1c7294 scales projectiles. Held automatic fire needs the time past a
  completed weapon step at 17b487 and 17b2ea. Preserve it when a new
  sequence starts on the same actor and item, on foot or in a car.
  Leave the item table, reload script, ammunition and events to the game.
* LS3DF 4eb30 updates precipitation while drawing. Integrate the wind
  and sinusoidal snow velocity in world time. Keep fractional world
  coordinates and per-particle phases, reset on native repositioning.
  Preserve the native renderer's creation, bounds, occlusion tests,
  geometry, rain direction and respawn positions. An obscured particle
  receives a lifetime derived from its native position and phase. A
  second view must not integrate a second period of world motion.
* Game e9919 subtracts engine usage and 3140a handles damage to the
  same tank. Carry the difference between the exact and exposed levels
  only if the observed level still matches. Leave the engine and script
  in charge of starting, stalling, setting and saving fuel.
* Game e82d5 and e8c7c apply the solver displacement around the mass
  centre. Rotate the short arm about that centre to avoid subtracting
  two large transformed coordinates. The second branch replaces a
  rejected step on a collision. Keep only the accepted remainder.
  At e4e41 use the cross and dot products projected onto the current
  road plane. Even a change of heading that rounds to a cosine of 1
  can have a nonzero sine.
* Game 1d5420 can reject the next segment of a projectile already
  inside a broad-phase box. Recognize the world and oriented-box
  callers from the current dynamic ray and repeat the narrow test.
  At 1e628d compare the hit parameter in metres with the length
  in metres. Reject points beyond the current segment and retain
  the native bone bias. Only the projectile skeleton caller is
  eligible. Unrelated melee, line and visibility tests stay native.
* Game 19e453 advances the direction and velocity of a scattered prop.
  Integrate the original coupled spring and damping as one recurrence
  over elapsed time. The 19eef0 collision receives the impulse once
  per entrance, including a short segment inside the broad phase.
* Game 5f4a3, 5f54e, 1240d4, 126113, 126881, 1272ed, 130ccc,
  130dbb and ac7ae reroll a conditional decision each update. This
  covers panic, screams, imitating a crouched leader, stumbling,
  idle and search behavior, and the pursuit horn. Preserve the
  original probability including the CRT remainder bias. If the
  native chance on an eligible 16 ms interval is p, use survival
  (1 - p) raised to elapsed seconds times 62.5. This constant
  calibrates the rate. It does not schedule decisions. Preserve
  state-entry choices such as the type of voice, jump or direction.
  At a reference interval each of the 32,768 original draws gives
  the original result. In diagnostic launches the log reports
  eligible actor time, trial count, hits and expectation on close.
* Walking traffic has a motion path independent of C_human. Game
  5edd6, 5e69b and 5f669 use elapsed time in milliseconds. Use
  mean speed in the downward cast at 5e6bd and preserve the
  sub-ulp displacement at 61d49 after native blocking tests. The
  model update at 5f123 also needs the phase. Keep the two passes
  after activation that allow the renderer to establish visibility.
  The ground-failure counter already uses a timed probe.

Run `python -B tests/game/hf1_subframe.py --us 16000 4000 500` for
repeatable live controls. The 500 us fixture tests 2,000 simulated
updates per game second, with one render per update. It does not
measure the throughput of the hardware. Use `hf1_pacing.py` without
that override to measure live rates and test release of the SDK owner.

### Playback and uneven intervals

Game 1ad740 advances the recorder's source time. Actors use scaled time
and the camera uses source time. At 1ad783 the cursor still points at
the preceding speed key on an exact integer boundary. Interpolate the
two absolute scaled endpoints with the corresponding slopes and use
their difference. Conserve fractional time on both sides of a key.
Keep seeks and reversals native. Pair recorder ticks at 1ae080 with the
same recorder, update number and unchanged source and scaled times.

The camera and target at 1ae28d and 1ae4c0 use the source fraction.
PlayStep uses the scaled fraction at 190295, a8f0, 2953a and 1dcf5.
A fractional time after a key is inside the next interval only if
that next key exists and has a strictly later timestamp. This matters
for vehicles, their velocities at 29587, human blending at 19037d and
the track at 1904df. Model calls at 19067c, ab38, 80395, 803fe and
97b14 consume elapsed time. Leave explicit seeks and pose writes alone.

For diagnostic child processes only, set MML_HF1_STATE=1 and provide
MML_HF1_STEP_US as a positive decimal integer or a cycle of 1 to 64
comma-separated integers from 100 to 83000. Invalid lists use the
normal clock. The menu and startup keep their own clocks. Run
`python -B tests/game/hf1_irregular.py` for uneven intervals. Keep
an input active for a whole number of identical cycles and check the
duration seen by the game. Compare tick-time reads within a command
block. Outside one, two instructions can run in different updates.

Measure recorded camera motion with the unmodified I3D_camera supplied
to a non-selecting SDK camera provider. The device view is an f32 matrix.
Inverting that matrix far from the origin can make a moving camera appear
to skip samples, or a stationary eye appear to move while it pans. Evaluate
the native Hermite segments and the eye-to-target difference in relative
coordinates before converting back to f32. Preserve the native ease,
keys, cut boundaries and projection. Run `tests/game/hf1_recorder.py`
on 290, 375, 385, 490 and 560. Compare both position and direction with
the actor's local pose and actual elapsed recorder time.

### Wheel contact

The probe subscribes to MML_EVENT_VEHICLE_PHYSICS_STEP during a driving
trace. In Rust, accumulate time using the individual solver intervals
and report the peak suspension input, the step that produced it, the
step that consumed it, vertical speed, bottoming, and time with at least
one driven wheel unsupported. Display the controls and measurements in
the game. The number of solves can exceed the number of game updates
on long intervals and fall below it on a sleeping vehicle.

In the pinned executable only the calls to e2e10 from e9257 and e953b
in C_Vehicle::Move use the correction. Placement and recorded vehicles
keep their own calls. The game chooses each surface, positive or negative
height, width, distance, tyre and contact query. In each solve sample
the rolling circle at the accumulated distance (e7aee, e4d7a). Apply
this height only to the native wheel queries. Carry the trailing edge
and distance past the boundary at eb35a and eb49c. Exclude initialization,
external resets and detached wheels. On a change of material, e3960
writes a sentinel before the game adds the distance of the entire
drive interval. Remember the distance already covered at that contact.
Continue from the actual height of the rolling tyre and carry only
the excess into the new material. Leave the game's random draws and
selection of the next profile in Update.

A finite difference between two
independently rounded distances can include a gap after losing contact
or changing from the resting plane to a fresh ground query.

At e3c6f use the derivative of the contact constraint for a supported
wheel on a stationary surface. With n the surface normal, u the up axis,
v the rigid body's velocity at the bottom of the tyre, and h the signed
rolling height, the closing rate is -dot(n,v) / dot(n,u) + dh/dt. Use
only the height change over this solve, including for subdivided frames.
Compute this before the game selects the compression/rebound coefficient
and clears support under negative load. Preserve the native calculation
for moving collision headers (e4276), hard compression stops, near-parallel
directions and absent contacts. Preserve impact impulses and damage.

MML_HF1_STATE diagnostic children can request MML_HF1_SMOOTH_ROAD=1
to isolate the underlying geometry or MML_HF1_ROUGHNESS_SEED with a
decimal u32 to repeat each wheel's draws. The fixture still consumes
each original draw. MML_HF1_ROAD_CONTROL=1 omits the rolling contact
correction for a matched baseline. Normal launches install no random
overrides and retain the game's own material and wheel settings.

### Controls

The digital brake at d4a4d and d4abb, the reverse-gear brake at d531d
and the handbrake at d5084 read the time stored at e4f3e by the previous
solve. Advance the actuator with the current interval. Store fractional
residue only for an unchanged vehicle, model and timer, count a duplicate
command once, and let the game apply the limit, pedal factor and force
conversion. A released pedal cannot accumulate pressure while asleep.
Analog controls bypass these ramps.

`python -B tests/game/hf1_chassis.py` drives the same empty city start
from settled idle. Start each run with the same profile stream. Use
`--road smooth` to isolate the base geometry, `--hand` for the
handbrake and `--control` for the uncorrected contact baseline.
The probe compares each command to the elapsed held time and that
vehicle's native ramp. Count commands once per frame even on long
intervals with multiple solves. On the automatic taxi, holding Brake
near a stop can engage reverse. Report reverse throttle separately
from the service brake.

The solver receives the average pressure over the part of the ramp
that it integrates, splitting at saturation. This includes every native
substep at e4cf5 and the single call at e4d2e. The callbacks and the
next step see the original endpoint. Preserve any intervening write.
Displacement at e7a2a uses mean initial and final linear and angular
velocities. Retain the game's explicit stop and collision retry.
Dropping a translation shorter than 0.1 mm at e7a64 would otherwise
produce a dead zone whose speed grows with the update rate.

Use `--pattern hitch --all-phases` to compare each possible first
interval or `--pattern hitch --phase 3 4` for two adjacent starts.
The interop probe owns the policy and renews it on a virtual marker
queued with the pedals. Skip the initial timer sample in the trace.
Require the first acceleration, braking and optional handbrake
intervals to match the requested phase. No real key is pressed.

### Drivetrain

The normal and fixed-steering MotorForce path for a running engine
checks the clutch at ea63d. On throttle release Tick can copy the
smoothed clutch at eaa1e a few instructions later. Use the same
operand in both places when that copy is certain. Keep the native
moment, 0.9 clutch, 0.5 m/s speed and nonzero gear checks.

At 1a0849 and 1a0855 the player applies two actions. The automatic
gearbox changes their meaning in reverse. Preserve the pair only when
the vehicle and its current command values still agree. The adapter
enters the drive section between e99c2 and ead03 for the elapsed
interval. During rapid changes it resolves shorter intervals using
the native automatic selection, MotorForce, clutch, Engine, Move and
MotorRot code. After a change of direction reapply the sampled
commands through SetPower and SetBrake. Keep fuel, sound setup, rest
timers, the SDK vehicle override and the outer game loop once per
update. Sum distance for the odometer and restore time_step.

The drive interval depends on the car's inertia, friction torque,
springs and mass and the operating state. Resolve the 2 ms reverse
dwell near its speed threshold. Finish each frame in full and carry
no simulation time into the next. At 500 us a single pass consumes
the entire interval. This path is scoped to the verified driver
controls. NPCs, garage placement, scripts and externally replaced
vehicle movement retain their own paths.

On a normal player-controlled vehicle, SetSteer at 1a0866 first
applies analog shaping and stores the target using the previous
steering limit. For each drive interval, carry the shaped command
to the current speed limit and advance the native actuator at dee70
before the wheel query. Split a reversal at the centre, where the
rate changes. Suppress only the matching final call at eb686.
Fixed-steering vehicles keep e987e. On the first throttle input,
ea74d guarantees the same drive path from sleep when power exceeds
idle and the car is unlocked. Leave the actual wake transition to
ea84f.

The interop probe can trace a shorter window at the native solve.
Pass `detail_from` and `detail_to` in seconds from the first throttle
command with `car` and `ride` enabled. The last four fields of each
detail row are the locked-wheel mask, four contact materials, four
tyre forces projected onto the forward axis, and longitudinal
acceleration. An unsupported wheel has no contact material. Request
`native_camera` at start and `camera_path` at stop for paired world,
camera eye and direction samples. The probe never selects a camera.

### Following cameras

Game 202793 filters the on-foot target. The five driving paths include
the behind view (1fed20), orbit (1ff4df), velocity (1ffcfc) and cabin
(2004e9). The pitch filters at 1feb46 and 1ff9a0 also integrate time.
Keep the native inputs, mode, speed limits and collision query. For a
retention of r at 16 ms, use r raised to the elapsed number of reference
intervals. A moving target needs its displacement over this interval
as well. The correction in frame_clock/src/follow.rs preserves the
original lag for constant velocity and vanishes on a 16 ms update.
Reset history on discontinuities, including a new camera or mode.
Compare the relative eye and direction separately from actor motion.

### Script command scheduling

Game 69a50 executes a single instruction or continues a command block.
The same code serves mission actors, detectors and SDK programs.
At 69a89 the original virtual call gets the duration on every iteration.
For WAIT, 72b33 adds this value to the current command age, 72ccd tests
the native unsigned threshold and 729d0 clears the age on advance.
SOUNDFADE at 740db also waits for its time. Repeating a blocked command
in the same iteration can exhaust a positive delay in one update or
loop forever when that update advances the whole clock by zero.
Yield on an unchanged instruction pointer, preserving the block flag.
In a chain of delays spend only the balance after each threshold.
Keep GETTICKTIME on the full frame and leave ordinary commands outside
a block on their original schedule. Synchronous subroutines have their
own execution path.

The native virtual instruction call at 69a91 stays in place. On the
paced clock, use the whole duration of each individual WAIT or SOUNDFADE,
including outside a block. Keep fractional ns separately by program,
instruction storage, PC and previous observed command age. The same
command must still be waiting on the next step to use that fraction.
Clear its history on completion. Pass the fraction plus the surplus
whole milliseconds to the next delay in this block only. At 74081
SOUNDFADE evaluates volume with the same fractional age. Keep serialized
age and argument rounding in the original integer format. A discontinuity
falls back to the exact serialized value.

Run `python -B tests/game/hf1_scripts.py` with the x64 example enabled.
It checks the first eligible crossing in six frame schedules, single
commands, a loop, register durations, zero waits, five concurrent
programs at constant rates, and stopping a long wait. The fade test
uses an empty frame register and checks timing only.
For a 50 ms frame, returning at that frame's end can be nearly 50 ms
past the requested time. Do not equate this with a missed update.

### Debris and physical objects

Game calls glass and debris with the same integer at 1c4ed9 and 1c4ee8.
Both callees promote zero to one. For a live fractional tick use its
actual duration at 16ad56 and 16caa1. The native release, ground check,
rebound, spin and deletion paths keep ownership. At 16af01 and 16cb8f
take the velocity after gravity and integrate displacement at the mean
velocity. Reuse higher precision position and velocity only if both
the last written point and the newly observed endpoint agree with
the previous uninterrupted flight.

The physical object paths at 63382 and 691ad otherwise skip an entire
step when no integer millisecond has elapsed. Use the actual interval
for motion and rest. For the first calls to MoveCount from MoveBox
and airborne MoveWheel, gravity is a force. Divide by the body's mass
and use the native substep duration. Keep the local displacement in
sync with the wheel reach calculation. The native retry and spring
paths continue to handle contact and impulse response.

Run `python -B tests/game/hf1_fragments.py`. Script registers retain
the pose after each of 72 native updates. The debris case reads the
same frame and velocity around each snapshot and compares elapsed
time to the change in vertical velocity. A temporary display limit
gives the external reads room between updates. The simulation still
uses the selected 16, 4 or 0.5 ms interval.

The hotel case opens slot 155, finds a static glass surface and triggers
the native EXPLOSION command from a temporary actor near upper panes.
Check the glass list at game+310, not the debris list at game+348. The
live glass acceleration is 8 m/s² and the debris acceleration is 10 m/s².
Require the same active falling piece on both sides of the interval.

## Authored rigid bodies

The scene's type 9 actor has its own update at Game+16730. Convert the
tick duration at 167ea. Integrate translation using the velocity and
displacement integrals of the native linear drag and external force.
The normal 16948 call to 1ca90 can retain precision for a matching
pose. Keep native angular dynamics, contacts and the 173d8 retry.
An impulse seeds five at 1ae43 or 1a15d. At 17d6a count 80 ms of
simulation before a body may sleep. Reserve five for a fresh impulse.
Long frames split in two and each pass consumes its part of the time.

Run `python -B tests/game/hf1_rigid.py` on profile 4 save 275. In
mise11-vila the actor @zidle has a matching static wooden box in the
map. The command block moves the source of the explosion clear of
the chair before the next tick. Measure the real object's pose in
script registers and its two native pose slots. Keep initial free
flight, eligibility and final support separate. After the upward
impulse the chair may land on the map's original box. A standing
player, the Action button and a shot into this box did not wake it.
