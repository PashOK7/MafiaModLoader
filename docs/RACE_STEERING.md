# Fair Play steering prototype

The target is a race opponent that minimises valid lap time through the stock
vehicle physics. It will need a documented vehicle and race configuration,
ordered track progress, legal road coverage, and an independent control owner.
A measured best lap is a reference that can improve as new runs are found.

## Solo practice on the Fair Play circuit

In the Mafia 1.2 lab, start countryside Freeride, spawn the white
Brubaker 4WD (colour 0, `miller00.i3d`) and put the player in its
driver's seat. Run this program with the player as its owner:

```text
setmissionnumber 30131
change_mission "mise06-autodrom", "start0", 0
end
```

The literal mission number makes the stock 06-03 scripts return
before race initialization and the cinematic replay. After the
mission loads, run `zatmyse 0` to clear its initial fade. Align the
car with the grid straight towards positive X and use chase camera
mode 9. The transition carries the seated driver and Brubaker and
leaves the countryside car in the old scene. Verify that the
Brubaker is the sole car and the native race pointer is null.

### Selecting a continuation from the native car state

In a rolling 1.2 lab drive, `exit_portfolio` declares `after_gate`,
`scoring_gate`, `committed_through` and `alternatives`. An alternative
carries `road`, `edges` and `actions` on the same surveyed stations as the
armed guide. Set `MML_FAIR_PLAY_EXIT_CUDA_IMAGE` to the resident CUDA
binary and use the CUDA build of `race-rollout`. The drive pauses the
native replay immediately after the selected ordered gate. The fixture
reads the car, wheel, roughness and controller state at that tick.

`route-joint-choose-continuation SCENE CUBIN` permits the same calculation
over recorded states. It compares all supplied options through the
later guard. Geometry already read by steering or brake preview and
commands through the current transition must match. The sector is the
primary score. Among options within one native tick of the best sector,
the guard time and exit speed break the tie. The selected model replay
must also pass in Rust. `bolt_pair.continuation` installs only a prepared
option on the same captured tick. If no option is legal, the diagnostic
ends before the next driving tick. The receipt includes `exit_choice`,
the measured state, candidate outcomes and wall time.

The 1.2 lab kept its qualified approach and selected among 18 prepared
guides grown from measured exits. The 20-entry offline check and the
clean 19.338 s native proof are recorded in the
[measured continuation review](JOURNAL.md#continuation-selection-from-the-measured-hairpin-state).
The measured 1.994 s decision ran with the game clock paused.

### Archived TrackMafia comparison ghost

Run `tests/game/trackmafia_ghost.py RECORDING PLAN MANUAL_GHOST SCENE OUTPUT`
from the repository root to convert a 10 Hz Mafia 1.0 TrackMafia v3
recording. The converter reads the recorded body matrix and measured wheel
steering, validates the position and facing against the same actor record,
and resamples onto the native ghost's step. It integrates wheel rotation
from recorded speed and the calibrated wheel radius. Brake lamps are
unavailable. The generated JSON records the source hash, timing-line
interpolation and the short extrapolation to the recorded finish time.

Set `MML_FAIR_PLAY_ARCHIVE_GHOST` to that JSON path for the native Rust
Fair Play drive. The 80.090697 s manual ghost and the archive arm hidden
before the run-up and share the live driver's ordered timing-line
crossing. The optional archive supplies comparison geometry for playback.
The surveyed track and vehicle simulation supply the search inputs.

### Flying lap baseline

From the repository root, run the Rust binary with
`fair-play survey REFERENCE PLAN [RUN_UP_M]`. The reference is the
recorded complete 1.2 native pacer lap. Rust locates the physical
start-finish gate and surveys the native asphalt and kerbs through
the active lab bridge. The default approach starts 1,000 m before
the gate along the reference lap. An explicit distance selects an
earlier or later release on that lap while preserving the gate. Use
`prepare-joint` on the new survey to measure its standing releases
before a cold search. The reference supplies the order of the bends.
The measured pavement supplies the racing limits.

Run `fair-play search-kerbs SURVEY PLAN CUDA_IMAGE SECONDS [CAR]`
with the raw geometry survey to find a fresh plan from rest. The
approach is judged by crossing speed and a clean continuation through
the opening section. The full-lap clock starts at the native timing
line. Reuse of a saved standing approach is gated on beating the
owner's 198.181 km/h native entry with a clean opening.

### Standing approach as a separate sector

Run `fair-play run-up-prepared CAPTURE PLAN CUDA_IMAGE 300` with the
raw output from `prepare-joint` and the [release-built CUDA-enabled
solver](#resident-cuda-rollout-experiment). Use the same host build profile
when attributing timing differences to a search change. Keep the
scene and CUDA image fixed when comparing host profiles.
Each CUDA trial starts at the measured stationary release and ends
at the physical start line. The objective
is maximum interpolated crossing speed over the measured release set.
The recorded elapsed time is diagnostic. The steering preview beyond
the plane uses the terminal approach tangent. Later gates and the
geometry of the first corner are outside the search.

Run-up batches score new policies on every measured release. The
search reuses a complete matched result when road coordinates, edges
and actions match exactly within the same wave or the eight most
recent waves. The cache belongs to one search, with a fixed set of
releases. It stores both legal results and rejections. Rust checks
distinct candidate and release pairs concurrently, then considers
them in their original order. The [cache comparison](JOURNAL.md#2026-12-03--exact-screening-work-in-the-fair-play-run-up)
keeps the standing releases and CUDA image fixed.

After half of the budget and a confirmed result, the search also
proposes joined line variations around corners with a measured
energy shortfall that can still affect speed at the line. The final
half gives distinct candidates separate slots for confirmation.
These proposals use the same measured releases, wheel material
checks and crossing-speed ranking as the rest of the search.

Run `fair-play drive-run-up PLAN RECEIPT [CAR]` to repeat the selected
approach in the solo lab. The receipt includes measured crossing
speed, wheel materials, ghost timing and the raw vehicle samples on
both sides of the plane for the next sector. This completes the
approach-only comparison. Qualify the continuation separately before
reusing a saved run-up for full-lap search.

### Native full-lap replay

Run `fair-play drive PLAN RECEIPT [CAR]` for the first native test of
the fresh plan in the open solo lab. The
default car is Brubaker 4WD. Rust captures the settled release and
reads the selected car's drivetrain, chassis, brakes, wheels, tyre
tables and surface roughness from the game before each drive. It
matches that release to the native feedback run and simulates the
plan in Rust. `fair-play calibrate PLAN RECEIPT [CAR]` runs just the
capture and forecast. The contact exporter uses upward static native
triangles. It needs coverage for any other collision primitives the
selected route uses for wheel support.

Run `fair-play repeat PLAN RECEIPT [CAR]` to compare native releases
with the supplied policy fixed. This entry point skips release-dependent
plan selection and repair. Each receipt includes the 171 settled-release
words. Compare those words, the applied controls and the ordered gate
times across runs. Keep a differing-release result as a robustness
observation. Use a distinct receipt path for every attempt.

The runner parks the observer car on surveyed ground outside the race
corridor before settling the tested car. The receipt gives the selected
`observer_parking` and the confirmed native `physical_pedals` mode. Live
drivetrain refresh preserves the plan's calibrated pedal model for both
the Rust forecast and the native test.

New physical-policy receipts include `line_tracking`. The signed lateral
offset is aligned by consecutive guide stations, independent of lap time
or start speed. `actual_to_forecast_m` measures disagreement with the
modeled path shown in cyan on a complete forecast. `forecast_to_guide_m`
shows departure from the input guide even when the game repeats the
forecast accurately. Remaining wheel clearance translates the modeled
wheel reserve by that measured lateral error. Use the actual wheel
material and collision checks to qualify physical contact.

Use `fair-play repeat-matched PLAN OUTPUT-DIRECTORY [CAR]` for two
attempts from one freshly settled stationary state. The fixture
restores the native body and wheel state for each attempt, then
simulates the full run-up. The directory receives both receipts and
their release, path, gate and first contact rejection comparisons.
The command reports a failed qualification after recording both attempts
if a completed receipt records a contact rejection.

### Matched Fair Play drift audit

The matched receipts include native trace words from tick zero and
the Rust forecast trace from tick one. The new data in
`re/race-baselines/autopilot-stage1-fair-play-divergence-v1/`
repeats the native sample words, path, gates and rejection exactly.
The model ends at tick 2927 and the game rejects at tick 2940.
The 13-tick difference combines different trajectories and possible
contact model differences, so use the paired states before comparing
their decisions at the pavement boundary.

The old plan's first edit applies sideslip-based countersteer and
throttle cut from launch. Tiny residual planar velocities produce
large signed angles at essentially zero speed. Recomputing the
throttle cut from the preceding native velocity and forward vectors
reproduces all ten initial native throttle commands within 0.00001.
At tick 2 the model and native steering inputs first differ by over
0.01. At tick 4 the predicted throttle is 1.0 and the game applies
0.2 with a preceding planar speed of about 0.00074 m/s. Brake inputs
first differ by over 0.01 at tick 2067. By then the two rollouts occupy
different poses. The comparison does not isolate a defect in the
brake actuator or justify changing the archived schedule.

The separate straight regression uses the 256.591 m section at
survey indices 412–540 of the chord experiment. Its input guide is
within 0.012 mm of the chord. The native chassis moves between
-0.585 m and +0.486 m relative to that chord on the first pass, with
two steering reversals above the diagnostic command deadband.
`regressions.json` identifies both tests and the preserved inputs.

### OptiX and Tensor audit

The archive `re/race-baselines/autopilot-stage1-accelerator-audit-v1/`
contains the frozen audit sources, inputs, timings and ranking results.
The OptiX diagnostic writes the same 24-byte point and normal as the
CUDA road kernel. At 524,288 queries, the measured submit-to-readback
times for OptiX and CUDA were 7.129 and 18.487 ms on Fair Play,
7.021 and 8.133 ms on Countryside, and 7.044 and 14.950 ms on Forest.
Small 96-ray submissions in a separate pass were 0.068–0.071 ms
for OptiX and 0.062–0.318 ms for CUDA. These are isolated batches,
with BVH build time reported separately. They do not measure an
integrated rollout or deadlines under three active labs.

The replay queries agreed on hit classification. The maximum shared
position deviation was 0.156 mm. On Forest, the different triangle also
produced a maximum normal-component difference of about 0.000292.
Synthetic boundary probes exposed distinct interval semantics. A ray
starting on the upper surface found the lower sheet in OptiX. A ray
ending exactly on the surface was a miss. Rust selects the upper sheet
and includes both endpoints for these inputs. Cover endpoint and seam
cases and preserve authoritative contact checks when integrating OptiX.
Do not infer native wheel sweeps from the ray test.

After eliminating fourfold duplication in the scalar benchmark, four
distinct FP32 scores took 0.00454 ms and prepacked Tensor scores took
0.00374 ms for 16,384 resident rows. Both numbers are amortized CUDA
event measurements over repeated dispatches. Packing on the host took
3.66 ms in that run. Repacking each live batch would erase the measured
kernel advantage. The regular scalar baseline matches its four
distinct scores exactly. Packing and inline conversion gave identical
Tensor results in the probe.

The 112 full-model labels cover 16 distinct policies and seven releases
on the right branch. Fourteen policies finish on all seven releases.
The true worst-release winners ranked 2nd, 2nd, 2nd and 3rd under the
Tensor scorer in the four held-out groups. Taking its top three
retained all four in this corpus while retaining 75 percent of the
candidates. A band of twice the observed FP32-to-Tensor error retained
15 of 16 candidates. The penalized-mean prediction errors exceed a
second, far above the sub-millisecond arithmetic error. The current
model remains unsuitable for pruning. Measure held-out route and
vehicle transfer with exact winner retention before enabling a scorer.

Every live `fair-play drive` arms the owner's 80.090697 s reference
from `re/race-baselines/fair-play-2026-11-29/manual-80.090697-ghost.json`.
It contains the recorded native body orientation and measured steering.
Wheel rotation is reconstructed from recorded velocity and native wheel
radii. The trace is sampled from the interpolated timing-line crossing
at the start to the same line at the finish. Its source is
`build/fair-play-manual-vs-own-20261129.jsonl`, ticks 147531 through 152519,
prepared by `recorded_trace` in `tests/game/manual_lap_ghost.py` with
the physical timing gate. The ghost is hidden during the run-up and
starts on the mission tick when the tested car crosses that gate in
order. The receipt checks its measured start against the native lap
start within one 16 ms tick and requires four animated wheels.

The fixture drives the native car at 16 ms per tick. The HUD displays the run-up
until the first crossing and then measures the lap through the second
crossing. The benchmark checks the intervening ordered gates and
requires the configured native wheel materials. `Target` displays the current plan's
predicted flying lap time when available. The HUD displays `Target --` while
the plan has no prediction. The benchmark receipt includes the owner's
80.090697 s lap and the ghost's start clock. The live world overlay
draws native asphalt boundaries in magenta and the forecast in cyan.
It intersects the surveyed `Asfalt` (material 1) triangles at each road
section, with a wider survey of the asphalt and a join tolerance for
narrow seams between matching pavement pieces. The controller's broader collision corridor includes material 6,
which the game labels sand or dirt road. Those faces belong to the contact
simulation and are excluded from the magenta overlay and the active
asphalt-and-kerb surface qualification.
When a forecast cannot complete the lap, the cyan line shows the
controller's requested path and `Target` stays blank. The player's
practice car is returned to its starting pose after the timed test.

### Fair Play video

Run `python -B tests/game/record_fair_play.py RACER PLAN COMPARISON MP4 RECEIPT`
with the solo 1.2 lab open. Use the Rust `race-rollout` executable and
a clean native Fair Play receipt containing `native_ghost` for the
comparison. A fresh `fair-play drive` writes this section with recorded
body axes and wheel motion. Position-only receipts are refused before
the recorder opens the game bridge. The recorder
keeps the full run-up and lap on the mission clock. It captures the
stock chase camera at native 1920×1080 every second simulation tick
with the native HUD, surveyed asphalt edges and four forecast wheel
paths colored by pedal state. It muxes the selected car's captured
engine audio using NVENC H.264 and checks the complete MP4 before
moving it to the requested output path.

For the owner's 80.091 s ghost, pass `--manual-reference` and use
`re/race-baselines/fair-play-2026-11-29/manual-80.090697-ghost.json`
as COMPARISON. The film uses captured-release selection and can use
live recovery with `MML_FAIR_PLAY_LIVE_RECOVERY=1`. The ghost is
armed hidden and starts at the native timing gate with four animated
wheels. The film must pass the complete lap and material checks.
The manual time remains visible as a comparison.

For a rolling sector, add `--rolling-prefix PREFIX.json` with
`--manual-reference`. The prefix contains the verified run-up's road,
edges, actions and upward handoff speed in `speed_m_s`. The recorder
checks the applied handoff and every gate in PLAN. The overlay shows
the surveyed edges until the native handoff. The continuation then
draws the cyan body trace and four wheel paths from the captured
vehicle state and the active plan. The receipt records the observation
and draw ticks under `prediction`. `wheel_forecast_audit` compares
loaded contacts at the same native tick and the same projected guide
station. A clamped vertex shared by several forecast ticks does not
identify a unique contact for the station comparison.

Add `--manual-wheel-paths` to draw the four measured wheel contact
tracks from the source manual witness. Gold dashes show the ordinary
wheel paths and red dashes mark recorded service-brake input above 5%.
The contact paths are clipped to the same timing planes as the ghost.
The recorder requires all four paths, adds their color legend to the
MP4 and verifies the native drive before publishing it.

### Continuous refinement

`tools/fair_play_optimizer.py` runs the Rust CUDA
`fair-play refine-kerbs` mode on already qualified spatial
policies. Supply each starting pair with `--ready PLAN NATIVE_RECEIPT`.
The optimizer preserves a native leaderboard, explores a separate
annealing branch, and varies the magnitude of changes inside each
search. It regenerates the opening and tests every plan from
standstill. The manual ghost remains a visual reference.

The visible console reports each attempt and its current best.
The output directory contains `status.json`, `leaderboard.json`
and one directory per attempt with its logs, policy and native
receipt. Create the output directory's `stop` file or use Ctrl+C
in the console to stop. `--check-lab` validates the configured
1.2 lab inputs. The `--restore` name must refer to its solo Fair
Play restore point. The supervisor restarts failed workers and
the worker retries operational failures with a bounded delay.

### Live search viewer

The standalone Windows Rust viewer starts and follows the same cold optimizer
used for Countryside, Forest and Fair Play. On the local machine, launch
`build/race-search-viewer-20261202/bin/race-search-viewer.exe`. Choose the route
and a search budget of 15 to 600 seconds. Route preparation can take additional
time. The matching CUDA-enabled `race-rollout.exe` can sit beside the viewer
or be set with `--solver PATH`. Presets use
the archived survey/calibration files in `build/joint-cold-20261202` and the
`resident-spread.cubin` image in `build/shared-rollouts-20261202`. Use
`--fixtures DIR` and `--image PATH` for equivalent files at other locations.
Build the viewer with `cargo build --locked --release --manifest-path
tools/race_rust/viewer/Cargo.toml`. Build the solver with the CUDA resident
recipe below.

Drag to pan and scroll to zoom. **Fit active window** fits the first
working interval in the selected batch. The mesh layer displays the
actual contact triangles and their materials. The surveyed edges, the
wheel-footprint proposal limits and the ordered gates have independent
layers. Several sampled candidate guides show the shape of the proposed
line. Their endpoint dots are the returned CUDA positions. The cyan
body and four wheel lines come from an existing Rust simulation of a
parent. Orange segments indicate service braking in that trace. The
green confirmed guide uses the candidate accepted across the configured
releases. The batch timeline can be inspected while the search advances.

Each launch writes `telemetry.jsonl`, the solver log, the result and
the confirmed policies into a new directory under `build/race-search-runs/`.
Open the telemetry file in the viewer while the search is running or later
to inspect its history. `--open PATH` follows an external or recorded stream.
For standalone `route-joint` or `fair-play joint-prepared`, set
`MML_JOINT_TELEMETRY` to a new `.jsonl` path and optionally set
`MML_JOINT_ROUTE_LABEL`. Closing the viewer leaves a launched search running.
The Stop button cancels the exact child process while preserving the stream
and policies published so far.

The solver shares existing GPU results and existing Rust parent traces.
A bounded writer publishes updates at completed batch boundaries, with a
250 ms minimum interval for normal waves. Slow file I/O can drop intermediate
updates. The final update and the viewer report the drop count. CUDA timings
report the real kernel plus synchronization and transfer totals. The viewer
uses OpenGL and reports its renderer. The current cold solver uses CUDA
screening and Rust verification. OptiX and Tensor experiments remain separate
from this search. The contact mesh here is the wheel surface used by the
solver. Swept body clearance is measured by the separate native and GPU tests.

### Joint cold search

`fair-play search-joint SURVEY PLAN CUDA_IMAGE SECONDS [CAR]` is a
separate cold solver. It accepts surveyed geometry and a freshly
calibrated standing release. Use `prepare-joint` with the same arguments
to capture inputs for `fair-play joint-prepared CAPTURE PLAN CUDA_IMAGE SECONDS`.
The original cold and warm commands are still available for comparison.
For standing routes, feed the surveyed cold request to
`race-rollout route-joint SCENE SECONDS CUDA_IMAGE` on standard input.

The solver constructs initial feasible line and pace estimates from the
wheel footprint, pavement and calibrated tyre and powertrain model.
It then samples one policy for each linked window, with a continuous
lateral shape and a combined steering and pedal sequence. Explicit
commands are blended into the spatial feedback used by the native fixture.
CUDA integrates the vehicle and its wheel contacts through ordered gates.
Overlapping windows keep distinct physically driven exits and use a later
gate to evaluate the continuation. The same geometry determines where
control knots are concentrated. A straight candidate uses one chord
through its wheel corridor and smooth joins at the ends. Pedal timing can
change near braking approaches. Independent steering trims stay outside
the straight spans. Each trial starts from the measured release. Later
sweeps batch linked proposals from multiple windows and score every
candidate through the finish.

Rust replays the shortlisted complete policies on the matched release
set before export. The report includes search time, screened policies,
CUDA timing, CPU checks and the gate windows. In the solo 1.2 lab use
`fair-play drive PLAN RECEIPT [CAR]` to verify the exported policy with
the manual ghost at the timing line. Joint plans bypass incumbent
selection and release repair on the native drive. The manual trace
has no optimizer input.

Set `MML_JOINT_CONFIRM_WORKERS=4` to overlap matched Rust checks
with the next CUDA batches. Work can switch policy after completing
a release. The standing search tries additional survey-derived lines
and initial paces if its first search exhausts without a full finish.
Set `MML_JOINT_EVIDENCE` to an existing empty directory to retain
matched CUDA scores and confirmed incumbent exports. Use the complete
route-specific geometry and calibration listed in [the baselines](RACE_BASELINES.md#route-specific-cold-search-input).
The [paired cold run](JOURNAL.md#2026-12-02--cold-search-from-the-three-full-surveys)
records export timing and the original inputs.

### Throttle discovery from a measured drive

Run `race-rollout route-joint-throttle SCENE CUDA_IMAGE` with a JSON
request on standard input. Supply `geometry`, `gates`, `shift_model`,
`max_ticks`, and the saved `base` policy with `road`, `edges`, and
`actions`. Use the same geometry and packed moving `entries` as
`route-joint-paired`. Pass `first_tick` and consecutive `samples` in
native tick order, each with route phase, accelerator and service
brake. Both actuator values are normalized to 0 through 1. The
optional `approach_m` pair specifies the minimum and maximum
upstream observation distances and defaults to `[18, 55]`.

The search builds linked continuations for sustained pedal
interruptions. Each regenerated guide and speed envelope is tested
with full accelerator and zero service brake over the linked window,
the interruption, or a span that includes its entry or exit. The
exported `powered_span` states which interval owns both commands.
CUDA compares the field through the exit on two moving observations.
The reference policy's crossing tick bounds the screening horizon
at each observation. Rust verifies the applied pedals, exit and finish
on a single complete replay from each observation. A candidate needs
a clean gain at both checkpoints and on both entries. An interruption
with no confirmed gain keeps the reference policy. Recheck exported policies
with `route-joint-check` using independent standing releases and with
`fair-play compare-matched` in the same game fixture. Compare with
the manual telemetry after the candidate field has been scored.

### Longitudinal feedback on new joint plans

Independent joint search attaches `longitudinal` calibration to the
shift model. `route-longitudinal-model SCENE` exports the same calibration
for controlled replays. The route report keeps the field at the top
level for the Bolt fleet runner. A Fair Play plan carries it in `shift`.
The native fixture verifies `physical_pedals` when it arms this mode.
Use a resident image exporting `resident_rollouts_v11` with this
`ShiftModel` layout. Archived plans without that calibration keep their
original replay mode.

### CUDA flying-lap search

Build `race-rollout` with `cuda-resident-bench` and build a resident CUDA
image from the same source using the commands under [resident CUDA
rollouts](#resident-cuda-rollout-experiment). The image must export
`resident_flying_rollouts`. In the open solo 1.2 lab run
`fair-play search PLAN OUTPUT CUDA_IMAGE SECONDS [CAR]`, then
`fair-play drive OUTPUT RECEIPT [CAR]`. The input plan supplies the
ordering of cross-sections and gates. The search refreshes the native
contact mesh. It centres cold input geometry on surveyed asphalt and
retains the saved feedback edges and timing gates of an asphalt-only
incumbent. Candidate paths vary across the width available to the
selected car's footprint.

The device simulates each candidate from the matched standing release.
Feedback recomputes steering, throttle, brake, clutch and gear throughout
each trial. The search retains completed laps and uses geometry-derived
turn windows in meters. It can vary the target speed near entry, apex
and exit independently, or couple a speed change with a lateral line
change. Smooth weights bring each change back to the surrounding pace.
An asphalt-only input plan is also tested as an incumbent with its saved
target speeds and can qualify in the final CPU comparison. The search
also measures opposing heading changes along the candidate line. At the
strongest nearby reversals it tests tangent-matched cubic curves within
the surveyed wheel corridor, with several spans and adjustments to the
speed envelope. The contact rollout decides whether those curves can
actually be driven. The search ranks a full lap by elapsed time from the
first to the second start-finish crossing, with intervening
gates visited in order. It rejects loaded contacts outside `Asfalt` even
if the wheels never touch grass. Rust CPU replays the finalists before
saving a plan. The native drive audits the four wheel materials and
reports the first disqualifying contact. The time budget controls when
new GPU batches stop, and CPU validation runs after the final batch.

For a comparison with the 80.091 s manual lap, run
`fair-play search-kerbs PLAN OUTPUT CUDA_IMAGE SECONDS [CAR]`. This
surveys the racing corridor and intermediate gate spans using asphalt
and kerb materials 1 and 4. The physical start and finish planes
retain their original spans. The saved plan carries the material
mask into Rust CPU forecasts and CUDA screening, which requires
`resident_surface_flying_rollouts`. Native qualification requires
the current Bolt Pair fixture and audits loaded wheel contacts
from every wheel solve, alongside the grass flag.

Search settles three fresh cars at the same starting placement. CUDA
screens the nominal release. Rust replays the shortlisted policies and
the retained gate-window branches on all three releases. The report
records their individual flying laps in `release_laps_s`. Search
requires valid gates and materials on each release before comparing
the slowest time and then the mean. Saved plans also retain the
contact survey query path for subsequent forecasts.

The flying-lap plan can also save `actions`, using the shared spatial
route edit format. The CPU traces the current leader to locate brake,
lift and shift events. GPU proposals change the lateral line, target pace
and action schedule together around those events. They include independent
brake starts and releases, throttle overlap, held gear requests, and
short clutch or handbrake interventions. Feedback supplies the actions
between those windows. The saved edits are replayed with the same
steering transition on CUDA, the Rust CPU model and the native fixture.
The search report also scores the selected line and speed profile with
ordinary feedback and the selected actions on the incumbent line and
speed profile, all from the same captured release.

A complete input lap starts with a small batch aimed at the longest
light service-brake runs in the trace. The solver measures each run in
meters and uses the integral of brake command over distance to propose
later, stronger braking. It also tries distances close to the measured
one because greater pedal pressure can saturate the tyres. Proposals
can stay on power longer before braking, release the brake in stages,
and vary the approach and apex of the local line. The warm solver
spends its budget on these braking events while the best time is
improving and broadens the batch when that improvement slows down.
Trials with identical reference geometry can share it in VRAM. The
CUDA rollouts and the final CPU check rank complete asphalt laps.

## Minimum-time design

The objective is the earliest legal finish reachable through the stock
vehicle physics. The reference line, braking points, pedal commands and
shift schedule are outputs of that objective. The lab controller below
provides starting candidates and measured baselines.

The [minimum-curvature planner of Heilmeier et al.](https://doi.org/10.1080/00423114.2019.1631455)
uses a forward and backward speed solve with velocity-dependent lateral
and longitudinal limits. Use the same principle to generate better seeds
from the calibrated vehicle, then rank them under the game's full contact
model. The flying-lap search now straightens and smooths cold lines with
coarse-to-fine corridor constraints. It estimates speed for each line
from geometric curvature and the calibrated drivetrain. The backwards
braking calculation applies the lateral demand at that speed and leaves
the straights open to full power outside the braking envelope. The first
CUDA batch compares preview offsets and later braking proposals alongside
the candidate lines. The full contact rollout and the ordered finish
crossings determine the winner.

The run-up and the last part of the flying lap cover the same pavement.
The search aligns these passes at the two timing crossings and tries
carrying the late-lap line, speed targets and spatial actions into the
run-up. It blends the geometry and speed at both ends of the overlap.
The same early CUDA batch also tests continued throttle through short
lifts with little steering or edge correction, alongside changes to the
local line. Each variant still has to pass the complete asphalt replay.

The sector optimizer is shared with standing-start route search. Fair
Play supplies a flying-lap clock, its ordered timing gates and a strict
asphalt CUDA screen. The first crossing starts the clock and counts as
gate zero. The default 10-gate window with a 5-gate stride starts at
that crossing. Every candidate still simulates the run-up from release.
The replay locates gates in driving order, so the two visits to the
finish line map to different stations. Each window varies the line,
target pace, pedals and gears and carries distinct exit states forward.
Rust checks surviving branches over the whole lap, then CUDA independently
checks the selected candidate before export. The receipt records the
windows in `sector_search` and indicates whether they improved the exported
plan in `sector_export_selected`.

For a focused continuation, put an ordered finish gate at the end of
the measured corner and keep enough surveyed road beyond it for the
steering and pace preview. Place the start of scoring before any
braking being optimized. Additional timing gates can measure the
requested subinterval separately. This prevents a candidate from
moving its braking before the split to hide the cost.

The short sector batches cycle across all corner strategies. The
braking seeder uses nearby brake episodes from the trace to produce
paired changes when the first application leads into further braking.
These variants change the main application, the remaining brake or
throttle through the turn and the return to full power. They are
screened alongside the original continuation and line variants.
The gate windows also evaluate an explicit set of apex choices in the
dominant bend of each window. Early, reference and late apex stations
are paired with inside and outside entry and exit targets. Each line
gets controller feedback and, when a measured brake application is
available, fresh brake and throttle schedules referenced to that
candidate's apex. The gate-window receipt reports the number of apex
candidates, the number that passed the CUDA screen and an
`apex_improvement` when one of these candidates improves the
qualified whole-route time. Apex candidates get their own shortlist
and whole-route checks so they cannot fill the ordinary beam with
locally fast approaches that subsequently fail. The apex station
is a target on the surveyed ribbon. Wheel contact and time to the
exit gate determine whether the resulting drive qualifies.

The search tests both a full change to each proposed line and a
30 percent move from the parent toward it. Both move the road
reference and edge offsets together. Each line has a continuation
that carries the parent's action intervals through a monotonic
station mapping about the new apex. This tests the original pedal
sequence in the new geometry alongside feedback and newly seeded
brake and throttle intervals. The receipt reports CUDA qualifiers
for the partial and full changes in that order.

For a sustained brake application, Rust also proposes separate pedal
values over up to 16 road intervals. Each interval can perturb the
measured pressure independently, with a smaller change in its immediate
neighbors. Other proposals use speed and yaw rate as an estimate of
lateral acceleration, scaled by the calibrated car's lateral grip.
This estimate allocates proposals. The contact simulation on CUDA and
the CPU replay determine their time and pavement qualification.

Historical brake-schedule experiments. The `fair-play search-ticks`
and `route-search-ticks` commands are disabled for new searches.
The old pedal-only `action-search` and default `search_bolt_braking.py`
generation path are disabled as well. Use a coupled route search for
new geometry and controls. The script's manifest diagnostics remain
available.
Existing receipts can still be played and audited. The former
`fair-play search-ticks PLAN OUTPUT CUDA_IMAGE SECONDS [CAR]` refined
the brake command on a qualified asphalt plan. The selected braking
window is seeded from the replay and indexed in 16 ms ticks from release.
The search compares larger groups of ticks before testing positive and
negative changes at individual ticks. It also tests combinations of
local improvements. CUDA advances the full contact model to the exit
gate on each trial and Rust qualifies the shortlist on CPU.

After the coordinate passes, the search explores smooth pressure changes
over neighboring ticks. Some proposals shift pressure between two parts
of the window. The search temperature is expressed in seconds of sector
time and decreases along with the size of these changes. A slower
CPU-qualified proposal can advance the exploratory branch with probability
`exp(-time_loss / temperature)`. CUDA also screens proposals around the
best schedule, which stays available throughout the search. The report
records the result before cooling and the temperature, exploratory time,
best time and accepted slower moves by round.

With a CUDA image exporting `resident_joint_tick_brake`, the search
continues with paired exit policies. It locates the final brake release
in the incumbent trace and tests earlier transitions with varying
throttle, brake release and steering trim. Each CUDA lane gets its own
spatial actions and dense brake schedule. The Rust CPU replay checks
the complete ordered route and asphalt contact before saving both
parts of an improvement. The report records the eligible candidates
and the times before and after each exit round. A compatible image
reserves the final quarter of the budget for exit proposals. Images
with only `resident_tick_brake` ran the brake-only search.

`route-search-ticks SCENE CUDA_IMAGE SECONDS START_GATE` formerly read one
whole-route request from stdin and ran the same search offline.
The scene holds the fitted road, edges and calibrated release. The
zero-based scoring gate preceded the brake changes. The archived
`launches` entry described the standing start in both Rust and CUDA.
The fleet's archived `--cold-result` file included `plan` and `tick_brake`
with the recorded road, edges and launch. The fleet receipt audits the
applied brake commands and wheel materials
through the finish. A scene that permits several road materials sets
`road_material_mask` with one bit per approved contact ID and uses an
image exporting `resident_surface_tick_brake`. The fleet plan lists
the same IDs in `road_materials`. For the surveyed Countryside
bridge route, IDs 1 and 2 cover asphalt and the native bridge deck.

The saved `tick_brake` contains a zero-based `first_tick` and a dense
array of normalized `pressures`. During those ticks the driver uses the
saved service-brake command. Spatial steering, throttle, clutch and
gear logic continue to run. The native driver reports tick-brake
support and the Rust replay checks the applied commands against the
schedule. Build a CUDA image exporting `resident_tick_brake` with the
resident model generator below.

### Benchmark contract

Start with the countryside standing-start approach and bend for Falconer
Yellowcar and Bolt-Thrower in Mafia 1.0 and 1.2. Keep the existing 74.43 m
split for comparison. Place the scored finish on the surveyed continuation
after the turn, with ordered finite-width gates on the intended road. The
route through the junction and the finish location must come from the road
survey. Score native simulation time from release to that finish. The
Fair Play race ultimately scores the complete ordered lap.

Identify the executable, physics-affecting configuration, car and initial
mission and car state. Specify the native step schedule or the schedules
covered by the comparison. Define the full set of accepted player actions,
including handbrake, steering and pedal combinations, and transmission modes
where the rules allow them. The driver uses those same entry points and
available inputs. Match the starting snapshot and rules in every comparison.

Use the native observer to validate the path from release to finish. For the
asphalt benchmark, check each loaded wheel's material on every solve and keep
unknown observations distinct from confirmed loss of ground contact. Specify
when an airborne wheel is legal. Check ordered gate crossings and collision
rules independently. The current grass mask covers material 5 across the
tick, and the material list describes the last solve. Before using the
recorder to validate a stricter pavement rule, extend it to retain every
disqualifying material across the tick.

### Native replay and optimization

1. Build a repeatable native replay. Restore the same initial state, apply
   recorded player actions at identified vehicle input boundaries, and retain
   their effective values, native timing and resulting trace. Compare repeated
   replays on position, orientation, velocities, drivetrain and wheel contact,
   including after shifts and curb or edge contact. Demonstrate replay
   equivalence both from the start and from any intermediate snapshot used for
   branching. Position and speed alone do not establish equivalent state.
2. Search offline for legal candidate runs. Optimize the path and speed
   together with steering, throttle, brake and shifts. Include the approach,
   turn and continuation in the same objective. Use geometry and a calibrated
   vehicle model to propose candidates, including different manoeuvres and
   shift schedules. Score and accept candidates by native replay. Compare
   against the current fixed and adaptive references under the same contract
   and preserve the fastest verified control trace.
3. Execute the validated reference with feedback synchronized to the native
   input boundary. Present the path, speed and controls from the same plan in
   telemetry. Keep enough of the validated continuation to handle planning
   delay. When a disturbance leaves the validated tracking tolerance, solve
   from the measured state and record the intervention. Verify the driven
   result with the same timing and legality checks as the offline replay.

For Bolt, `python tests/game/optimize_bolt.py --evidence DIRECTORY`
starts a powered asphalt search from a controlled native capture.
The measured road line supplies a spatial steering guide. Shift
requests are generated afresh through consecutive engaged gears.
The candidate family includes holding second until the finish,
changing upshift RPM and progress, adjusting lateral offsets at
entry, apex and exit, and anticipating the road curvature. Requests
are generated in four-tick blocks. The search discards forecasts
that fail to finish within its horizon or repeatedly lose modeled
contacts. It verifies the shortlisted fixed schedules with another
synthetic wheel stream before ranking by the slower simulated time.
The `reference` and `winner` directories can be provided to the
controlled runner as `BOLT_SCHEDULE` and `BOLT_COMPARISON_SCHEDULE`.
The final acceptance comes from native timing and contact checks.
This first candidate family keeps full throttle and covers
sequential upshifts and spatial steering variations.

The 1.2 follow-up, `tests/game/improve_bolt.py`, starts from a
validated schedule and two controlled capture folders, one for each
wheel stream (583863 followed by 993749). It probes smooth steering
changes through the bend, single-tick shifts and an optional third gear.
Every sixth round repeats the wider shift search. Candidates must
finish on modeled road contact and improve both modeled times by at
least 0.5 ms to make the shortlist.

Supply `--native-ghost` with the reference receipt folder to check
each shortlisted candidate against the incumbent in the 1.2 lab using
both matched wheel streams. Once both clean native passes improve by
at least 0.5 ms, the challenger becomes the next incumbent and replaces
the verified chase recording. The preceding winner becomes its ghost.
The native mode uses the local controlled-run wrapper in `build`.
The default model runs `race-rollout.exe batch` on an entire group of
candidates per wheel stream. Legacy captures are converted to JSON
once for the checkpoint input. The parent still manages proposals,
receipts and native replay. Use `--model python` for the old evaluator.
Both models can resume the same checkpoint. If a native reference run
touches grass, the runner obtains one fresh matched pair. A second
unclean reference leaves the comparison inconclusive and the existing
incumbent stays selected. The same one-retry limit applies to failure
to create a native force receipt. The local wrapper accepts
`BOLT_FIXED_SETTLE=1` to settle the car from a paused spawn for
75 neutral 16 ms ticks before saving the common starting state.
With no ghost argument, the checkpoint contains a model-only proposal.
Use a separate output for each mode and one process per output. Reuse
the same inputs and output directory to resume. `--rounds 0` repeats
until stopped. Create `stop.request` inside the output directory to
finish the current round and stop with the lab restored. Remove it
before resuming. The powered search neither evaluates braking nor
proves a bound on future improvements.

### Two native cars in one mission

`tests/game/bolt_pair.py` exercises the lab-only 1.2
`tests/mods/bolt_pair` probe. It repeats two 220-tick command
schedules as separate drives and together from the same release.
Both participants are stock C_car actors. The probe keeps the
actors in the native update list with SetActState and the scene's
visibility stamp. It applies per-car commands through the game's
setters at the ordinary C_car::AI call to C_Vehicle::Tick.
The world's collision masks stay native. Only the paired peer is
added to the native exclusions for the selected car's body and
wheel queries.

The standard vehicle save restores the body. The lab synchronises
the omitted wheel ray travel, roughness phase and wheel release
quaternions. Each wheel has its own reproducible diagnostic random
stream, including draws during the native Update after Tick. The
observer samples 171 raw words after the full mission step and
keeps the native tick number. With the peer excluded, both 220-step
traces matched their single-car traces bit for bit. With normal
collisions, both comparisons changed at tick 93. This exercises the
countryside launch at 16 ms in 1.2. Long runs and larger groups
have separate acceptance criteria.

### Full native fleet run

`python tests/game/bolt_fleet.py build/bolt-fleet-run.json --witnesses`
drives the original countryside approach and finish in the 1.2 lab.
The default is 16 cars, reduced graphics and the stock rear chase camera.
Explicit sizes and `--follow --lite --chase` reproduce the historical
pacing ladder with its fleet overview.
Cars follow distinct offsets using native steering and pedal setters.
The probe rejects grass contact from any wheel collision substep before
the finish, requires every mission tick, and records inter-car collision
events and the native time per tick. With `--witnesses`, the first two
cars are also driven alone and compared across all 171 raw words per sample.

`--lite` batches native actor creation and release restoration and
temporarily disables mission shadows and particles. `--fast-spawn`
selects just the batched spawn path. Both keep native settling by default.
`--skip-settle` spawns above the ground query's reach and changes the
release state. Use it only for a benchmark with its own solo references.
`--compare-setup` repeats the first group with individual spawning, full
graphics and all car sounds. During the fleet runs the chase car retains
native vehicle audio. The remaining fleet cars use the game's normal
sound-disable path. `--all-car-audio` enables the comparison mode.
`--video` records the last group in the stock rear chase view and validates
the MP4 before publishing it. This recorder captures video frames only.
Live Present intervals are measured over the drive, separately from the
16 ms simulation step. Compare the full-drive p99 and maximum interval
before increasing the default group size.

`python tests/game/bolt_fleet.py build/bolt-long-fleet.json --long-route build/bolt-long-route.json --video`
uses the extended native road survey. Generate the survey with
`tests/game/survey_bolt_route.py` and the requested finish coordinates.
The 1.2 lab verifies the road-network hash against the survey. The
draft controller follows the surveyed line with a curvature-based speed
cap, individual lateral offsets and shift thresholds. Each lane also
uses the clutch during sequential shifts and exercises the handbrake
briefly near the end at a reduced speed. Scoring checks ordered finite
asphalt gates and native wheel contact through each lane's finish.
Long replays pause at the bridge command boundary and resume the same
fleet state. Trace collection checks consecutive native mission ticks.

### Rust sports fleet

Run `tests/mods/bolt_pair/build.ps1` from an x86 Visual Studio developer
shell. It builds the host-side `race-rollout fleet-profile` command and
links the i686 Rust static library into the 1.2 lab probe. `--sport`
requires both. The runner checks one Rust feedback call for every native
16 ms step of every lane and rejects a native p95 above 16 ms. Python
passes road data and collects results. The game hook reads native state
and applies steering, pedals, clutch and gear through the game setters.

`fleet-profile` samples the native asphalt triangles every 0.25 m around
each waypoint. It reserves room for the wheel footprint across neighbouring
sections, ranks six smoothed seeds, and refines the fastest seed with smooth
lateral changes scored by estimated traversal time. The speed envelope uses
the candidate line's own length and curvature and reserves lateral grip
under braking. The existing full Rust `batch` rollout is calibrated
on the short Bolt sector and needs a validated long-route scene before
it can rank full long-route command schedules. The live Rust controller
uses actual wheel angle, lateral velocity and yaw rate, and evaluates
the four wheel paths ahead of the car. It cuts throttle and applies
brake and steering when the observed state predicts a boundary crossing.
The route survey uses transverse timing lines across the asphalt. These
check traversal order and record split times. The planner uses the
asphalt mesh for lateral bounds, and the last timing line defines the
finish.
The native angular velocity about +Y is left-positive in the game pose
integrator. Rust converts it to right-positive for steering damping and
wheel path prediction.

The sports controller projects the car onto the route between samples and
interpolates its speed target and steering preview. Throttle and brake
share a signed demand with a short filter and a coasting band. The edge
governor and finish can release throttle immediately. `--raw-controls`
repeats the preceding sample-and-hold policy for comparison on the same
line. Each receipt counts pedal step changes over 10 percentage points,
steering command changes over 2.5 percentage points and total pedal travel
through the finish. The recorded pedal bars show commands at the game
setters. Wheel angle comes from the actual native trace.

Record with `--from-result PATH --sport --video` and the same
route survey. The runner repeats the complete clean fleet and follows its
measured winner using the game's standard rear chase camera (mode 9).
The on-screen throttle, brake, gear, speed and steering all come from that
car, as do the individual bars for clutch pedal, actual clutch coupling,
handbrake command and applied handbrake. The runner verifies the native
camera actor and mode before and after capture. Publication requires all cars to finish cleanly and the followed
car to finish first again.
Fleet captures pair every frame with the control and wheel-angle sample
from the same native 16 ms tick using the mission timestamp.
The soundtrack renders the lead car's native DirectSound buffers using
the measured playback frequency, gain and start cursor. It is a mono
mix of those sources and excludes the Windows endpoint mix and scene
audio. The other fleet cars stay muted.
The leader's audio is on by default when recording with a selected camera
lane. `--no-audio` opts out for diagnostics. An audio-enabled recording
requires a complete mix with a nonzero peak before publication.
When Windows locks the existing output, the decoded recording is kept
under its hash-labelled filename in `build`.

Continuous sport refines additional seeds and the incumbent with wider
lateral changes in both section orders. The receipt keeps the score for
every refinement. Use `--no-expanded-search` to compare the single
original refinement on the same route.

`--speed-limits LATERAL BRAKING` sets the two speed-envelope acceleration
budgets in m/s². The Rust planner uses them both when ranking a candidate
line and when producing its speed targets. The braking budget sets how
late the envelope starts slowing for a lower target. The gear predictor
keeps its own estimate of vehicle response. The receipt stores both
envelope values, and `--from-result` restores them for the recording.
`--speed-zone START END LATERAL BRAKING` changes those budgets over one
distance interval measured from the route start. The solver blends the
budgets over 12 m at each end.

`--optimize-speed` solves the speed schedule independently for every
lateral candidate. It uses squared speed as the state. A backward pass
finds the latest braking envelope from each curvature constraint, with
the remaining longitudinal tyre force determined at segment midpoint.
A forward pass then solves reachability from rest using the live stock
torque curve, ratios, clutch torque limit, mass, wheel radius and drag.
It integrates segment travel time and ranks the lateral candidates by
that total. The receipt counts the line evaluations. This planar model
uses calibrated effective grip and instantaneous forward torque
selection. The live gear predictor still handles shift transients.
With expanded search, `--screen-finalists` drives the four refinements
in order of estimated time from the same saved release. Each finalist
gets the full requested fleet size. Selection uses the fastest native
finish among the groups for which every car finished cleanly. A rejected
group remains in the receipt and the next finalist is tried.
`--from-result` repeats the selected group for the recording.
New receipts store the exact line, speed targets, lateral boundaries and
wheel footprint. Replay checks the road network hash and car geometry
before using that saved plan. Older receipts provide planner parameters
and require a fresh solve.
`--candidate-rank` selects a single zero-based feasibility candidate or
starts screening from that rank.

The shift policy compares holding the engaged
gear with each legal adjacent gear over 96 native-sized steps. Eligibility
comes from the stock setter's redline test, using the live engine speed
and the car's measured ratios. The branch model uses the native engine
and clutch kernels and approximates chassis motion along the racing line's
speed envelope. It compares distance travelled and resolves ties by
holding the current gear. The recorded result includes actual engaged
gear transitions and any refusals from the native setter.
`--no-predict-shifts` uses the preceding policy for a comparison.

### Rust rollout kernels

Build the release library for the same architecture as the Python
process.

```bat
cargo build --release --offline --manifest-path tools/race_rust/Cargo.toml --target-dir build/race-rust
```

The Python entry points load the library automatically from
`build/race-rust/release`. Set `MML_RACE_BACKEND=rust` to require
it or `MML_RACE_BACKEND=python` to run the comparison backend.
The Rust kernels handle body pose and transforms, native wheel
directions, tyre forces, suspension ray intersections, chassis
impulses, engine torque and rotation, native clutch, and full
grounded suspension contact preparation for single-car inputs.
The Rust power phase hands wheel torque to the motion solver before
using the resulting speed to advance crankshaft RPM and clutch.
Batched shapes and the mixed-precision missing-contact case use the
existing NumPy implementation.

The shift sweep shares complete model checkpoints at 16-tick
intervals up to the differing request. The continuous optimizer
shares checkpoints across a Rust batch. Its Python comparison
backend also caches repeated scores while the incumbent is
unchanged. Checkpoints retain the wheel stream, powertrain,
contacts, and finish interpolation state.

`tests/game/benchmark_rust_rollout.py --case SNAPSHOT SCHEDULE`
compares byte fingerprints of both implementations on every
captured tick and reports median step time for both wheel streams.
Repeat `--baseline-library PATH` to compare multiple earlier DLLs
in the same run. Trials rotate the execution order.

### Standalone Rust rollout

The same release build also produces `build/race-rust/release/race-rollout.exe`.
The versioned JSON input holds the initial native-size dry-asphalt Bolt
state, mesh, finish line, fixed steering, sequential shift requests and
wheel stream seed. The executable runs the entire clock, roughness
stream, contact preparation, motion and finish interpolation directly.

```bat
build\race-rust\release\race-rollout.exe run SCENE.json [TRACE.bin]
build\race-rust\release\race-rollout.exe bench SCENE.json REPETITIONS
build\race-rust\release\race-rollout.exe sweep SCENE_A.json SCENE_B.json OUTPUT WORKERS
build\race-rust\release\race-rollout.exe batch SCENE.json WORKERS < SCHEDULES.json
```

Convert existing trusted local pickle captures once with
`tests/game/export_rust_rollout.py --snapshot SNAPSHOT --schedule SCHEDULE --seed SEED --output SCENE`.
Pass `--trace` to the exporter to generate the original little-endian
comparison trace. The executable's `run` writes the same 551-byte
records when a trace path is supplied. They cover the body, engine,
shift/clutch state, wheel contacts, and roughness generator state.
The `sweep` command takes two scenes with identical controls and
different wheel streams. It writes the established `model.json` and
shortlisted manual command files for the native recorder.
The `batch` command takes an array of objects with per-tick
`controls` and zero-based `shifts`. It preserves input order in its
array of finish times or nulls and branches from checkpoints of the
first schedule.

### Fixed steering shift sweep

`tests/game/shift_sweep.py` evaluates the same powered steering
schedule at neighbouring native shift ticks. The first sweep changes
1→2 while holding second through the finish. The second fixes the first
upshift and varies 2→3. It first locates a useful third-gear window with
a coarse pass. Each 16 ms candidate runs against both wheel streams.
Contact rejection covers the exit after the finish, and a shift that
engages beyond the timing line is excluded from the shortlist.

`tests/game/record_shift_sweep.py` runs the shortlist in the 1.2 lab and
includes a hold-second control. It pins the release pose and the wheel
cache, saves both native receipts, and picks the lowest worst-stream
time among legal cases. Recorded engine speed at the request and just
before the tick of engagement are separate measurements. Engine speed
immediately after engagement is retained in the receipt. The shift RPM recommendations
apply to this standing start, powered steering schedule and finish line.
The capture renders each accepted trace as a ghost, including the
leader, and hides the car whose mission clock drives the capture.
This keeps all displayed finish times tied to the matched receipts.

### Evidence for the physical limit

The fastest legal native run gives an upper bound on the minimum time.
To bound how much faster any legal driver could go, derive a lower bound
from a relaxation that contains every allowed native run for this contract.
One starting point is an optimistic reachable-state model. Allow more
traction, faster actuator response and fewer road restrictions than the
verified native limits permit, while retaining the required route progress.
Tighten the bound only with limits established from native code and
conservative numerical bounds. Measured peak grip, finite input searches
and observed prediction errors alone cannot establish exhaustive coverage.

Record both bounds per car and build, with the assumptions and the timing
and numerical uncertainty. A 2.460 s verified run and a 2.450 s proven
lower bound, for example, leave at most 0.010 s of possible improvement
before measurement and numerical uncertainty. A strict optimum requires
the bounds to meet under the specified timing rules. With a loose or
unavailable lower bound, report the fastest verified run and the remaining
uncertainty. Preserve native receipts and a combined comparison video.

### Native replay fixture

`python -B tests/game/replay_asphalt.py --video` uses both configured labs.
It builds a command schedule with the existing reference driver and then
submits the same schedule continuously twice from the same native save,
restored into fresh cars of the same model. The fixture selects manual
gearing through the player action, checks the native player and vehicle mode,
and records each shift as a pressed action on a named tick. It validates the
16 ms mission steps and native pedal values and compares the resulting
trajectory, angular motion, steering, RPM, gears, wheel loads, compression
and native contacts tick by tick. The JSON receipts remain in `build/`.
Use `--schedule DIRECTORY` to replay commands from a previous manual run.

Input replay is implemented. The exact trajectory test still detects
different suspension compression before the first shift, even with matched
manual shifts and a fresh car for each run. The first test uses the existing
74.43 m split and the existing grass and collision rules. It is a
reproducibility test for the current fixture. Surveying and scoring the
continuation and establishing equivalent native start and contact state
remain separate acceptance steps.

The controlled Bolt test matches the release wheel travel cache and
can apply an identical isolated roughness stream to each drive.
The same-seed repeat recorded in
`build/native-roughness-branch-xp8yc015` matches chassis and wheel
trajectories in both builds. Changing the seed is a separate test
of robustness. Use paired time differences with the same seed for
both schedules, and use the current release-to-finish score rather
than timing the turn alone. To reproduce the first time comparison
from the repository root in the configured labs:

```powershell
$archive = New-Item -ItemType Directory -Path ("build/before-min-time-" + [guid]::NewGuid())
$env:BOLT_SCHEDULE = 'build/bolt-upshift-feedback-inputs'
$env:BOLT_ROTATION_ONLY = '1'
$env:BOLT_LAST_UPSHIFT_OFFSET = '3'
$env:BOLT_WHEEL_SEED = '583863'
.\build\run-bolt-rotation-ab.ps1 -PreviousEvidence $archive.FullName
```

Use seed `993749` for the second comparison in a fresh shell.
The fixture retains native trace receipts and verifies the combined
video before publishing it. The identical stream is for controlled
comparison. Speed improvements remain candidates for further testing
across draws, and a physical optimum needs the lower bound above.

### Prediction and feedback under varying physics

The game generates small suspension offsets from its shared pseudo-random
stream. A car-only snapshot leaves that stream and the current wheel
roughness state outside the saved state. See the
[native wheel code notes](../knowledge/notes/vehicle_physics.md#driving-replay-and-transmission-mode).

Use state already observable to the driver as a prediction input. A selected
wheel bump has readable phase and amplitude. A pending transmission event
has observed gear, RPM and driver input. Assess each forecast against the
native result at the stated horizon, and record how often the forecast had
enough information to apply. When a new draw, contact or actuator response
is uncertain, use a range of outcomes for clearance and braking and update
it after observing the next ticks. A disturbance large enough to make the
current plan unreachable calls for a new feasible plan.

`python -B tests/game/replay_asphalt.py --feedback --video` compares an
uninterrupted recorded schedule against the same reference followed with
live corrections. The driver reads the pose, heading, speed, RPM and
engaged gear every eight 16 ms native ticks and computes the next controls.
Both variants use the same stock rules. The fixture reports tracking error
and legal completion under the native contacts and timing. This is a
feedback benchmark. It does not treat an exact match between two different
draw sequences as an acceptance criterion. The separate exact replay mode
still provides a strict test when comparing equivalent full initial states.

The first comparison passed four of four feedback runs versus two of four
fixed-command runs. Both fixed-command taxi runs touched grass. The
one-tick roughness audit matched all 1,457 covered wheel observations
and identified seven fresh draws as outside the forecast. The feedback
trial reacts to the measured body and drivetrain state. The wheel audit
is separate and does not yet feed its offset forecast into the driver.

### Continuous Bolt contact feedback

`tests/game/continuous_contact_feedback.py` reads the native contact
stream and sends the next steering input before running the full
one-tick contact forecast for comparison. A linear lateral policy is
computed before release along the reference's speed profile. It tracks
position, sideways velocity, heading, yaw rate, actual steering angle
and the steering angle cached in the prepared wheel contacts. The
prepared angle acts on the current impulse. Contact preparation uses
the scalar angle from before the new input takes effect. The game
applies the native steering rate and the value is read back.

The lab controller evaluates the next reachable angles with
`Steering.native_advance`. It previews 12 steps of the lateral response and
clips the simulated continuation at each step to the native lock and
asymmetric turn-in and return rates. The live speed sets the first
command's lock. The reference speeds provide the remaining preview
bounds. `BOLT_STEERING_PREVIEW_TICKS=0` disables the angle search.

The default plant uses local slopes of the native tyre force
formula around the reference. It uses the recorded
wheel loads and reconstructs the planar slip and steering at each
wheel. This model uses static hub levers and a nominal clutch capacity.
Set `BOLT_STEERING_CONTACT_SLOPES=0` to use the fitted axle gains.
The separately evaluated one-tick forecast still advances the native
observed suspension and drivetrain state. The diagnostic setting
`BOLT_STEERING_OBSERVED_IMPULSE=1` solves the imminent native body
impulse before sending the command and uses the predicted body state
for the first preview update.

The default value of 2 publishes the reduced-model steering first and
then solves both body impulses that precede the command's first physical
effect. When a refined request reaches the current input sequence, it
replaces the earlier request. The game takes the available request at its
ordinary boundary. Each lab uses a separate Python process. Set the
value to 0 to publish only the reduced-model request. The one-tick
body and wheel checks and the two-tick body check are scored separately.

At the first impulse affected by the requested steering, the preview
shares the prepared hubs, road normals, tangential velocities and
suspension loads across all reachable candidate angles. It applies
each candidate's native wheel directions and advances the body for
comparison. The rest of the horizon uses the reduced plant. The
three-tick check uses the next scheduled pedals and shifts and only
scores candidates with an observed matching steering request.
`BOLT_STEERING_ACTIVE_CONTACT=1` enables this experimental solve.
Tracking receipts include lateral, longitudinal and combined planar
error at matching native ticks.

`BOLT_ACCELERATOR_CONTROL=1` compares two steering feedback runs with
the same saved release state and wheel stream. One uses scheduled gas.
The other can trim gas on the native input boundary. The controller
uses a single-step powertrain probe before a planned transition across
the positive 2 m/s shaft-slip threshold. Outside that branch correction
it keeps the scheduled accelerator. The fixture checks actual pedals
against the stream acknowledgement. It scores each forecast horizon
only when the observed pedals match the assumed inputs.

`BOLT_CLUTCH_CHALLENGE=1`, with accelerator control enabled, runs a
native clutch challenge. The reference uses one modeled gas pulse at
index 464. The two comparisons use the recorded steering and either
fixed gas or the live accelerator policy. Before release the fixture
matches the four wheels' accumulated travel since their last road ray,
which the vehicle save omits. It records the complete contact snapshot
of every release. The isolated challenge uses one wheel stream for all
three passes. Use `BOLT_CLUTCH_CHALLENGE=mixed` to run both comparisons
with another wheel stream and steering feedback enabled.

Set `BOLT_STEERING_LONGITUDINAL_WEIGHT=4` with the mixed challenge and
active contact solve to compare two steering policies with identical
clutch feedback. The joint policy scores the longitudinal position and
velocity at the first steering-dependent impulse. For the remainder
of the short preview it carries that velocity difference forward. It
only accepts a candidate whose projected planar peak is at most that
of the lateral controller's choice. The receipts decompose late
motion using the streamed native mass centre, full body axes and
velocity, including the game's rounding around the body pivot.

Set `BOLT_FEEDBACK_SCHEDULE` to a directory with the same manual
replay receipts as the fixed asphalt trial. The reference and both
comparison passes use that input schedule. Add
`BOLT_STEERING_POSE_PREVIEW=1` to compare the joint policy with and
without a first-order body rotation term. After the exact first
steering-dependent step, the test projects the angular velocity at
the chassis origin and the relative linear velocity onto the future
reference tangents. The extrapolation holds both rate differences
constant over the reduced preview. The fallback command and exact
contact solve retain the same request boundary.

Use `BOLT_STEERING_FOURTH_STEP=1` with the joint policy to compare
the three-step solve with one more contact and body step for the
nominal steering candidate. The nominal continuation uses the next
scheduled command, current wheel phases, and the native contact
solver. The candidate search adds the nominal fourth-step difference
from the reduced model to the other candidates as a common residual.
The first command can use the clamped linear feedback via
`BOLT_STEERING_FAST_FALLBACK=1`. A 9 ms sample-age budget determines
whether to start the additional work. The receipt checks the nominal
fourth pose where the delivered controls match that forecast.

Add `BOLT_STEERING_CANDIDATE_FOURTH=1` to compare a common residual
with an estimate interpolated from the nominal candidate and the
farthest reachable angle. The alternative carries its own drivetrain
and reuses its third-step body result from the shared solve. It starts
when the snapshot age is under 13 ms. A late refinement still has to
match the current input sequence. The receipt reports how often the
second angle was evaluated and how often its predicted controls and
pose could be checked against the game.

Set `BOLT_STEERING_MINIMAX_PEAK=1` to compare the joint policy with
a guarded preference for the smallest projected planar peak. The
experiment changes the joint-policy command only if the reduced
preview predicts at least 0.15 mm improvement above the 1 mm target
band. The receipt compares both choices on the same live state.

Set `BOLT_STEERING_LONGITUDINAL_FORCE=1` to compare constant relative
speed with the longitudinal tyre-force derivatives from the same
linearization used by lateral feedback. The controller seeds its
position and speed error with the exact third-step response, then
integrates the candidate-specific longitudinal acceleration across
the reduced continuation. Both comparisons are opt-in.

Add `BOLT_STEERING_LIVE_REAR_SLOPES=1` to refresh the driven tyre's
longitudinal derivatives with respect to lateral velocity and yaw
from the prepared contacts. The alternative uses current normal
load, wheel slip, rolling direction and driveline torque. The
longitudinal projection gradually removes the change from the
reference derivatives over its reduced horizon. Add
`BOLT_STEERING_RETAIN_REAR_SLOPES=1` to compare that decay with
holding the measured derivative change across the same horizon.

The lab records the target with one controlled suspension random
stream. It then restores the same saved car state for an open-loop
pass and a feedback pass with a second stream. The feedback reader
receives current wheel state and never reads the seeds. Forecast
accuracy is measured only where native snapshots were received.
Missing native wheel contacts are counted separately. The full-drive
tracking statistics compare real positions to the first pass at
matching ticks and include every tick of the schedule.

## Lab controller

`tools/race_steering.py` builds a smooth planar path from one observed native
opponent lap. The gate lines validate progress. Some extend across hills and
are unsuitable as driveable boundaries. The controller follows a speed-scaled
lookahead point and lowers its target speed before tighter curvature. The
braking envelope uses provisional lateral and longitudinal acceleration limits
of 4 and 3 m/s², respectively. The test driver sends analog steering, throttle
and brake through the game input bridge. It uses the stock transmission and
can request a forward gear on the starting grid.

Load save 105 of profile 0 in each lab, let the opening scene run, and confirm
the race options in 1.2. Load `debug_views` to expose the circuit and opponents.
Keep the player car stationary on the grid. Run from the repository root:

```bat
python tests/game/race_steering.py --game 1.0 --game 1.2
python tests/game/race_steering.py --game 1.0 --game 1.2 --reference build\race-reference-EXAMPLE
```

The first command prints the path that replaces `build\race-reference-EXAMPLE`.
It follows one opponent through consecutive gates for a complete reference lap.
The second command saves each run under `build/` after releasing its inputs.
`--distance` sets the target distance past the start line. `--speed-limit` sets
the cap in metres per second. The JSON includes native gates, controls, damage,
contact events, and deviation from the target line. Times use the wall clock.

## Measured sector

| Build | Target distance past the start line | Ordered gates | Wall time | Peak speed | Native contact events |
|---|---:|---|---:|---:|---:|
| 1.0 | 465 m | 0–5 | 42.62 s | 60.8 km/h | 2 |
| 1.2 | 465 m | 0–6 | 39.83 s | 60.8 km/h | 2 |

Both runs completed the first tight turn and recorded no vehicle damage. Both
had contact with another car near the start, so these are completion results
with traffic present. Path error p95 was 5.11 m in 1.0 and 4.03 m in 1.2. The
captured lines came from different native opponents. The two times are the
first measurements for each build and cannot rank them.

## Flat asphalt sector

Countryside Freeride (`freekrajina`), from XZ `(-1611.75, 1084.64)` to
`(-1624.66, 1156.24)` before the junction. The measured centre line is 74.43 m.
In both labs 507 static rays across a 6 m strip found only surface 1 (`Asfalt`).
Both roads are flat within the protocol's 0.04 m height tolerance. The trial
uses the Freeride start car and no traffic, pedestrians or police.

Run `python tests/game/asphalt_sector.py` with both labs in Countryside
Freeride. The fixture restores a settled native car snapshot for each run and
sets its initial velocity before the timed entry. It interpolates the entry
and finish crossings using contiguous native mission steps from `vehicle.trace`.
Small steering commands use the primary action slots. The secondary slots
did not steer at a command of 0.16 in either lab before joystick takeover.

A run is invalid if a wheel's native ground contact selects material 5
(`Trava`) between the timing lines. The recorder reads the wheel solver after
each invocation and retains grass hits across every solve within the tick.
Body overhang is allowed and the asphalt edge is usable. An unknown or missing
native wheel observation invalidates the measurement. The independent collision
check still requires zero native crash events. A batch must keep time spread
under 0.08 s and entry speed spread under 0.10 m/s.

Both builds accepted four asphalt contacts at lateral offset 3.2 m, where
the former padded hull reached grass. At 3.3 m, the two right wheels reported
grass while the centre remained over asphalt. A slightly rotated edge pose
with just one wheel on grass was also rejected in each build.

| Build | Valid runs | Simulation time | Entry speed |
|---|---:|---:|---:|
| 1.0 | 3 | 8.362–8.365 s | 8.377–8.383 m/s |
| 1.2 | 3 | 8.362–8.364 s | 8.377–8.385 m/s |

## Multi-vehicle runs

The controller measures wheelbase and track from the selected car's native
wheel frames once per run. Wheelbase and speed set the preview distance. The
current native steering limit maps the requested curvature to the input.
Both lab drivers require measured geometry. The speed envelope still uses
the provisional shared grip and braking limits.

In the countryside fixture, select native catalogue names and a common staged
velocity. The fixture spawns one requested car at a time and restores the
original car after the batch. The measurement records actual speed at the
timing line, which varies slightly with the car even after matched staging.

```bat
python tests/game/asphalt_sector.py --car "Falconer Yellowcar" --car "Bolt-Thrower"
python tests/game/asphalt_sector.py --car "Falconer Yellowcar" --car "Bolt-Thrower" --entry-speed 13.5 --speed-limit 14 --repeats 2
```

| Car | Wheelbase / track | Staged speed | Measured entry | Simulation time | Clean runs |
|---|---:|---:|---:|---:|---:|
| Falconer Yellowcar (`taxi00.i3d`) | 3.30 / 1.59 m | 9 m/s | 32.18 km/h | 8.369–8.483 s | 6 |
| Bolt-Thrower (`thunderbird00.i3d`) | 3.23 / 1.78 m | 9 m/s | 31.81 km/h | 8.523–8.529 s | 6 |
| Falconer Yellowcar | 3.30 / 1.59 m | 13.5 m/s | 48.44 km/h | 5.963–5.969 s | 4 |
| Bolt-Thrower | 3.23 / 1.78 m | 13.5 m/s | 48.18 km/h | 5.991–5.994 s | 4 |

Each range pools both game builds. The faster trials have a different entry
state from the baseline. Their clean completion establishes a higher-speed
reference for those cars on this curve.

For limit testing, both the measurement and the video tools accept repeated
`--trial CAR ENTRY CAP GRIP OFFSET GEAR` arguments. Entry and cap are in m/s. Grip
is the controller's lateral acceleration budget in m/s². Offset is a signed
distance in metres from the reference line, positive to the right. The offset
changes the staging position and steering reference. The timing lines and
the native wheel-contact checks remain fixed across all trials. Gear zero
keeps the current transmission mode. A positive gear uses the native manual
controls to select a fixed gear and restores the original mode after the trial.
Increasing entry speed or the controller's grip budget can make a trial slower if it
causes a correction or greater braking later in the sector.

The quickest repeatable trials found used the settings below. Each was
repeated in both game builds. The taxi with a 28 m/s staging speed, a lateral
budget of 8 m/s² and a −0.7 m offset touched grass near 40 m in both builds.
The Bolt-Thrower at 38 m/s staging took 2.588 s and touched grass at 39 m/s
with that same 10 m/s² budget and −1.25 m offset in the 1.2 sweep.

| Car | Measured entry | Cap | Lateral budget | Offset | Gear | Sector |
|---|---:|---:|---:|---:|---|---:|
| Falconer Yellowcar | 93.49 km/h | 26.5 m/s | 7.5 m/s² | 0 m | 3 | 3.153–3.154 s |
| Bolt-Thrower | 122.09 km/h | 34.5 m/s | 11 m/s² | −0.9 m | Auto | 2.543–2.545 s |

```bat
python tests/game/asphalt_sector.py --repeats 3 --trial "Falconer Yellowcar" 26 26.5 7.5 0 3 --trial "Bolt-Thrower" 34 34.5 11 -0.9 0
```

## Standing-start approach

`--driven-trial CAR CAP GRIP OFFSET` adds the 168.48 m uphill approach. The
car starts at rest in first gear at XZ `(-1500.187, 958.780)`. From release
until the result, the controller uses the game's steering, accelerator,
brake and gear actions. The fixed sector timing lines and the measured
wheel-contact checks apply as before. The moving approach also requires
valid native wheel observations and zero grass contacts.

The shift policy reads the current car's native engine limit. It upshifts
above 91% of that limit under throttle and downshifts below 48% when strong
acceleration is requested. It spaces shift requests by at least 0.85 s.
Results include the observed gear sequence, entry gear and departure speed.
The fixture restores the prior transmission mode at the end of each trial.

Both builds passed 105 approach rays, 507 sector rays and three clean runs
per car. The approach rises 8.63 m. Initial speed was under 0.01 m/s in
every run. The ranges below pool both builds.

| Car | Approach | Entry speed | Observed gears | Sector |
|---|---:|---:|---|---:|
| Falconer Yellowcar | 13.98–14.21 s | 66.57–66.85 km/h | 1 → 2 → 3 | 3.776–3.790 s |
| Bolt-Thrower | 10.38–10.42 s | 101.26–101.58 km/h | 1 → 2 → 3 → 2 | 2.667–2.670 s |

```bat
python tests/game/asphalt_sector.py --repeats 3 --driven-trial "Falconer Yellowcar" 26.5 7.5 0 --driven-trial "Bolt-Thrower" 34.5 11 -0.9
```

A separate opponent still needs a per-car control owner and passing logic.

## Racing lines and steering preview

`--racing-trial CAR CAP GRIP OFFSET ENTRY APEX EXIT AT PREVIEW` runs the
standing-start fixture with a variable lateral reference. `OFFSET` is the
initial approach offset. `ENTRY`, `APEX` and `EXIT` are offsets from the road
reference in metres, positive to the right. The approach blends towards the
entry offset before the timing gate. `AT` is the apex station as a fraction of
the measured sector. Quintic interpolation joins the offsets with continuous
slope and curvature. `PREVIEW` scales the steering look-ahead derived from
the car's geometry and current speed.

The same native wheel-contact checks apply to every profile. Compare both
sector and departure-to-finish time. The results report minimum sector speed
and the observed innermost position relative to the road reference. The
overhead camera marks that observed position on the driven path.

The reference and its parameters are selected before release. On every
control update, the controller projects the car's current position onto the
reference, aims the steering ahead and recomputes the target speed from
upcoming curvature. It applies accelerator or brake from current speed and
selects gears from live RPM and throttle demand. The fixture sleeps 45 ms
between updates and bridge calls add to that interval. The reference itself
stays fixed throughout a run.

The surveyed bend turns right. An inward reference through the middle of
the sector and shorter steering preview worked better here than the early
and late profiles with larger lateral transitions. The tuned profiles leave
the start coordinates and shift policy unchanged for each vehicle.

The two validation runs per car and build had no grass contacts or collisions.
Values below are medians across both builds, comparing the preceding
standing-start baseline with the tuned profiles.

| Car | Baseline sector | Tuned sector | Baseline total | Tuned total | Innermost station | Tuned exit |
|---|---:|---:|---:|---:|---:|---:|
| Falconer Yellowcar | 3.784 s | 3.690 s | 17.885 s | 17.772 s | 38.55 m | 75.76 km/h |
| Bolt-Thrower | 2.668 s | 2.477 s | 13.063 s | 12.883 s | 38.65 m | 111.49 km/h |

```bat
python tests/game/asphalt_sector.py --repeats 2 --racing-trial "Falconer Yellowcar" 26.5 9.5 0 1.4 2.4 2.1 0.52 0.66 --racing-trial "Bolt-Thrower" 36 15 -0.9 0.6 1.7 1.4 0.53 0.75
```

## Live trajectory selection

`--adaptive-trial CAR` eliminates the per-car entry, apex and exit inputs.
The planner builds the entire contiguous asphalt strip from the native
collision triangles and measures the current vehicle's individual wheel
positions. It generates lateral routes over the available strip, checks
all projected wheel positions at 0.5 m intervals and refines the apex
offset by bisection when a wheel limits the path. The geometric feasibility
threshold is 0.001 m. This is a model threshold, with actual legality decided
by the native contact solver. The model uses wheel centres and sampled poses.

Every 250 ms the planner scores the remaining routes with the current
position, heading and speed. It learns acceleration from the previous
throttle response, bounds steering by the car's native steering limit and
reduces the lateral budget when the measured velocity departs from its
heading. The time forecast uses braking reachability, combined longitudinal
and lateral demand, and the predicted cost of fast corrections near an edge.
The shortlist is then rolled forward for 1.6 s from the measured pose using
the same look-ahead target, steering law, speed envelope, pedal commands and
gear policy as the driver. Speed and RPM advance at each 0.1 s step. The
powertrain estimates drive response by gear, pedal and brake lag, a torque
interruption on shifts and the local grade from collision triangle heights.
It starts with the measured acceleration, wheel angle, yaw rate and
sideslip. Sideslip remains fixed in the short prediction. Its tested
future-slip approximation made transverse errors worse. The steering
model estimates yaw gain from the car's observed response. A
lookup line can score well geometrically and still be removed from the
shortlist when simulated wheel motion crosses an edge. If every forecast
crosses an edge, the driver chooses the smallest penalized violation and the
independent boundary controller remains active. Each selected path also
runs a constant-speed forecast from the same measured anchor for comparison.
The native audit matches the six float32 position and velocity values to a
unique physics tick and evaluates elapsed time from native step durations.
It reports missed or ambiguous anchors, along-track and transverse error
by horizon, the worst signed lateral trace, speed and RPM errors, gear
mismatches, and evidence of intervening
line changes. Errors after a line change remain visible. The unchanged-line
subset is reported separately, and uncertainty in anchor coverage is explicit.
Run `python tests/test_race_planner.py` for the offline steering, finish,
trace alignment and drivetrain regressions.
The full-drive live forecast also estimates future driver inputs. To
isolate vehicle-model drift, run the native replay with `--audit-model`.
The `fixed_command_model` receipt uses the same steering, pedals and
manual shift edges as the native replay, from release to the end of the
trace, without feeding back measured poses or velocities.
The rollout keeps the scalar steering angle and the angle used by the tyre
forces as distinct states. The latter follows the preceding wheel solve.
A consecutive native observation supplies the previous scalar angle for
the initial cache. When that sample is unavailable, the current angle is
used as the initial estimate.

```bat
python tests/game/replay_asphalt.py --car Bolt-Thrower --audit-model
```

Add `--contact-model` to compare a per-wheel rollout on a recorded
powered dry-asphalt Bolt schedule with manual gears and 16 ms ticks.
The runner allows one powered tick after restore to let the game sample
the first roughness phase. It snapshots the wheel and chassis state
separately for each trial. Both forecasts derive loads and directions
from their own pose and receive the scheduled commands. The primary
forecast advances each sampled roughness phase, then uses zero expected
offset after the first unknown draw per wheel. The baseline holds the
initial offsets. The forecasts use native static triangle planes when
the bridge supplies them and carry the supporting plane and movement
accumulator at low speed. The primary-input steering rate uses the
native update interval in seconds, including the delay before contact
directions see the new angle. The two native trials can receive
different roughness draws.

The contact model observes the body rotation mode from `fps_unlock`.
The small-angle decision on the steered wheel frames uses their
normalized float32 quaternions in either body rotation mode.
The powered Bolt forecasts use the game's float32 world-pivot step for
body pose, each build's inertia transform, and the resulting native
frame for wheel rays and spring length. The offline fixed-input
comparison supplies both models with the same known wheel stream.
With native launch and shift clutch arithmetic and the collision ray's
normalization order, the powered Bolt model matches all 832 positions
and four wheel tracks per run in the fresh paired comparison in both
builds. These runs share the known future wheel draws between model
and game. Ordinary forecasts have the current roughness phase and
lose that information at each new draw.

The offline next-tick check matches the native wheel and body motion
when restarted from the current contact state. A new draw in the
tested step affects later steps. The check takes its current state from
the verified known-stream replay.

The live check reinstates the actual current state through
`car.contact_state` before each fixed 16 ms step. With the validated
asphalt schedule and body rotation mode, the next-step wheel contacts
and planar body position match throughout both runs. The game stays
paused between requests. This is a forecast test with a fixed input
schedule. Bridge latency is measured separately from physics time.

The continuous lab driver uses `car.contact_stream` to observe the
occupied car after each mission tick. It publishes a correction for
the corresponding next input boundary through `input.replay` with
`contact_steering`. Replay keeps the scheduled pedals and gear
requests and uses the scheduled steering when the client misses its
boundary. The comparison reports actual applied commands, covered
prediction error, tracking error and native wall-clock spacing.

```bat
python tests/game/replay_asphalt.py --car Bolt-Thrower --schedule build/asphalt-replay-g32xiqk5 --audit-model --contact-model --video
```

The `contact_model` receipt scores each native trial and stores its four
primary forecast wheel paths. It includes the initial phase and the
first predicted unknown draw tick per wheel, plus the baseline score.
The chase video draws the measured wheel tracks, asphalt boundaries
and the remaining forecast through the final tick. An inset shows
the complete route and the current position even when bends leave
the chase view. In live feedback comparisons the displayed full
forecast is the rollout calculated at departure. The numerical
receipt also retains the short predictions made during the drive.
The live adaptive planner uses the reduced two-axle rollout.

Add `--roughness-ensemble` to compare the full-drive point forecast with
the zero-unknown-roughness baseline. Both forecasts start from the same
snapshot and receive the same accelerator, manual gear and steering
commands. The ensemble propagates 16 synthetic dry-asphalt wheel
streams independently. It preserves the observed phase and samples
native material-1 distances and signed offsets at each expiration.
The video and receipt show the coordinate-wise median body and wheel
paths. A median can combine coordinates from several trajectories.
The lab model uses independent synthetic streams per wheel and makes
no claim about the next draw of the game's shared generator. Running
the full ensemble is an offline calculation for a fixed schedule.

The controlled last-upshift comparison accepts a second fixed schedule
with one gear request moved by a tick. Its original and alternative
forecasts start from the equivalent release state and share the known
lab wheel stream. A late steering fit uses the full powered rollout
to compensate for the sideways motion created by the schedule change.
This fit is tied to the tested route and phase. Its native validation
measures elapsed time at the same finish gate and lateral separation
at each matched tick.

The control loop extrapolates wheel motion and closing speed between plans.
It corrects the steering and brakes when projected clearance disappears.
The native wheel observer still rejects any measured grass contact. The
benchmark reports route changes, planning time and estimated clearances.

```bat
python tests/game/asphalt_sector.py --repeats 2 --adaptive-trial "Falconer Yellowcar" --adaptive-trial "Bolt-Thrower"
```

The planner requires NumPy. Its candidates and prediction model bound the
time search to a finite set. A 1 mm planning envelope is separate from the
accuracy of a driven wheel contact inferred from sampled body poses.

Before adding the steering rollout, the native tests tried 294 viable candidates for the
taxi and 297 for the Bolt-Thrower, changing paths 12–16 times per pass. Each
car's live plan visited apex stations between 19.35 m and 55.08 m. The taxi
took 3.708–3.726 s and the Bolt-Thrower took 2.475–2.479 s. Both crossed with
zero native grass contacts and no collisions in both builds. Selected driven
wheel poses remained well inside the 1 mm modeled limit in those runs.

The earlier constant-speed closed-loop rollout passed four native trials, one per model and build.
The audit paired all 198 moving forecast anchors with a unique native tick.
At 0.5 s, the same-line p95 transverse error was 0.117–0.135 m for the taxi
and 0.202–0.252 m for the Bolt-Thrower. Same-line longitudinal p95 for the
Bolt-Thrower remained 0.858–0.865 m with the constant-speed short rollout.
The largest errors across all 0.5 s observations were 0.434 m transverse and
0.881 m longitudinal. This establishes an error baseline for later models.
It does not establish millimetre-level wheel control.

The coupled rollout matched all 202 moving anchors across four clean runs.
At 0.5 s, longitudinal p95 fell from 0.339–0.344 m to 0.148–0.149 m for the
taxi and from 0.857–0.879 m to 0.323–0.391 m for Bolt-Thrower. Both comparisons
use the same live path and state for both forecasts. Transverse p95 remained
close to the constant-speed result. RPM p95 remained 950–972 for the taxi and
1461–1837 for Bolt-Thrower. The model also mispredicted the discrete gear on
9 of 114 taxi observations and 21 of 80 Bolt-Thrower observations. The native
shift and clutch response remains a source of forecast error.

## Video of a sector measurement

Use the recorder for comparisons to show to the owner. It runs the same
measurement and wheel-contact checks, takes native game frames and overlays
speed, gear, pedal commands and the result for each pass. The steering panel
shows the actual native front-wheel angle in degrees and a separate marker for
the controller's requested steering on the same left-right scale. By default
it uses the game's own chase camera. The recorder starts the clip at the
measured sector after a standing-start approach. `--include-approach` shows
the standing start and overlays road boundaries along the entire run.
Cyan and teal traces show
each wheel's native ground points, with gaps where the solver reports no
decoded contact. Purple lines show both asphalt edges from
cross-sections of the native collision mesh. The adaptive forecast draws
four dashed orange wheel footprints over the next 1.6 s using the modelled
body heading and measured wheel layout. Edge and forecast heights come from
the surface triangles so that the drawing follows the approach's grade.
The captured world's camera is
carried with each screenshot and used to project the three overlays.
Wheel strokes behind the car's approximate volume are hidden in chase
view. The audit compares the planar
predictions with the last native wheel solve at each matching tick. The
overlay also gives the predicted speed, RPM and gear after 0.5 s, and
shows selected and effective gear separately during a native transition.

Adaptive tests verify native manual mode and settle the car under braking
before saving. The default starts native time once and runs the whole drive
continuously. The expensive search runs before departure. During the drive
the controller tracks the chosen line, sends updated input before calculating
the next prediction, and reads trace samples in bounded batches from memory.
`input.drive_exchange` returns a synchronized car snapshot, including clutch,
and its completed mission step in the same bridge pump that queues the next
command. The controller waits for at least one completed step after the
observation before issuing that command. At the usual 62.5 FPS, one step is
16 ms. Each forecast holds the previous input for the measured wait, then
applies the new steering, pedals and any shift request for the next nominal
step. Any shift edge queued with the observation is applied once during the
old-input phase. The forecast worker and trace collection run alongside the input loop.
Receipts report simulation time versus wall time, Present cadence, command
intervals and the observation age in both ticks and milliseconds. A
counterfactual forecast on the same traces applies the new input immediately
to isolate its effect on accuracy. `--stepped` restores the reproducible four-tick
control batches for offline model comparisons.
A continuous trial sends steering through the secondary analog slots. The
controller inverts the current native curve on the requested physical angle,
after any edge correction. The rollout applies the curve once for explicitly
held input and uses physical angles for its future tracking commands. The
keyboard binding used by stepped replay bypasses the curve and rate-limits
the wheels. `--steering-linearity 0.5` runs native signed-angle probes and
sets the curve on the spawned trial car. It leaves the saved game settings alone.
A safe incumbent line is kept when the predicted advantage of switching
is smaller than one control interval. Each rollout starts from the measured
steering angle, yaw rate, sideslip, RPM, effective gear and clutch state.
It uses the car's native speed-dependent steering lock, steering rates,
gear ratios, clutch rates and engine torque curve. Lateral tyre response
for Falconer Yellowcar and Bolt-Thrower is fitted from native traces and
integrated using the measured distance from the body origin to each axle.
Bolt's effective lateral and yaw gains vary with speed, interpolating between
calibrated dry-asphalt gains at 10 and 30 m/s. The tyre response includes the
native contact-speed multiplier below 1 m/s of transverse slip and the dry
asphalt full-grip threshold. Bolt's two-axle forecast averages the differing
front-wheel directions using the native steering split. The pose model filters recent
course-rate and yaw-acceleration residuals and decays their contribution over
the forecast. It advances course and angular velocity from the tyre impulse,
then moves the mass centre with the resulting velocity at the end of each
substep. The Bolt rollout converts that motion to the body origin using the
native pivot and a pitch and roll model initialised from the latest body axes
and angular velocity. The model uses road crossfall, axle grade and predicted
accelerations. For Bolt it composes the three body-axis rotations at native
single precision, applies them to the axes, and retains angular velocity even
on ticks where the stock LS3D matrix stays at identity. If the active
`fps_unlock` rotation fix preserves small turns, the forecast preserves them as
well. The audit substitutes measured speed, yaw and body-origin offset
while retaining the explicit forecast sideslip. A separate reference uses
the full measured planar velocity, vehicle timestep and body axes. That comparison
measures the residual after reconstructing native position from measured state.
The `realtime.full_drive` audit also runs the selected line once from
release without live corrections, and compares the car and wheel positions
at the native mission timestamps through the end of the drive. The
measured-state reference for the same drive integrates without re-anchoring
after the first trace sample.
After the measured input phases, the
rollout approximates future steering and pedals with
commands held for 64 ms. It checks the manual shift policy at each 16 ms
integration step. The runtime reads no future samples. Longitudinal
acceleration uses clutch-limited wheel torque, wheel radius, mass, frontal
drag and the stock tyres' rolling coefficients. The short-lived correction
filters measured minus expected acceleration so that a previous torque
state is not carried across a shift. The standing-start rollout models
the half-moment clutch phase and the subsequent increase in coupling
across the native synchronous-RPM band. It applies wheel torque with the
pre-impulse RPM and clutch, then updates RPM and gear engagement using the
post-impulse speed. Drivetrain speed and its audit use the
full velocity magnitude. Planar travel projects that speed onto the slope.
At high lateral slip the model accounts for the longitudinal component of
front/rear tyre resistance. Steering gain adapts according to elapsed
simulation time. The four wheel paths still use planar
offsets from the body.

The Direct3D 9 stream separates GPU resolves, CPU readback and worker-thread
file writes. Adaptive clips capture at native tick cadence and export at
62.5 FPS. Live comparisons use wall timestamps and preserve the elapsed
time. Stepped comparisons use simulation timestamps and skip gaps between
control batches. Capture cadence and Present intervals are recorded separately.

```bat
python tests/game/record_asphalt_sector.py --game 1.0 --game 1.2 --view chase --adaptive-trial "Falconer Yellowcar" --adaptive-trial "Bolt-Thrower"
```

The recorder uses the configured labs, Pillow and FFmpeg on `PATH`. An already
running lab must be in Countryside Freeride at 1280×720. The script can start
its own lab session when needed. Temporary captures are cleaned up and the
single `build/sector-measurement.mp4` is replaced after FFmpeg decodes the
new video successfully. Each recording retains its numerical receipts in
`build/sector-video-evidence-*/runs.json`.

## Offline search over driver controls

`race-rollout action-search SCENE` evaluates populations on the standalone
four-wheel Rust rollout. Each member changes gas, clutch, steering or a
forward gear request independently. The model advances suspension and
per-wheel loads, body translation and rotation, slip-dependent tyre
forces, the primary pedal's coupling cap and the stock automatic launch
and shift states. It rejects excessive lateral departure or loss of road
support and times an interpolated crossing of a 24 m finish plane. The
release model approximates the native state transitions and does not
cover neutral or reverse. Brake controls require a scene with native
calibration. Scenes without that calibration retain the original
gas, clutch, steering and forward-gear search.

Use an existing Bolt scene exported by `tests/game/export_rust_rollout.py`.
This command runs without launching Mafia. Add `--validate` to submit the
baseline and the shortlist to two native holdouts and record the faster
control sequence if it reproduces the result. The short clip goes to
`build/bolt-start-diagnostic.mp4` so it cannot replace the full-route video.

```bat
python tests/game/bolt_native_search.py build/action-search.json --scene build/rust-standalone-validation/1.2-993749.json
```

The native trace reports measured axle and lateral load shares and body
sideslip. The chase recording follows the tested car and shows its
throttle, service brake, steering command and front-wheel angle, clutch
pedal and coupling, handbrake command and application, and both gear
states. This 1.2 benchmark validates standing starts. It does not certify
a drift or a full-sector control policy.

### Full-route brake and handbrake comparison

`bolt_fleet.py --brake-reference TRACE` exports a reference winner’s native
pose, powertrain and contact state, measured commands, brake calibration
and exact route plan. Use it with `--sport --from-result` and the surveyed
route. The offline stage accepts that trace and a standalone Bolt scene.

```bat
python tests/game/search_bolt_braking.py build/brake-plans.json --reference build/brake-reference.json --survey build/bolt-long-route.json --scene build/rust-standalone-validation/1.2-993749.json --recording build/bolt-full-route-control-bars-01.json
```

The Rust rollout models individual brake force, suspension load, sliding
tyre forces and the rear handbrake ramp on native asphalt triangles. Its
steering reuses the live Rust feedback law. Starting from recorded braking
approaches, Rust tests shifted pedal sequences and arbitrary local gas,
brake and handbrake edits. Candidate exits must retain road support and
meet lateral position, speed and heading bounds. A brake or handbrake
command beyond the scored exit is excluded from the nominated plan.
Each search includes a service-only pass. The initial model is for
1.2 Bolt forward motion on dry asphalt, with moving entry checkpoints.

`bolt_fleet.py --action-plans PATH` applies the nominated commands over
the stored line’s live steering and gear selection. A set of candidate
lanes shares the same native wheel seed, with further groups using other
seeds. Only this full-route validation establishes a time gain. The
reference profile remains in effect for driving beyond the edited spans.

Track the stock input mode during calibration. The secondary brake path
applies the requested value immediately. The secondary clutch path sets
the mechanical coupling limit immediately, and secondary steering uses
the inverse native analog response for the desired wheel angle. The live
reference speed controller maintains its calibrated brake buildup outside
optimized spans. Inside them the offline plan can choose any direct pedal
level, repeated pulses and partial loads, independent clutch and lateral
steering trims. A native shift is still selected by the live gear forecast.

The calibrated 1.2 scene reads the configured gear threshold for the
preliminary drive cap and the dry asphalt grip factor after wheel
lock. The final tyre ellipse still limits the combined tyre force.
Fleet receipts also record `rollout_body`, read from the restored
Bolt at the start of the trial. Audits and new search exports use
that centre of mass, inverse inertia and mass when present. The
fixture compares an exported preview's body against the restored
car before running the comparison. For older receipts without these
fields, pass a scene calibrated for that fixture.

`audit_bolt_braking.py` restores the measured state before each 16 ms
step and compares predicted acceleration, steering and wheel loads against
the next native sample. Pass `--captured-wheel-stream` to restore the four
native wheel PRNG states at every reset. The default audit uses the
scene's fixed stream. With `--reanchor-ticks N`, the audit holds the
recorded input sequence for N ticks and reports accumulated position
and velocity errors before the next reset. For diagnosis, `--anchor`
can restore just `wheel_roughness`, `wheel_contacts` or `body_pose`
between full resets. The two wheel anchors require the captured stream.
These variants measure error with access to the recorded subsystem.
A failed witness can be audited
through first grass contact, with its last stream reconstructed from the
preceding dry sample. Open-loop search restores the four verified dry
roughness streams at each checkpoint. `search_bolt_braking.py --full-route`
evaluates overlapping windows over the surveyed road at several scales.
It ranks progress by the fraction along the route and rejects loss of road
support using the surveyed asphalt. Whole-window throttle, coasting and
brake endpoints compete with partial and short inputs everywhere. For
native replay, edits are tied to spatial progress so time gained earlier
in the route does not move a later command away from its turn.
Fleet receipts store whether the live game keeps small quaternion
rotations. Both the audit and route search use that setting. For older
receipts that lack it, they use the supplied scene's rotation mode.
An exported spatial winner retains its exact input plan and steering
trims. A new search uses these trims in its baseline and overlays only
the selected new spans. For older receipts, provide the corresponding
`--incumbent-manifest`.

`--line-search` adds a lateral target bias across the measured wheel-safe
corridor. Rust varies it over several adjacent control blocks with a
smooth envelope and models the resulting steering, loads and trajectory
alongside pedal and steering inputs. The normalized bias selects a
fraction of the room from the reference target to either asphalt edge.

`--evaluate-manifest` runs each spatial policy continuously from the
moving release checkpoint through the native timing lines. It uses the
same resampled finish index as the live controller and applies the
measured secondary clutch response to the coupling limit. Add
`--holdout-streams` to replay the three wheel streams used by the lab
and `--screen-windows` to evaluate each single edit over the entire
course. `--refine-beam` combines non-overlapping edits in Rust and ranks
clean combinations by worst-case time. A failed rollout stays visible
in the receipt. The search can keep it as a parent so another edit can
repair the failing section. These rankings still need paired native
validation. The default rollout starts after the launch reaches 1 m/s.
`--include-launch` starts at release when the native clutch rearm
calibration is present. Older receipts can start at the first captured
automatic clutch engagement. `--alternate-release` lets the Rust
refinement rank candidates across additional recorded release poses
with the same road, plant and wheel streams.

With `--refine-beam --include-launch`, `--checkpoint-gate N` starts
each witness at its first recorded tick after the same one-based
timing line. Refinement restores each witness's own wheel stream
state and evaluates the route to the finish. It excludes candidate
windows that begin before any captured entry. The saved plans still
include the original full-route prefix and timed launch for native
validation. The receipt records the entry ticks and maps the retained
window indices back to the original candidate list.

`--short-preview FIRST LAST STRIDE HORIZON --preview-actions FILE`
uses the first policy in an evaluated manifest and starts a short
Rust rollout at each sampled native tick. The actions file lists
alternative line bias, steering, lift, brake, clutch and handbrake
commands. Its first object is empty and replays the incumbent.
Rust compares predicted progress among alternatives that keep all
four wheel contacts within the surveyed corridor. The receipt
includes predicted asphalt loss, minimum clearance, the selected
action and baseline and batch timings. It records observed grass
contact separately for validation. The benchmark uses saved states
and the recorded wheel PRNG.
The preview's road index reduces the triangles tested by each wheel
ray and keeps their original evaluation order. Use
`--linear-preview-ray-scan` to compare against the exhaustive scan.
`--preview-recover-only` runs the incumbent first and screens the
other actions only when it predicts asphalt loss or negative wheel
clearance.

`--save-preview-model FILE` exports the same physical scene, route
policy and action list for the 1.2 fixture. Pass it to
`bolt_fleet.py --preview-model FILE`. The action manifest's
`preview_modes` list sets one mode per policy: 0 disables the
preview, 1 measures it without applying actions, and 2 applies a
selected action. Actions with a positive `hold_ticks` simulate that
many ticks of intervention followed by the base policy. In active
mode the fixture commits to the same number of ticks before clearing
the action and resuming periodic evaluations. A missing or zero
duration preserves the constant forecast and next-update hold.
The fixture can evaluate up to 16 distinct entries in the exported
`plans` list against one shared scene and action set. Its optional
`steering_transitions` list gives each entry its own transition.
When omitted, `steering_transition` applies to every entry. Each
enabled car must exactly match an exported plan and transition.
The receipt gives the zero-based `previews[lane].policy` index.

Updates occur within the exported progress range and are staggered
across fleet lanes by the `--preview-every` interval. The receipt
logs the exact driver memory and wheel stream used by each forecast.
Replay those observations with
`--native-preview-memory --preview-recover-only` in the short preview
audit to compare the application's x86 results with the offline tool.
The first twelve warnings per lane also include the 171 native
vehicle words and four wheel spin ramps. Bounded recovery compares
the first tick of negative surveyed clearance or disallowed material.
An interim action must extend the legal interval beyond the hold and
the next scheduled check. Full-horizon actions still require legal
wheel contacts and nonnegative surveyed clearance throughout.

Set `adaptive_search: true` in the preview model to enable the
experimental Rust worker. It searches from a native snapshot at the
configured cadence, with at most one request waiting behind the
running search. It tries short combinations of lateral line offset,
gas, service brake, clutch and handbrake alongside the configured
actions. Each car polls its own result on the following physics ticks.
The worker checks its three strongest candidates over 160 ticks
after a first pass of up to 64 ticks. It compares the continuation
after releasing each correction and demands a wheel clearance
reserve. A result expires after 250 ms or 1.5 route stations of
travel. Rust repeats the short comparison from the current native
snapshot before accepting the proposal. The receipt records an
accepted adaptive action as `selected: 16` and includes its control
deltas and hold. Mode 1 observes it and mode 2 applies it. The preview
uses the supplied surveyed geometry and base policy.

Use `--diagnostic-video` with a separate `--video-output` for
comparisons where a test variant may be rejected. The followed car
must still win on asphalt. The normal fleet recording and tuning
reference require every car to finish cleanly.

Use `--window-ticks FIRST LAST` to screen overlapping local windows
around an observed incident. `--finalists-per-window` retains distinct
Rust proposals from the same window for full-route validation. For
refinement, `--paired-reference MANIFEST` times the manifest's first
policy on the same release states and wheel streams as each candidate.
Clean candidates rank by their smallest paired gain, then worst finish
time. A pair with a missing finish has no time gain, and candidate
failures still rank behind clean candidates across the full ensemble.

For unsupervised refinement, call `race-rollout route-improve SCENE`
with the normal route rollout JSON, one starting plan (`plans: [[]]`
for a cold start), `wheel_streams`, `rounds`, `beam` and `depth`.
Rust identifies intervals from the incumbent's physical trace,
generates pedal, clutch, handbrake, steering and line-offset edits,
and checks both individual changes and compatible combinations.
For large automatic batches, Rust screens on the first release
and confirms the shortlist on all remaining releases. Every
accepted clean round must improve every matched release.
The output includes the incumbent, the accepted plan if one was
found, and cumulative search time for each round. A round without
an accepted change ends the search. `route-refine` also supports
`automatic_windows: true` for a single round without supplied windows.

The general automatic driving windows use two fixed clutch combinations
and one fixed handbrake combination, each tied to incumbent pedal
or edge-correction intervals. The shortlist groups candidates by
gear and stability edits, so a clutch or handbrake candidate can
be eliminated on the first release before the other releases are
simulated. The corner pass varies line, speed and steering with
incumbent or full-throttle controls. It generates no new clutch
or handbrake pulses.

For a full cold search, call `race-rollout route-cold SCENE`.
Supply a calibrated stationary scene and a JSON request with
`geometry` (the raw `fleet-profile` survey), `gates` (an early
launch marker and a finish marker), `shift_model`, `max_ticks`,
`wheel_streams`, `rounds`, `beam` and `depth`. Rust builds its
own tracking line and speed limits and searches the clutch
launch, overlapping speed and line changes, compound entry
and exit pedal schedules, and native-legal downshift requests.
After line and speed tuning, a dedicated Rust pass searches
clutch pulses around gear changes and brake release, and handbrake
pulses around brake entry. It tries different starts, durations,
pedal levels, and steering adjustments, including combined inputs.
Each family keeps its own first-release shortlist. The remaining
candidates also compete against the same maneuver with one or both
inputs removed. An accepted edit must improve every calibrated
release, and the fastest worst-case finish wins. The receipt's
`moving_controls` gives the candidate counts and accepted edits.
The optional `starts` value from one to four sets how many
distinct clean geometric seeds receive full refinement.
Corner search is enabled by default. It identifies sectors
from the rollout, varies independent line and speed knots,
and tests steering corrections coupled with the entry and
exit controls. Use `corner_search: false` to compare the old
solver. `route-corners` runs that stage on a saved model plan.
Use `additional_releases` for independently measured stationary
release states, paired with their wheel streams. The solver
screens profile, launch, line, speed and control candidates
against the full release set before accepting them.
The receipt contains the chosen road, asphalt edges, launch
and control plan, the modeled finishes and the elapsed
computation time. Drive that receipt with
`bolt_fleet.py NATIVE_REPORT --sport --long-route SURVEY --cold-result RECEIPT`.
For a temperature field, call `race-rollout route-cold-field SCENE`
with the usual request under `route`, two to sixteen increasing
`temperatures` beginning at zero, a numeric `seed`, and the number of
`proposals` per heated entrant. The deterministic cold solve is shared
and enters as T=0. Heated entrants vary the line and speed schedule
while retaining the cold launch and control edits. They can temporarily
accept a slower first-release finish, with probability decreasing over
the proposal budget. Finalists must finish on every calibrated release.
The contender seeds are sequential from the supplied seed, and worker
completion order does not influence their scores or rank. Optional
`workers` caps parallel contenders within the detected CPU capacity.
Pass the resulting field receipt to `--cold-result` with a matching
fleet size. Each car uses its own profile on the same 16 ms game clock.
For a video, the runner qualifies the cars in the same session and
restages the saved release before recording with the winner's stock
camera and `--planned-request`. The game HUD shows the camera car's T.
It uses zero draft speed, line and gear offsets.
For the wheel overlay, give `--future-path` the measured
winner's witness and `--overlay-scene` its contact calibration.
`--record-attempt` accepts a single cold-search car and a separate
video output. It retains the clip even when the attempt misses
its finish. The normal fleet and canonical-video checks still apply.

`--shift-window START EARLIEST LATEST END FROM TO` uses four
observed ticks to set the spatial window and request interval.
Use it once or twice with `--evaluate-manifest --include-launch`
and tune `--shift-samples` for the grid. Rust tests one or both
shift points against the full route. The schedule holds the source
gear until the request phase and returns to the live forecast at
the end of the window. The native redline eligibility check uses
live engine speed and the effective ratio, and requests wait while
a shift is engaging. This schedule leaves the existing pedals and
steering policy in place. Slot nine of a spatial edit holds an
optional gear target. `0` holds the selected gear, and `null` uses
automatic selection. Gas `-1` in a gear-only edit delegates the
other controls to the live controller. Pedal refinements preserve
the scheduled gear across overlapping edits.

Pass one or more retained scans as repeated `--shift-candidates MANIFEST`
arguments during `--refine-beam` to search joint policies. A shift window may overlap
line and pedal edits. Edits that both change the same controls at
the same progress are alternatives. The Rust beam retains separate
frontiers with and without gear changes, so a gear schedule can pair
with a correction even when it scores poorly alone.

Repeat `--blend-window INDEX DIVISIONS` in a refinement to let Rust try
intermediate strengths of a search window. The incumbent and full edit
stay in the comparison. The intermediate variants blend the four
analog controls and the line bias where both plans explicitly control
them. Handbrake stays discrete. Gear and stability edits retain their
own channels. The receipt identifies the appended window indices and
the division counts used to generate them.

`--steering-transition STRENGTH` evaluates a continuous variant of
spatial steering commands. The strength from zero to one is the
fraction of each interval spent blending near its two ends. Adjacent
intervals share the midpoint of their steering values at the boundary.
An isolated interval tapers to the tracking controller at a gap. This
applies to line bias and steering trim. Native fleet manifests set
`steering_transitions` with one value per policy. The same Rust function
shapes steering in the game and the rollout. Traces keep their
transition setting for subsequent audits. Evaluation preserves each
saved policy's transition unless the command-line strength overrides
it. Shift search and refinement inherit the incumbent's strength and
write it to every generated plan.
The offline window search also inherits the captured transition for
each local simulation. It blends bias from the previous route progress
and trim from the current progress, as the full-route controller does.
An explicit strength applies to both the local search and the saved
plans. Full-route screening still checks the composed result because
local search uses shorter windows and its own control intervals.
During refinement, captures with identical modeled release state and
initial pedal share a single scenario group. The receipt lists
duplicate paths separately from evaluated releases.

`--stability-window FIRST LAST` compares feedback policies over a
spatial window resolved from two recorded ticks. Slot ten of an edit
can carry `onset_deg`, `full_deg`, `steering` and `throttle_cut`.
The body-to-velocity angle controls the blend toward countersteering
and any selected torque reduction. The blend rises smoothly as that
angle grows. `steering: 0` isolates throttle and `throttle_cut: 0`
keeps the commanded gas. Both the offline rollout and the native
fixture use the same Rust function before analog steering conversion.
The candidate angles are search parameters chosen for this experiment.

The `controlled_drift` moving review fits the guide, brake release and
power continuation together. Each proposed guide competes with plain
steering, yaw-aware recovery with zero target slip, and a signed drift
target. The optional `drift` rule in slot ten has `start`, `peak` and
`settle` route phases and parameters `target_deg`, `slip_gain`,
`yaw_seconds` and `wheelbase_m`. The target grows toward the apex and
returns smoothly to zero before the exit. The controller damps the
measured yaw error relative to the signed curvature of the guide.
It shares its steering calculation between Rust, resident CUDA and
the native fixture. The review ranks legal matched replays through
the continuation and reports actual slip and speed at recovery.

A spatial `brake_release` can opt in to contact-limited pressure with
`grip_reserve` in the range (0, 1]. Each 16 ms tick uses the measured
or forecast load, material tyre coefficients, slip and service-brake
force for every loaded wheel. The shared Rust calculation takes the
lowest available pressure across those wheels, retaining a fraction
of lateral capacity based on the slip angle. The result caps the
requested speed-based pressure. Omit the field for the existing law.
The Fair Play fixture reads the contact and material data from the
engine. The resident CUDA rollout uses the same calculation with the
forecast contacts. The direct-downshift review searches onset, line,
pressure and recovery together before rescreening the leading fits on
other measured releases.

Use `--trace-policy INDEX --clearance-audit` with the exact policy from
the native trace. Rust compares left and right wheel clearance at equal
body progress and keeps observations outside the forecast range unmatched.
The rollout trace includes both the applied steering command and the
edge controller's steering and speed corrections. It also includes
the body heading, planar velocity, yaw rate, command progress and line
bias for attribution against native state.
A loaded wheel uses its ground contact. An unloaded wheel uses the hub
projection. These distances use the surveyed corridor and are separate
from the native material flag. `--reference-lane` selects a witness from
`bolt_fleet.py --diagnostic-traces`. For a rejected witness, the audit
ends at its first native grass contact.

`--launch-search` uses elapsed 16 ms ticks for the launch so a policy
can change the clutch while the car is stationary. Rust compares gas
level, initial clutch hold pressure and duration, and the release
pressure and duration. The first timing line screens the grid and a
finer search around the best launch families. The strongest candidates
then run the whole route before native validation.
Fleet manifests store the selected policy alongside the spatial plan.

The paired native runner can set `--deadline` above all finish times in
its reference fleet. `--diagnostic-lanes` and `--diagnostic-traces`
export selected native traces, including failures, for calibration.

`race-rollout route-bound` computes a dual lower bound on distance
through the ordered finite timing lines. It relaxes the route between
those lines and vehicle dynamics. An independently established
`speed_ceiling_m_s` gives a conditional time floor. Supply both
`initial_speed_ceiling_m_s` and `acceleration_ceiling_m_s2` to account
for launch reachability, with or without a separate speed ceiling.
The time bound integrates the optimistic speed envelope from the
release. Observed speed peaks and synchronous gear speeds cannot
certify these inputs.

An optional `witness` object accepts `positions_xz` and
`sample_period_s`. Rust clips each leg of the sampled path at the
interpolated gate crossing and reports its driven and direct chord
distances. The total distance above the relaxation combines possible
changes to crossing positions, curvature and omitted road constraints.
It does not establish a time gain for a legal car.

## In-game race ghost

The opt-in `race_ghost` mod loads the player's car model as a scene prop
without an actor or physics. `tests/game/race_ghost.py` converts a native
replay receipt to world positions and body bases for `race_ghost.start`.
The pose at index zero is the release state. Subsequent poses follow the
mission's elapsed time, so the ghost moves on the same 16 ms clock as the
driven car and stops when that clock pauses. An optional chase camera
frames both cars and a HUD marker identifies the ghost.

`race_ghost.start` takes `model`, `step_ms`, recorded `poses` and `motion`,
and `pose_source: "native_body"`. Each pose is world position followed
by the recorded right, up and forward vectors. Each motion row gives
steering angle, wheel phase and brake lamps. Pass the matching live
car as `geometry_actor` or the seated driver car as `manual_actor`.
The mod checks the model, orientation and wheel motion before starting
and copies native local geometry before binding the four wheels.
Pass `follow_actor` separately to enable the ghost chase camera.
`race_ghost.status` reports the playback index, elapsed mission time and
observed scene pose. `race_ghost.stop` removes the model and its marker and
releases the camera. Mission teardown and mod unload also release ownership.
Pass `wait_for_accelerate: true` to hold pose zero while the mission runs.
Playback advances on the mission tick that first reads the game's bound
Accelerate action above 0.05. A pedal already held when the ghost is armed
must return to neutral once. The status reports `waiting_for_accelerate`.
`race_ghost.play` can release the hold explicitly.

For a manual full-route challenge, launch a fresh 1.2 countryside freeride
and run `python tests/game/drive_fleet_ghost.py <diagnostic-traces.json>`.
The fixture checks the road hash, seats the player in the recorded car model
at the settled release pose, and arms lane zero by default. `--lane` selects
another recorded lane. The player uses the native driving controls and chase
camera. The visual ghost ends at the first native sample at the finish.
Ctrl+R detaches the driver, restores the native saved car state, seats the
driver again, rewinds the ghost, and arms Accelerate. `race_ghost.reset`
invokes the same operation. The HUD keeps grounded-wheel contact from
every native solve in the mission tick. Grass (material 5) shows
`ON GRASS`, then `GRASS CONTACT RECORDED` after leaving it. Other
non-asphalt materials have their own indicator. Restart clears both.

Run `python tests/game/record_manual_ghost.py build/manual-ghost.jsonl`
before releasing the accelerator to record the manual challenge. It appends
native vehicle samples with the wheel-solve grass mask and ghost reset count,
flushes each batch, and marks missing ticks. Ctrl+R does not stop recording.
The default capture window is 20 minutes and `--minutes` sets its length.

Use `tests/game/manual_lap_ghost.py RECORDING SETUP RELEASE_TICK FINISH_TICK`
after restoring the stationary release to replay a manual attempt. The
tool requires contiguous native samples, uses the recorded position,
forward and up, and resamples onto the ghost's 16 ms playback grid.
The mod copies the matching mesh and wheel-hub positions, rotations and
scales from the seated car. The manual recording supplies body motion,
steering and braking. Playback computes wheel phase from recorded
forward speed and the live car's measured wheel radius.

Use `race_ghost.add` while the session is paused at index zero to add
another equal-length trace with the same data and geometry checks.
The complete group advances on the same
mission clock and all models remain free of collisions. Each shift
variant in the comparison clips has a matching numbered HUD marker.
The ghost props do not receive native projected shadows. Pass
`hide_follow: true` to hide the chase target in the main world view
until playback stops.

For the local Bolt comparison, set `BOLT_GHOST` to the historical receipt
folder and `BOLT_SCHEDULE` to the winning commands. The controlled runner
drives the winner twice using the same wheel stream and records only the
pass with the ghost. It verifies the ghost pose against the historical
trace and compares the two live passes for changes in motion or finish
time. Set `BOLT_BUILD` to select one lab and `BOLT_GHOST_VERIFY_ONLY=1` for a
validation pass without replacing the video. The single clip uses native
simulation timestamps and shows the release-to-finish comparison.

For a full-route fleet comparison, pass `--ghost PATH` to `bolt_fleet.py`
once per historical witness. Use individual files from `--brake-reference`
or extract an individual lane from a `--diagnostic-traces` archive. Every
witness must be a clean native finish on the same surveyed route. The
runner drives the full fleet and records one pass with the winning car's
native `C Behind3` camera, audio and controls. Historical traces are
translucent props with finish-time labels. The non-camera live cars are
hidden during the main render while their simulation and finish checks
continue. The recording is accepted only after the replay clock, ghost
pose and camera results pass verification.

Fleet recordings default to native 1920×1080. `--resolution WIDTH HEIGHT`
selects another even 16:9 capture size. `--capture-every 2` records
every second native tick (31.25 fps) while physics and telemetry
collection continue at 62.5 Hz. Pass `--future-path PATH` with the
verified camera policy's witness, historical ghosts and `--preview-model`.
The Rust contact kernel projects the four measured wheel paths and surveyed
edges onto the calibrated asphalt. The wheel segments use the recorded
control commands. When several controls are active, priority is handbrake,
service brake, clutch, then throttle. A grey segment is coasting. Continuous
magenta strokes mark the surveyed edges separately from the white road
paint. The lines are depth tested and fade toward the end of the visible
window. The receipt records the rendered future segment count and the
planar alignment of the reference with the recorded camera car.

For the first recorded drive of a cold plan, pass `--planned-request PATH`
with the original `route-cold` request, `--cold-result PATH`, `--overlay-scene
PATH` and `--video`. Before launching the lab, Rust rolls out the selected
launch and policy on the calibrated contact scene using the first searched
wheel stream. It exports the desired contact path of each wheel and the
planned control commands. The same color priority applies to those commands.
Before the car moves, the runner gives the sampled paths and the surveyed
asphalt edges to the game's world-render callback. The renderer follows the
live car's progress along the route, applies the game's depth test, and
draws the legend in the game HUD. The Bolt fixture draws the selected
camera car's commands and sampled response in the game HUD. It shows
engine RPM beside speed, the clutch pedal and actual handbrake force.
The handbrake request and native clutch coupling remain in the trace.
The recorder
encodes these game frames and the car's native audio. It needs no recorded
reference drive or ghost. The receipt includes the rollout time, number of
paths, peak submitted wheel segments and native HUD frame count.

This mode keeps displaying the selected cold plan as native steering and
speed feedback execute it. An adaptive run would need to export its latest
accepted forecast and the native tick at which it took effect to update
the desired paths in the recording.

The profile search joins adjacent asphalt intervals across internal survey
gaps up to 0.30 m when the facing surface heights differ by at most 0.10 m.
The native contact triangles and material checks remain authoritative for
wheel contact and asphalt-only validation. Use `--updated-road PATH` with
`--from-result` when validating a newly generated profile on the same road
network. A live preview model must use the same road and edges.

`race_ghost.start` and `race_ghost.add` accept `opacity` in `(0, 1]`.
Start without `follow_actor` or `chase` to keep the game's camera.
`race_ghost.start` accepts optional `lap_gates` for a seated manual driver.
Pass the shared start and finish plane first, then the ordered control
gates through the final approach. Omit any duplicate finish plane. Each
gate uses `centre_xz`, a unit `forward_xz`, and lateral `bounds_m`.
The Rust lap timer interpolates the two forward crossings on the
mission clock. The final approach arms the finish, and `GATE MISSED`
reports incomplete ordered progress separately from the time.

The manual HUD displays live native speed in km/h. The wheel solver
reports grass (material 5) separately from other known non-asphalt
materials. The HUD remembers contacts from any solve within each
mission tick, clears the run-up totals at the start line, and freezes
the timed contact totals at the finish. New contacts remain visible
as current contact after the finish. A contact on a boundary tick is
attributed to the timed lap. Ctrl+R clears the timer and both contact
indicators and restores the saved release. `race_ghost.status` adds
the time, speed, other surface masks and gate progress under `telemetry`.

`race_ghost.start` also accepts `hide_actors`, an array of up to 23
numeric actor addresses. It hides those frames in the main render while
the ghost group is active and releases their visibility rules on stop.
`race_ghost.paths` accepts a numeric `anchor_actor` so draw distances use
the live camera car's position without changing its camera. Paths accept
`range_m` and `fade_m` for the draw distance and the length of the fade,
and an optional `colors` array with one ARGB entry per point. Each segment
uses the color of its ending point.
To use paths independently of a ghost, pass a live `anchor_actor`,
the ordered road center samples as `road_xz`, and a `stations` array on
each path. Station values are fractional indices into `road_xz` and
must be in ascending order. The `future` phase follows anchor progress.
`race_ghost.stop` removes the overlay and releases its anchor watch.

### Offline CUDA contact benchmark

The Windows x64 `cuda-road-bench` feature uses the CUDA Driver API
from Rust. It compares the production Rust road index with a CUDA
kernel using the same ordered triangle candidates. The test derives
wheel rays from a saved native Bolt trace and adds shifted rays to
exercise road misses. Larger batches repeat this corpus. The CUDA
kernel preserves float32 ray arithmetic and float64 triangle tests.

Use the repository's CUDA Toolkit with an x64 Visual Studio developer
shell. These commands target the RTX 3070 and use the branch fixture.

```powershell
$cuda = (Resolve-Path third_party/_deps/cuda).Path
& "$cuda/bin/nvcc.exe" --cubin --gpu-architecture=sm_86 --fmad=false --prec-div=true --prec-sqrt=true tools/race_rust/cuda/road.cu -o build/cuda-road-sm86.cubin
$env:RUSTFLAGS = "-L native=$cuda/lib/x64"
cargo build --release --manifest-path tools/race_rust/Cargo.toml --target-dir build/race-rust-cuda-road-53 --features cuda-road-bench --bin race-rollout
& build/race-rust-cuda-road-53/release/race-rollout.exe cuda-road-bench build/bolt-branch-calibration-43.json build/bolt-branch-field-film-trace-50.json build/cuda-road-sm86.cubin
```

Timings include a warmed-up indexed CPU batch, a GPU dispatch with
device-resident buffers, and a GPU dispatch with the input upload and
result readback. Geometry upload is a one-time cost for a loaded scene.
The feature benchmarks just the contact-ray query. Race scoring
continues to use the complete CPU rollout.

### Stage 0 geometry and model workloads

`re/race-baselines/autopilot-stage0-asphalt-v2/manifest.json`
checksums the extension to the three-route asphalt snapshot.

- Fair Play uses 34,404 explicit vertical probes derived from a native
  Brubaker algorithm replay and its calibrated wheel mounts. The short
  workload has 96 probes at three recorded spans. The long workload is
  compared by the indexed CPU and CUDA kernels in repeated batches.
  At 524,288 queries the medians were 45.953 ms on CPU, 7.924 ms with
  resident CUDA buffers and 14.713 ms with copies. Hit classification,
  position and normal matched. These are geometric probes. Native wheel
  ray reach and material validation require separate captures.
- The road benchmark accepts the existing raw-word witness map or a
  JSON object with a `rays` array. Each explicit ray has an `origin`,
  unit `up` and positive `reach`. The query travels against `up`.
  The reported `input_kind` distinguishes the fixture types.
- The resident rollout benchmark uses the scene's steering mode on
  both processors. The corrected preview workload has five Forest
  candidates with one finish. The right branch has 112 candidate-release
  outcomes under each of two versioned models. The historical model
  finished all 112 and the current model finished 98. Within each
  workload CPU and CUDA matched finish status, finish time, final tick,
  gates and final position. Use separate model labels when evaluating
  Tensor scores.
- The fixed-release Countryside control uses two Bolt-Throwers with the
  same release fingerprint, seed 583863 and secondary controls. The 171
  words per sample matched over all 3,001 samples, as did their 28 gate
  times and 40.236829 s finish. Three separate short paired captures
  used the same 832-tick input schedule with different initial wheel
  states. Their first differences appeared at ticks 10–13. Maximum
  trajectory difference ranged from 0.262 to 0.596 m, and signed timing
  difference ranged from -13.047 to +6.326 ms. Keep these tests separate.

### Resident CUDA rollout experiment

The opt-in `cuda-resident-bench` feature runs closed-loop dry-asphalt
Bolt candidates on an NVIDIA device. Each CUDA thread begins from a
calibrated release and keeps its vehicle state on the device through
the 16 ms steps, including feedback, actuator actions, gearbox,
suspension, contact and gate checks. Rust implements the rollout.
CUDA C supplies the device transcendental functions. The offline
generator extracts the existing allocation-free Rust operations for
both processors. The device panic stubs trap if a host-only bounds
or formatting path is reached.

Use Rust 1.94.0, its matching `nvptx64-nvidia-cuda` core libraries
in a local sysroot, and the repository's CUDA Toolkit from an x64
Visual Studio developer shell. The compiler's PTX ABI is experimental.
Use new output filenames when repeating the generator.

```powershell
$cuda = (Resolve-Path third_party/_deps/cuda).Path
python tools/race_rust/cuda/build_resident_model.py build/resident-model.rs
$env:MML_RESIDENT_MODEL = (Resolve-Path build/resident-model.rs).Path
$env:RUSTC_BOOTSTRAP = '1'
rustc --sysroot build/nvptx-1.94.0 --edition=2024 --crate-type lib --target nvptx64-nvidia-cuda -C target-cpu=sm_86 -C panic=abort -O --emit asm -o build/resident-core.ptx tools/race_rust/cuda/resident_kernel.rs
Remove-Item Env:RUSTC_BOOTSTRAP
& "$cuda/bin/nvcc.exe" --ptx --relocatable-device-code=true --gpu-architecture=compute_86 --fmad=false -DRR_WIDE_FLOAT_MATH tools/race_rust/cuda/device_math.cu -o build/resident-math.ptx
python tools/race_rust/cuda/build_resident_model.py --pack-ptx build/resident-core.ptx build/resident-math.ptx build/resident-combined.ptx
& "$cuda/bin/ptxas.exe" -arch=sm_86 build/resident-combined.ptx -o build/resident.cubin
$env:RUSTFLAGS = "-L native=$cuda/lib/x64"
cargo build --release --manifest-path tools/race_rust/Cargo.toml --target-dir build/race-rust-cuda-road-53 --features cuda-resident-bench --bin race-rollout
& build/race-rust-cuda-road-53/release/race-rollout.exe cuda-resident-bench build/bolt-branch-calibration-43.json build/bolt-branch-request-43.json build/bolt-branch-cold-field-50.json build/resident.cubin
```

The benchmark tests the sixteen saved profiles and seven releases.
Larger batches repeat these 112 cases to measure throughput. The
CPU arm is also compared with the archived production Rust scores.
`--details` measures the unique batch only and returns every outcome.
`--moving-screen` measures the first-release sweep of the actual
first moving-control round derived from the saved branch search.
The saved branch has no post-polish corner profile changes. Use
`RR_WIDE_FLOAT_MATH` for steering trigonometry computed at float64
precision and rounded back to the float32 controls.
This command measures the rollout stage of search.

### Cold search with GPU screening

`route-cold-budget SCENE [SECONDS [CUBIN [MIN_BATCH]]]` takes the same request on
standard input as `route-cold`. Without a cubin it uses CPU Rust.
With the wide-math cubin it uses CUDA for first-release screens of at
least 1,024 related policies. These are the refinement combinations
and moving-control pulses. The CPU generates the profiles and edits,
searches geometry and launch configurations, and ranks the finalists.
Every accepted plan uses CPU scores for all calibrated releases.
The default budget is 180 s. Pass `180` explicitly when supplying
a CUDA image.
The optional batch minimum allows controlled experiments.

The GPU session preloads contact geometry, collision grid, calibration,
gates and first release. It keeps those buffers and the module across
batches. A road profile is uploaded when it changes. Candidate
edits, descriptors and result buffers reuse capacities across
batches. Each kernel keeps vehicle state on the GPU through the
finish or the first invalid step. The CPU rechecks the shortlist and policies
within 0.200 s of each class cutoff, every GPU non-finish and every
97th candidate. In a moving-control sweep, the incumbent's first
release time plus 0.100 s also bounds the CPU recheck band.
The 0.100 s per-result tolerance is empirical.
A checked eligibility mismatch or larger error triggers a full CPU
rescreen.

The report keeps the original cold solve under `core` and the final
`road`, `edges`, `plan` and `times_s` at the top level. Use the core
launch with that geometry and policy. The deadline covers the entire
run, with cooperative time checks between search units.

After the base solve, Rust finds sectors from braking, lift, edge
feedback and geometric curvature. The extra budget explores the
entry, apex and exit jointly. Candidate dimensions cover lateral
line, target speed, braking phase, pressure and release, throttle
and controlled rotation. The optimizer retains separate populations
for speed-envelope, full-throttle, late-braking and rotation strategies.
Every corner candidate rebuilds interior line coordinates from the
survey's wheel-clearance corridor. A projected coordinate solve
reduces changes in direction in world space while testing different
positions across the width. First solve a smooth shape through the
full surveyed corridor. Then limit the scale of each local proposal
using nearby widths so a single broad junction slice does not
dominate the population. These widths guide sampling. The original
edges remain the hard bounds. The first two and last two points of
the tested window hold the splice to the remainder of the plan.
Some candidates also recompute speed limits from the resulting
curvature and braking distance. The old interior coordinates are
absent from the optimization. A regression test perturbs that
old line while retaining the edges and verifies identical output.
CUDA screens mixed geometry and controls in one dispatch. CPU confirms
the shortlist and tests finalists on every calibrated release before
accepting a candidate that improves both the worst and mean time.
Candidate road coordinates and edge offsets are updated together.
The `aggressive_search` report records the sectors and accepted
changes. The CPU and GPU
rollout counters include rechecks and repeats across releases.
`gpu_stages` splits host preparation, buffer allocation and upload,
kernel dispatch and synchronization, and result readback. The
parent `gpu_screen_s` also covers serialization and score conversion.
`gpu_cpu_recheck_s` measures the first-release CPU replay.

`cuda-resident-bench` accepts `--residency` to compare the former
per-batch rebuild with the preloaded path on identical moving-control
inputs. The report accumulates five paired runs per batch size.

```powershell
$planner = 'build/race-rust-cuda-road-53/release/race-rollout.exe'
$scene = 'build/bolt-branch-calibration-43.json'
$query = 'build/bolt-branch-request-43.json'
Get-Content -Raw $query | & $planner route-cold-budget $scene > build/branch-cpu-new.json
Get-Content -Raw $query | & $planner route-cold-budget $scene 180 build/resident.cubin > build/branch-gpu-new.json
```

The first full 120 s comparison sent batches from 256 candidates to
CUDA. It took 117.39 s for the core versus 112.02 s on CPU. Its
refinement stage rose from 39.46 s to 49.51 s. Both returned the same plan.
The tuned 1,024-candidate cutoff dispatched two core moving-control
batches and ran the branch's smaller refinement screens on CPU.

| Right branch before the bridge, seven releases | CPU | Tuned CUDA + CPU |
| --- | ---: | ---: |
| Base solve | 112.02 s | 105.28 s |
| Base moving-control search | 28.83 s | 24.47 s |
| Full measured wall time | 119.94 s | 119.92 s |
| Extra proposals screened | 2,464 | 2,649 |
| Worst modeled finish in final plan | 32.151230 s | 32.089764 s |

The base road, edges, launch, commands and seven scores matched
exactly. The hybrid solver finished the extra screen in time to
confirm an added clutch pulse at full throttle. All seven releases
improved by 21 to 96 ms. The separate CPU replay reproduced both
final score sets exactly. The maximum observed first-release
disagreement among checked candidates was 29.76 ms, with zero full
CPU rescreens. See `build/bolt-branch-cold-budget-compare-56.json`;
the exported hybrid plan is `build/bolt-branch-cold-gpu-120-plan-56.json`.

On the same moving-control inputs, preloading kept 38,480 bytes of
static CUDA buffers in VRAM and removed another 10,696 bytes of road
profile uploads from repeated batches. Preload setup took 2.96 ms.
At 256, 512, 1,024 and 1,851 candidates the host preparation and
upload saved 2.21, 1.38, 1.62 and 2.46 ms per batch respectively.
The kernel and synchronization still averaged 0.639 to 0.667 s
per batch. Every finish score agreed between rebuilt and preloaded
input. See `build/bolt-branch-vram-ab-57.json`.

| Pre-bridge branch core | CPU | CUDA minimum 256 | CUDA minimum 1,024 |
| --- | ---: | ---: | ---: |
| Base solve | 112.02 s | 113.86 s | 107.36 s |
| Refinement | 39.46 s | 46.17 s | 39.12 s |
| CUDA kernel and synchronization | — | 13.76 s | 1.77 s |
| First-release CPU rechecks after CUDA | — | 19.82 s | 7.89 s |

Both preloaded runs reproduced the CPU base plan and their respective
previous final plans. The 1,024 minimum remains the default. Timing
variation between full runs is larger than the paired upload savings.
See `build/bolt-branch-cold-vram-compare-57.json`.

### CUDA launch and search limits

`cuda-resident-bench --kernel-sweep` uses the live moving-control
candidate fixture. It times 32, 64, 128 and 256 threads per block,
records CUDA's register and local-memory requirements and checks
an outcome digest covering time, position, finish gates and ticks.
The 7,404-case throughput test repeats the 1,851 real candidate
inputs four times. The useful slot bound accounts for the grid size,
device thread capacity and CUDA's occupancy limit. It is an upper
bound on concurrent assigned work, distinct from sampled device
utilization.

The 107.36 s hybrid core spent 1.77 s in CUDA and synchronization.
Refinement took 39.12 s, geometry and speed sweeps took 33.41 s,
and moving-control search took 25.55 s including CUDA and CPU
confirmation. A faster kernel alone can recover up to 1.77 s from
that measured run. The geometry solver currently resolves each
window before creating the next group of four to seven competitors.
The search and confirmation schedule limits how much work reaches
the accelerator.

The RTX 3070 reports 46 SMs with 1,536 resident threads per SM.
At 32 threads per block, 256, 1,851 and 7,404 cases supply 8, 58
and 232 blocks. The useful concurrent slot bounds are 0.36%,
2.62% and 10.48%. The corresponding medians for the wide image
are 589.9, 616.7 and 734.7 ms. NVIDIA busy percentage reported
100% median during the sweep and does not quantify slot use.

Limiting registers to 32, 64 or 128 increased local storage
from 2,152 bytes per thread to 3,344, 3,152 or 2,808 bytes.
All three alternatives were slower than the original across
the best launch at each measured batch size. All outcome digests
matched the original. Keep the wide image and 32-thread blocks.
See `build/bolt-branch-kernel-sweep-58.json`.

### Checkpointed CUDA branches

The checkpoint image builds from the same Rust NVPTX sources with
the wide math helper. It adds `resident_capture_prefix` and
`resident_branches`. The GPU records vehicle, wheel RNG,
drivetrain, controller, interpolation cursor and gate history every
16 physics ticks of the active incumbent. A candidate resumes from
the latest checkpoint before any edit can influence control, including
interpolation from an adjacent edit. The cache persists while the road,
launch and incumbent plan match. The previous image still runs each
candidate from release. Both images accept the same cold request.

`cuda-resident-bench` with `--checkpoint` compares complete CUDA
outcomes for the moving-control corpus. For 1,851 real candidates the
capture took 0.480 s and the first screen with capture took 1.083 s.
Cached replay averaged 0.573 s against 0.691 s for full replay and
reused 50% of candidate physics ticks. Finish times, position,
progress, gates and asphalt outcomes agreed exactly.
See `build/bolt-branch-checkpoint-ab-59.json`.

The CPU first-release ranking records its own prefix and resumes
the shortlist from exact Rust snapshots. Other calibrated releases
continue from release. The two timing grids share a GPU dispatch
and retain separate finalist quotas.

The final paired fixture reproduced all 1,851 cases separately on
CPU and CUDA. CPU screening fell from 7.639 s to 3.896 s. CUDA full
replay averaged 0.697 s, cached replay 0.582 s, and first-screen
capture plus replay 1.073 s. See `build/bolt-branch-checkpoint-ab-61.json`.

The completed branch run reached the exact previous base plan in
95.74 s versus 107.36 s and screened 23,970 additional proposals
in 179.91 s total. The initial joint-shortlist 180 s run screened
20,052 proposals. The final worst modeled finish was 32.070176 s,
down from 32.089764 s at 120 s. A separate full CPU replay
reproduced all seven final scores. The run reused 23.40 million
CPU ticks and 25.93 million CUDA ticks. See
`build/bolt-branch-cold-180-compare-61.json` and
`build/bolt-branch-cold-180-plan-61.json`.

### Joint line and control search under the 180 s budget

The pre-bridge cold run kept its 97.87 s base plan and used 24
CUDA batches for 18,432 line and control proposals across six
sectors. Compared with the previous 180 s pulse search, the worst
of seven modeled times fell from 32.070176 s to 32.006798 s and
mean time improved 87.97 ms. Every release improved and a new
CPU replay reproduced all seven times. Wall time was 178.70 s.
The final target line moved by up to 1.70 m.

The first joint search retained only the initial braking trace
window and reached 32.033649 s worst. The detector's speed cutoff
ended the tightest window at station 124.87, before the measured
minimum at 127.78. The final search alternates the original
geometric profiles with separate apex and reacceleration profiles.
It accepted earlier throttle, altered speed and line, rotation
and later brake branches. The tightest turn still took 4.576 s
over the same station interval on the first release. The accepted
target turns 23.8 degrees at station 128 with 1.53 m preceding
spacing. Continue to treat its geometry and realized curvature as
an open optimization problem. The current plan and report are
`build/bolt-branch-aggressive-180-plan-63.json` and
`build/bolt-branch-aggressive-compare-63.json`.

The 23.75-degree vertex at station 128 is a property of the
optimized reference geometry. The feedback controller steers
toward a preview sample of that geometry. Its progress coordinate
also selects the speed schedule and spatial control edits. The
wheel paths drawn in-game come from the simulated result.

A local counterfactual varied smoothing support and iteration
count while retaining the physical asphalt, world-space ribbon
edges, launch, speed values and spatial edits. The two original
timing gates were fixed. Of twenty alternatives, two finished
all seven releases. The fastest complete alternative reduced
the vertex angle to 10.55 degrees, with a local maximum of
11.94 degrees. Its worst finish was 32.313758 s against
32.006798 s for the reference. The first-release steering
command changed before the apex and its minimum local speed
fell from 38.89 to 36.84 km/h. This only measures local smoothing
with the existing controller and controls. Jointly replanning
controls inside the fixed corridor remains a separate question.
See `build/bolt-branch-kink-ab-64.json` and
`build/bolt-branch-kink-controls-64.json`.

### Geometry-first corner candidates

Each new corner interior is solved from the survey's immutable
cross-sections and wheel footprint, with the two end pairs clamped
for the splice. A test changes the incumbent interior by 2.25 m
and reproduces exactly the same candidate and world-space edges.
The geometry-first solve is compatible with full CUDA screening.

The initial width-centred run reached 32.103151 s worst.
The full-corridor seed with local width scaling screened 19,968
branches in 177.47 s and reached 32.102183 s. All seven times
matched separate CPU replay. World-space edge differences against
the archived plan were below 0.5 mm. The previous aggressive
search's 32.006798 s remains the best receipt. The geometry-first
run accepted candidates in other sectors and retained the base
geometry at the tightest apex. The first-release turn interval was
4.608 s versus 4.576 s in the record. See
`build/bolt-branch-corridor-compare-66.json`.

### Sector beam cold search

After the base plan, the solver detects corner groups and places
temporary timing cross-sections in low-curvature gaps. Nearby
corners share a sector. Timing cross-sections end screening jobs
on CPU or CUDA. Final validation uses the original race gates.

Each surviving parent generates candidates with the next sector's
geometry and controls. The evaluator replays the inherited prefix
and the new sector continuously with the same vehicle physics.
The controller's lookahead is included in that replay, so a
changed approach cannot reuse a stale exit state or split time.
The sector report records ancestry, temperature, cumulative time
across seven releases and the first-release exit state. The search
retains the best worst-case passage, then the quickest distinct
trace on the first release and a third distinct trace ranked with
an exit-speed estimate. New corner geometry and control-only
branches compete for these slots. An isolated error
past the current exit cannot eliminate the branch at that exit.

On each level the solver also keeps the best complete validated
drive seen so far. The remaining budget refines that drive using
the usual geometry-first corner search.

The 746 m pre-bridge route split into sectors of 305.07, 71.80,
207.45 and 161.60 m. The final 177.00 s run screened 7,442 sector
branches, with three distinct survivors at all four boundaries.
Its best first-sector worst-case split improved from 16.463680 s
to 16.430922 s. Two second-sector survivors were quicker at that
marker but their initial continuations failed a complete-release
check. Both remained eligible for subsequent sector search.

The best complete plan retained the first-sector improvement.
A full CPU replay matched all seven finishes with 32.117399 s
worst. The previous corridor plan's 32.102183 s and the 32.006798 s
route record remain faster. See
`build/bolt-branch-sector-compare-68.json` and
`build/bolt-branch-sector-180-plan-68.json`.

### Continue a known route record

`route-record-search SCENE REQUEST SEED [WAVES [CUBIN|- [CANDIDATES_PER_CORNER [SECTOR_GAP_M]]]]`
starts with an exported plan and replays it against the calibrated releases.
Zero waves replays the seed alone. The search varies entry, apex and exit
offsets and target speeds around the seed, and varies the timing and pressure
of spatial pedal edits. Splice endpoints stay fixed and the surveyed road
edges remain in world space. Each new wave starts from the best CPU-confirmed
plan. Plans rank by worst finish, with sum of finishes breaking ties.

The CUDA image takes one batch of candidate and release pairs per wave. A
CPU shortlist includes candidates within 4 ms of the best GPU worst time and
within 2 ms of the incumbent CPU worst time, plus an audit probe per corner.
CPU replay checks all releases for each shortlisted plan. A finish eligibility
mismatch, a wheel-clearance mismatch above 5 mm, or large timing drift
triggers a full CPU rescreen. With a qualifying incumbent and active
wheel clearance, timing-only drift from 2 to 50 ms widens the CPU
finalist cutoff by four times the measured drift. The boost uses the
audited sample and is a screening heuristic. Historical runs without
a clearance target retain the full CPU rescreen for drift above 2 ms.
The rescreen starts with the most adverse GPU-predicted release of each
candidate. A CPU failure or a time slower than the best confirmed worst
time safely eliminates that candidate. CPU replay still completes all
releases for any accepted improvement.
The checked GPU error is measured on the shortlist and audit probes. Use a
dash in place of the cubin to score the whole field on CPU. The default is
24 waves and 96 candidates per corner. The JSON output can serve as the next
seed or be driven with `bolt_fleet.py --cold-result`.

During record search the overlapping pace windows also compare combined
line, speed, pedal, and gear alternatives. The braking and release intervals
in this family come from the window width and candidate parameters. A
candidate can remove the incumbent's pedal overrides, let the automatic
gear solver choose again, or compare an explicit gear hold. CPU and CUDA
score these choices under the same ordered-gate and wheel limits.

Continuous feedback sends the current pedal demand directly. The signed
pedal field reports the selected demand; it no longer delays changes from
the previous tick. The secondary-pedal simulation and 1.2 native fleet
probe also omit the auxiliary software brake ramp. The primary vehicle
input path retains the stock game's own pedal response.

`route-cold-budget` accepts `gate_windows: [width, stride]` in its request.
With `[10, 5]` the first stage includes the launch and the first ten
gates. Each later stage revisits five gates and extends the scoring horizon
by five. The last stage clips to the finish. Each window generates corner
and coupled pace candidates, and carries up to three paths with distinct
lines or exit states. The solver checks each surviving continuation through
the full route before exporting an improvement. The report includes the
gate span and surviving exits for each completed window.
For an intermediate window, two slots preserve the prefix leaders. The
third can go to a distinct finalist that Rust replays through the next
surveyed timing gate on every release. This check includes the next
approach, the protected split if it lies in range, and the same wheel
clearance and surface checks. The report exposes `next_gate_cpu_rollouts`
and the retained finalist's `next_gate_times_s`. At the finish the
finalists are compared by their full times.
The coupled candidates probe both an observed brake pulse and a
sustained throttle reduction when the edge controller, handbrake,
clutch and gear change are inactive. Each probe changes the local
pace and can combine it with a lateral line offset and more throttle.
For an observed brake pulse, additional candidates hold throttle
through the beginning and compress the brake into the last part.
Their full-route acceptance uses the same physical qualification.
The shared solver uses release time for point-to-point routes and the
ordered start crossing for flying laps. Each caller supplies its release
state, clearance requirements and CUDA screening setup.
Cold starts also try a speed envelope built from the median curvature
on 5, 10, and 20 m half-spans. A local survey kink can therefore produce
a less restrictive candidate without removing the shorter-scale seeds.
The calibrated drivetrain predicts arrival and compensates part of
controller preview. Only the backward braking envelope limits the
candidate's target speed. The standing route evaluates these profiles
on the first window and admits one separately from the incumbent.
`core.alternate_start_s` records its prefix time. Subsequent windows
use the usual wheel margins and all releases. The flying entry includes
the same family in the first CUDA screen and can preserve a second
CPU-qualified line or pace profile for the window search. The corner
perturbations for one window are shared by its incoming states, so
adding a challenger cannot advance the next window's random sequence.
When the cold profile pool has no complete route, the window search
keeps the draft that crossed the most gates on every configured release
and went farthest in the weakest run among the tied drafts. A shorter
initial window qualifies a starting prefix before the regular windows.
The `core.draft_gates` field identifies that path. The report contains
no finish times until a full path passes whole-route qualification.
When qualification is pending, the exported road and plan carry the
best surviving draft from the deepest window. Its nominal prefix
times are stored in `sector_search.nominal_draft_times_s` and refer
to the gate in `sector_search.draft_through_gate`. The native driver
requires a complete result unless a diagnostic recording is explicit.
Use `gate_window_seed` with `road`, `edges`, `plan`, and `launch` to compare
the same window search from a previously qualified computer plan. It is
replayed before use. The best complete reference remains available when
the faster prefix branches have difficulty reaching a later gate.
Omit `gate_window_seed` for a cold run. The budgeted gate search builds the
initial lines once from the survey, evaluates multiple pace envelopes on
each line and lets CUDA rank the first-release finishes. Rust checks the
shortlisted profiles on the configured releases. The initial stage gets
one fifth of the budget. Each later window sizes its candidate pool and
CPU recheck against the time and windows remaining. CUDA receives packed
road and edge arrays directly for these batches.
Set `cold_nominal_refine` to `true` to spend the remaining budget on
whole-route refinement as soon as the cold core completes the route.
This mode checks the configured releases and nominal wheel margin.
Use the default search for weaker-grip qualification. If the cold core
finds only a prefix, the rolling gate search extends it. The receipt's
`nominal_refinement` section reports the work done after the cold core.
When a window is short on time, CPU replay checks the fastest CUDA
candidate from each parent and the leading alternate apexes first.
It then checks the original parents and the remaining proposal families.
A missed protected split still rejects the candidate. Geometry screening
reports the time to the end of the window, so the missed split alone
does not trigger a CPU rescreen.

The window shortlist checks every wheel's clearance on CUDA and confirms
the shortlisted times and margins on CPU. `gate_window_clearance_m` sets
the minimum clearance, with 0.10 m as the default. Complete candidates
must also pass the two weaker lateral-grip checks before they can replace
the qualified reference. Whole-route rollouts reject grass material on
any loaded wheel even when wheel clearance reporting is disabled.

```powershell
& build/race-rust-record-69/release/race-rollout.exe route-record-search build/bolt-branch-calibration-43.json build/bolt-branch-request-43.json build/bolt-branch-aggressive-180-plan-63.json 12 build/resident-branches-69.cubin
```

The initial version's 12 waves screened 6,912 candidate plans and 48,384
candidate-release pairs in 50.93 s. Its GPU screen took 14.52 s including
host preparation. CPU rechecks took 36.03 s. It improved the worst modeled
finish by 243.98 ms and every release improved. The checked timing gap was
at most 0.158 ms. In the native film session, that plan reached gate 5
54.40 ms ahead of the seed, then lost 119.07 ms before gate 6. The seed won
by 98.04 ms at the final gate. Preserve that native ordering as a validation
case for the corner-exit model.

The matched two-wave comparison evaluated 1,152 identical candidate plans
on seven releases. CPU took 28.81 s and CUDA plus CPU confirmation took
3.36 s. Both produced bit-identical road, edges, edits and finish times.
The 12,096-rollout dispatch moved 145,152 rollouts in 22.56 s of kernel
time over 12 waves. Before the bounded rescreen, seven full CPU rescreens
raised end-to-end time to 328.16 s. See the `cpu-paired`, `gpu-paired` and
`wide` stage 70 reports. The 2 ms audit is empirical and the wide trial
observed up to 43.72 ms error.

The bounded rescreen returned the same wide plan and seven times in
76.23 s. At 96 candidates per corner, 4,032 rollouts per dispatch screened
the 12-wave workload in 17.78 s with no full rescreens and reproduced
31.762816 s. A separate CPU replay matched all seven results.
The wider setting is available when a route benefits from it. On this
fixture it delivered greater kernel throughput and a slower overall
search with a slower plan.

`bolt_fleet.py --video-encoder h264_nvenc` selects NVIDIA video encoding.
For captures with telemetry already drawn in the game, the recorder pipes
the native BGRA frames directly to the encoder. Native audio muxing and
full decode verification remain part of publication.

### Fixed native release and sector boundaries

`bolt_fleet.py --settle-seed 583863` places the fixture above the ground
probe's range, then moves it to the measured asphalt height plus 0.5 m
without calling repair. This bypasses the timed CalmVehicle spawn loop.
The fixture performs 75 mission ticks with the native wheel hook's
isolated stream. The fleet restores that save and the omitted wheel
release fields into air-staged clones. Receipts include every lane's
release fingerprint and a fixed fleet must reproduce those fingerprints
between qualification and capture.

`SECTOR_GAP_M` separates groups of corner windows across straighter
gaps. The record search clips its edit windows at those boundaries and
continues to score the original finish across all releases. On the
archived 746 m seed, 14 and 24 m both produced four search sectors of
305.1, 89.8, 189.5 and 161.6 m. A 60 m gap produced two sectors of
584.3 and 161.6 m. A 2,000 m gap produced one sector. The four-sector
policy reached 31.669794 s worst, versus 31.709345 s with either fewer
sectors. Each comparison screened 3,456 candidates in six waves.
The 15 native timing gates retained their geometry.

For a sampled continuation, the survey may supply `sampled_xz` to
retain original station indices. A `split_limit` names a one-based
timing gate and a strict maximum elapsed time. The bridge continuation
uses the original fifteenth gate and requires less than 32 s before it
can qualify for a whole-route result.

The same `split_limit` works in the Rust route and cold-search requests.
It applies when the protected gate is also the end of a search window.
The gate number refers to that request's gate list. The model fixture
uses a sparse list where the preserved pre-bridge gate is gate two.
During record search CUDA screens both the complete route and the
prefix ending at the protected gate. Exact CPU replay enforces the
strict cutoff, and the native scorer independently checks it on the
denser 46-gate survey. Steering reference, target speeds and pedal
windows can change before and after the protected gate.

The continuation search proposes throttle-only and joint geometry and
throttle exits around the observed minimum-speed point of each corner.
The search shifts brake release and the end of the throttle interval,
then simulates the complete coupled trajectory and powertrain. Geometry,
gate locations, lap limits and available grip come from the request and
calibration. There are no station or world-coordinate exceptions for
the bridge or the right-fork turn.

Ghost playback carries one pose and wheel-motion sample for each native
16 ms step, including the initial pose. The native reader accepts every
finite sample without a hard trace-length limit. The optional 32 ms
video capture cadence does not alter ghost playback. The playback
receipt verifies each ghost's final tick and position independently of
the drawing budget for static overlay paths.

### Wheel clearance in whole-route search

`route-record-search SCENE REQUEST SEED WAVES CUBIN SECTOR_CANDIDATES SECTOR_GAP_M MIN_WHEEL_CLEARANCE_M`
requires the requested clearance in metres for each wheel on every
simulated release. Use a dash for the CUDA image to run the same
workload on CPU or for the sector gap to keep automatic boundaries.
Omitting the clearance argument selects the historical scoring mode.

At every 16 ms simulation tick, Rust projects each loaded wheel's
contact or airborne wheel's hub onto its own road segment. It
interpolates the two surveyed edges and retains the lesser distance
for each wheel across the drive. CUDA runs the same Rust projection.
The wheel-clearance kernel reports all four minima and the protected
split in one full-route pass. CPU confirmation independently checks the
split and four margins on shortlisted and audited releases.

If the seed finishes below the requested margin, the search first
reduces the largest shortfall. It derives recovery windows from the
simulated wheel traces, then varies the approach speed and line in
those windows. Once every release meets the threshold, time ranks the
qualifying plans. Earlier full-throttle candidates span the interval
from entry to the observed speed minimum in any detected corner,
including cases where edge feedback causes a second speed dip. The
search returns an error if its budget runs out below the target margin.
The threshold is a modeled contact-point reserve. A native drive still
checks the actual tyre surfaces and the elapsed splits.

Run record search after the robust-line pass to improve the pace.
From 32 candidates per corner it also proposes joint variants at
detected service-brake windows. These vary the approach and apex line,
the speed targets, later braking, pressure and taper, and earlier
throttle. The joint family compares short handbrake and clutch pulses
and scheduled gear choices through the same bends. The search
refreshes brake windows after each accepted policy. GPU screening
counts the joint variants and their control channels in the receipt.
CPU confirmation and the overall timing and clearance criteria apply
to every family.

When evaluating less or later braking, start every comparison from
the same measured entry state. Vary the line and regenerate the
controls through the affected linked corners, then time through the
exit and across the full route. Removing a brake command, raising a
speed cap or forcing throttle against the old continuation is outside
this procedure. A recovery delay on the old line cannot establish the
value of that brake.

With the per-wheel margin enabled, record search also explores
overlapping pairs of spatial windows along the entire survey. The
window boundaries are derived from the current policy's simulated
steering, pedals, gear changes, edge corrections and wheel clearance.
Short signal changes are filtered and nearby landmarks are merged,
with clearance and edge events taking precedence. Each boundary
anchors overlapping trials that can extend across more than one
neighbouring event. A featureless drive still gets a whole-route
candidate window. An accepted policy supplies a fresh trace for the
next wave. Candidate lines and grip
envelopes use the road geometry and calibrated car. The pedal search
includes full throttle across a window, coasting, and alternate brake
and throttle phases selected independently of the incumbent pedals or
apex. Each pair includes trials that change the two windows together,
with the motion and transmission state carried from the first into the
second. Short sequences of gear changes get separate hold and shift
trials, and the search can combine those with the new lines and pedals.
The receipt counts the spatial, paired and gear candidates separately.

The downstream continuation family shares the pace window budget.
It extends an edit through the exit of the next distinct corner
detected in the incumbent trace. Rust samples a different reference
line and independent entry and exit pace changes over that range.
The record search, sector beam and aggressive corner search discard
inherited explicit controls from the first changed reference or
command through the finish. Explicit actions proposed in the
current trial remain available. The controller computes the other
pedals, steering and gear requests from the simulated state every
tick. A smoothed speed reference replaces the previously overridden
pace where the preceding run provides samples. The controller receives
the reconstructed speed reference when the override is released.
The transition must not blend in the old limit again. An explicit
throttle override can have hidden that limit during the reference run.
Survey edges still
bound every new trajectory. The rolling sector beam carries separate
exit states into overlapping windows and generates later lines and
actions for each parent. It can retain a faster safe prefix whose
current continuation fails later. Only a complete replay can replace
the verified best run.

The Fair Play CUDA flying search also screens pace-loss windows before
its general sector pass. The driven trace identifies service braking
and lifts outside gear transitions. Vehicle speed and braking reach
determine the linked interval and the first gate beyond it. The pass
solves corridor lines with tapered joins, rebuilds their speed
envelopes and releases inherited pedal and gear actions inside the
interval. CUDA compares the exit split against the incumbent from
the same standing release. A legal intermediate checkpoint can seed
new successor lines. When an early gain fails before the exit, the
pass can locate the failure in an exact Rust replay and regenerate
the later line and controls while preserving the upstream proposal.
Faster legal exits enter full replay and can also receive a downstream
repair. `pace_windows` records screened policies, early gains, legal
exits, best split gain, repairs and matched improvements. The incoming
state for a failed fast branch comes from an exact Rust replay at and
just before its intermediate gate. The successor matches lateral
position, direction of travel and yaw at its entry. It uses smooth
joins to alternate corridor lines and regenerates pace using the
measured speed and calibrated torque in the engaged gear. CUDA checks
the intermediate gain again because a change ahead can affect the
controller's preview. Every legal early checkpoint enters the linked
exit comparison. A lost early split can be recovered at the exit.
The protected handover keeps the geometry already read by steering
and the speed caps read by transmission preview. It starts a newly
computed pedal sequence after the intermediate gate, paired with
regenerated geometry ahead. It also explores the incumbent's measured
clean entry when the faster entry has no legal successor, comparing
all candidates at the same linked exit. If the strongest legal exit
is still slower, one further wave rebuilds its continuation from the
observed state. All screens still start from standstill.

Set `record_replan_window: [start, middle, end]` in the request to
concentrate `route-record-search` proposals on one linked sequence.
The stations select the start of the regenerated controls and the
shape of the new line and pace. A focused trial hands control back
to feedback for the remaining lap and never overlays an inherited
pedal or gear event. Some trials solve a new line in the surveyed
corridor. Others raise the exit speed target independently of the
approach and apex. All variants use the route and vehicle inputs.
The complete course remains the qualification target.
The receipt can also return a `continuation_finalist` with its own
line and controls. This policy passed the same CPU and grip checks
and can be compared independently in the native fleet.

With the clearance argument present, an optional trailing list of
weaker lateral-grip multipliers, such as `0.99,0.985`, checks the
seed and every accepted improvement against those scenarios. The GPU
screens the nominal field. A shortlist containing global and spatially
diverse candidates is confirmed on CPU. A candidate must finish and
reserve the requested margin in every configured scenario.

`route-rollouts` with `measure_wheel_clearance: true` reports
`wheel_minimum_m` without requiring per-tick trace output. Read the
array in the native wheel order used by the calibration.

`route-recover-line SCENE REQUEST SEED WHEEL_AUDIT CUBIN|- MIN_WHEEL_CLEARANCE_M [--joint [SAFE_PREFIX]]`
uses a `route-clearance` native audit from the same survey and policy,
trimmed at the final timing gate. Rust groups wheel clearance shortfalls
by edge and distance, then builds smooth lateral displacements away
from the limiting edge with different lead distances and amplitudes.
The physical surveyed edges stay fixed. Launch, target speeds and
pedal edits are carried through exactly in the line-only mode. The
optional joint mode also caps explicit throttle or restores the
controller's pedals before the observed shortfall. It compares those
changes with and without a line adjustment and keeps the gear and
stability requests. Both execution paths evaluate the same candidate
field when a CUDA image is supplied. Joint mode reports CPU/CUDA
disagreements and returns the full CPU-qualified field for native replay.
Modeled candidates must pass the whole-route margin and the protected
split. The returned field can go directly to the native fleet.

Supply an optional native-qualified `SAFE_PREFIX` policy with the same
survey, calibration and launch. Rust finds a shared road row and edge
pair after the last observed edge crossing, at a boundary without an
active explicit control interval. It tries the faster policy's later
line, later action sequence and the two together. Each trial drives
continuously from the original release. The shared geometry at the
join does not guarantee that earlier state is identical, since
steering looks ahead. Validate the complete native drive.

The sport qualification scores elapsed time through the ordered gates
and uses native tyre contact and any configured protected split.
Steering, pedal and gear counts are reported as telemetry. The legacy
control exercise still requires its specified actions.

### Model-only line recovery and whole-corner shifts

`route-robust-line SCENE REQUEST SEED|- CUBIN|- MIN_WHEEL_CLEARANCE_M [SCALES [WAVES [MAX_LINE_SPREAD_M]]]`
uses the surveyed geometry and the calibrated native physics model.
Pass a policy as the seed to resume work on the same calibration.
Pass `-` for a cold start. Rust builds speed envelopes from fractions
of the calibrated lateral and longitudinal grip times gravity and
ranks the simulated policies across the configured releases and grip
scenarios. It takes no wheel observations from a driven pass.
The default comma-separated lateral-grip multipliers are 1, 0.99 and
0.985. The lower-grip models stress sensitivity to accumulated state
and tracking error. They are replay hypotheses for this calibration.
Every configured scenario and release must cross the protected split
and finish with the requested margin on all four wheels.

The optional line-spread limit compares the simulated body-centre paths
at the same surveyed stations. It measures lateral separation from the
nominal path. When a station exceeds the limit, the search proposes new
line and control policies in and around that span. CUDA screens
completion and wheel clearance. CPU finalists include trace comparisons
and must satisfy all three criteria. The search reports the largest
separation for the seed and final policy.

The live fallback compares staying in gear with requesting any legal
forward gear. Its 96-step longitudinal estimate includes wheel torque,
clutch interruption and the upcoming speed envelope. The stock-valid
RPM check and the requirement to finish the previous shift still apply.

The offline search starts near observed requests and throttle reopening.
It compares holding gear, other legal gears and earlier or later requests.
Trials include changes to the surrounding line, speed targets and pedal
timing. A gear timing win becomes the next reference at the current step.
With no win, or when that step's budget is used, the search goes from
five to two to one 16 ms tick. A search builds at most 512 gear policies
and no more than 96 per wave before scenario expansion. It ranks them
through the finish at each configured grip and keeps the protected split
and the four-wheel margin. CPU verification checks the requested tick
in the nominal trace before accepting a timed candidate.

Spatial edit field 8 still accepts an integer gear. It also accepts
`{"gear": 2, "tick": 1234}`. While the edit is active, a timed request
holds the current gear before the absolute zero-based physics tick and
requests the selected gear from that tick subject to the legality check.
The CUDA image for this policy format exports `resident_rollouts_v6`.
An optional `shift_model.gear_unlock_ticks` array gives the earliest
zero-based physics tick for each gear. An omitted array allows all gears
immediately. The automatic controller and saved requests share the
availability check. Cold-budget and robust-line plans export the array
for native replay, which checks selected and engaged gears before the
unlock tick. At 16 ms per step, tick 5000 is 80.000 s.

When a held gear exposes a wheel shortfall, recovery also widens
the approach speed search. It can replace open-loop pedal overrides
with ordinary speed feedback through the new profile while preserving
the gear request and other compatible control channels. The same
protected split and four-wheel margin apply to both gear alternatives.

### Changing the vehicle on a surveyed route

`export_fleet_calibration.py SURVEY ROUTE_REQUEST OUTPUT --car CAR --seed SEED`
exports a paused release, a Rust/CUDA scene and the route request
with the selected car's wheel geometry and shift calibration. Pass
`scene.json` and `request.json` from the output directory to
`route-robust-line`. Use the same seed with the native fleet's
`--settle-seed`. Calibration and the native trial share the three
preparation steps after cloning the settled fixture. The release
receipt records the start words. Pass it to the single-entrant
native trial as `--calibration-release OUTPUT/release.json` to
check every start word before advancing the clock. The request
includes every surveyed timing gate. A route time cutoff, if present
in the survey, is an explicit constraint on all cars.

The exporter reads static collision geometry with material IDs.
The wheel ray carries the ID of its nearest triangle into the tyre
and roughness calculations. Upward faces of verified static boxes
are triangulated from their native bounds and transform. The timing
gates and legal road edges come from the original survey.

Inflated tyre coefficients are read by wheel type and contacted
material. They supply the longitudinal and lateral force factors,
rolling resistance, force cap, slip divisor and lock multiplier.
The exporter includes the per-material longitudinal and lateral
wheelspin losses and each wheel's spin ramp. The Rust step carries
the prior spin and skid flags forward when calculating grip. The live
preview reads the ramp from the native wheel alongside its snapshot.
The roughness table is indexed by material, and crossing a material
boundary starts a new cycle for that wheel. Legacy scenes without
collision material data retain the single-surface model. Rebuild the
generated CUDA image alongside the host executable. The state now
includes previous speed for the launch latch and the host checks for
the compatible `resident_rollouts_v9` entry point. Use the archived
executable for archived images.

Throttle and service brake are independent in the controller,
action search, Rust/CUDA rollout and native forward replay. The
1.2 fixture calls the service-brake setter before the power setter
when both controls are active. The stock brake setter clears the
power fields and the forward power setter keeps the service brake.

`bolt_fleet.py --sport --long-route SURVEY --car "Falconer Yellowcar"`
spawns and clones the selected stock car in the 1.2 racing fixture.
The release receipt records its game name and native model file.
Planned alternatives should carry the inventory of measured wheel
offsets so the fixture can check the calibration against the live
vehicle. Historical ghosts retain the model that produced their trace.

The standard route scorer and full-route CUDA rollout accept up to
12,000 native ticks. CUDA checkpoints still use the original 6,000-tick
buffer and are enabled within that horizon. Native missions advance the
longer timing window in audited 3,000-tick blocks.

### Continuing the record search

The optional `FIRST_WAVE` after the weaker-grip scales selects the
zero-based starting wave. The default is zero. Use a different starting
wave when resuming from a saved policy to vary the proposal sequence,
radius and how many neighbouring driving events a window spans.
The receipt records `first_wave` and the absolute wave of each accepted
proposal, plus the number of event windows screened in every wave.
Resuming starts from the supplied policy and a fresh proposal stream.

In guarded record searches, Rust packs the road and edge arrays directly
into the CUDA field. Control-only candidates share the incumbent's
geometry in the device buffer. Controls still use their serialized
representation between the host and generated CUDA model. Scoring checks
the same timing gates and per-wheel clearance for every release.

### Full-route telemetry times

The native chase HUD appears on every fleet drive and displays
elapsed mission time, the target and the actual finish. Cold plans
use the selected car's nominal Rust rollout time. A saved-result
replay uses the selected car's recorded finish. Planned paths and
recorded future paths supply their own target when present.
`--target-time SECONDS` overrides these sources. A drive with no
available target shows a blank target until one is provided at
launch. Ordinary measurements run live with no video capture.
The synchronized ghosts and wheel path overlays can also run live.

The finish field stays blank until the camera car crosses every
surveyed gate in order. Rust interpolates the crossing on the original
16 ms samples and the HUD holds the resulting time. This field shows
the measured finish even when qualification rejects the run. The
receipt records both HUD times and checks the finish independently
against the native pose trace. Captures retain up to two seconds
after the finish so the latched result is visible when requested.

### Diagnosing steering oscillation

Compare the planned center, the driven pose and the manual reference at
the same route stations. Use the HUD time to locate the native sample,
then project each trace onto the ordered route. Compare changes in
horizontal heading separately from net heading, and inspect wheel
angle, pedal state and speed through the same spatial window.

In the 84.298908 s Fair Play film, the plan on the climb after 35.298 s
departs from its endpoint chord by up to 5.13 m. The corresponding
corridor midpoints depart by 0.69 m. The measured front-wheel angle changes
from 4.1 degrees left to 3.2 degrees right in about half a second. On the
finish straight after 78.594 s the plan changes heading repeatedly and
the driven line shows the same pattern at full throttle. After 19.138 s
the plan is a smooth arc and the live steering reverses direction.
Reconstructing pursuit from the archived body pose places its target
1.24 m left of the car's heading at 19.17 s and 0.23 m right at
20.19 s. The recorded edge-steering contribution was zero during the
reversal. The 47.138 s window has a milder tracking discrepancy before
the next braking event.

### Rebuilding the line during brake replanning

The archived climb carries the distinctive full-power stability policy
emitted by the brake replanner. That proposal family detected bends from
the product of speed and body yaw rate in the previous rollout, then
used steering sign to choose where to deflect the new line toward an
edge. Its bend detector could treat steering corrections as features of
the circuit. The survey was available throughout and supplied the limits
for those deflections.

The brake replanner now takes the intervention location and speed from
the trace. It solves for a world-space line through the measured corridor
over several approach and exit horizons derived from stopping distance.
The solve holds position and secants at the joins, constrains every
interior cross-section by the vehicle's wheel margin, and minimizes
tangent change per metre. It rebuilds caps and control options over the
changed span. Each brake trial requires a changed downstream line.
CUDA evaluates the resulting paths and controls together. The manual
lap remains the measured comparison for the native runs.

### Path-relative steering preview

The preview controller projects the vehicle position to the effective
line around the ordered route station. It samples the line in metres
and uses the sequence of signed tangent changes as its reference. The
feedback state consists of cross-track displacement, course error and
measured yaw rate. Near rest the course uses body heading, since the
velocity direction is unreliable.

The finite-horizon model allows yaw to build over each step. The solve
penalizes tracking error and steering effort, with a forward-weighted
reference turn that distributes the command across the upcoming arc.
The linear gains are computed at compile time. At runtime the same
Rust function supplies the wheel-angle target to the resident CUDA
model, CPU rollouts and the native 16 ms fixture. The existing wheel
lock, steer-rate constraints and wheel-clearance checks still apply.

Fair Play plan and scene receipts carry the `preview_tracking` flag.
The native `bolt_pair.arm` and `bolt_pair.fleet` commands accept and
report the same flag. Fresh Fair Play searches enable the mode and
require a CUDA image with `resident_preview_tracking_rollouts`.
Refinement and replay keep the recorded mode. Archived policies without
the flag continue to use the controller for which they were found.

For standing-start routes, set `preview_tracking` on the calibrated
scene passed to `route-cold-budget`. The CUDA image must contain
`resident_preview_route_rollouts` and `resident_preview_guarded_rollouts`.
The search receipt carries the tracking mode into the `bolt_fleet.py
--cold-result` drive. The fleet checks the armed mode and applies the
receipt's material mask to the loaded wheel contacts through the finish.

### Guide and dynamically realized trajectory

`road` in a Fair Play plan is the controller's geometric guide and
speed profile. A successful forecast overlay uses the positions
actually integrated by the calibrated Rust vehicle model. Passing
the ordered gates and surface checks currently qualifies completion
even when the model departs substantially from the guide.

Optimize the steering and longitudinal controls through the linked
sequence, with the vehicle model integrating the actual trajectory
from the measured release. Use the resulting positions, courses,
speeds and wheel footprints for qualification. Validate the motion
from approach through exit and over the complete native route. A
systematic discrepancy calls for investigating the model, controller
or control solve. Shifting the guide to compensate for known misses
or adding padding around them does not solve that discrepancy.

### Measured moving-sector review

`race-rollout route-joint-moving SCENE IMAGE SECONDS` accepts an
optional `review` field for a bounded comparison with an incumbent on
the measured entry. `gear` proposes skipping an intermediate downshift
when clutch coupling has yet to recover. The gearbox's calibrated RPM
limit decides when the requested gear can engage. `apex` proposes
offsets from surveyed curvature and wheel clearance. `continuity` fits
complete linked windows and tries a chord where the corridor permits
it. `finish` varies the supported guide on both sides of the physical
timing plane and also runs a Rust check through a downstream gate
placed one steering preview beyond the scored finish.

`linked_course` varies the fitted line on both sides of a scored
split. An already powered link also produces line proposals. The
solver pairs those lines with changes to the observed shift request
times, while retaining the existing pedals. Requests can move in both
directions and the calibrated gearbox still determines engagement. A
link with a throttle reduction and no braking episode also gets
full-power proposals on the refitted line. The same edge feedback and
matched gate and surface checks apply to every proposal.

The powered review also estimates where an observed run gains less
kinetic energy than the calibrated drivetrain and longitudinal model
predict after drag and elevation are accounted for. It uses that
estimate to place new approach, apex and exit fits around powered
corners. The fits preserve the existing joins and pedals and use the
surveyed wheel corridor. Candidate ranking still comes from the full
Rust and CUDA replays.

`clutch_downshift` compares opening the clutch at the observed throttle
lift and keeping engine braking until a downshift is eligible. The
spatial gear action `{"clutch_downshift": 1, "hold_open": true}`
holds the clutch and closes throttle on the way to the eligible shift.
With `hold_open: false`, the clutch stays engaged until that speed.
The action checks the target ratio at measured road speed alongside
the native RPM check. It waits for the selected gear to engage before
releasing the clutch and requesting full power. Existing boundary
feedback still applies. `review` uses the gear observed in the turning
zone and rebuilds the linked guide with the requested maneuver.

CUDA screens the field on the original gate range. The receipt includes
the incumbent and shortlisted Rust traces with policies, gate counts,
wheel clearance and steering contributions. Qualify candidates from
additional measured releases and use the native wheel and body checks
before selecting a policy. Geometry and scoring stay on the original
survey and timing planes.

A review evaluates the supplied incumbent unchanged before generating
alternatives. A cold moving search can therefore submit a freshly generated
policy to these comparisons without supplying a native motion witness.
Keep the initial survey-based search and every review under the same wall
clock budget when comparing with an archived policy.

For subsequent refinement of a joined policy, include the incoming
`handoff_prefix` with `keep_handoff: true`. Every proposal window now starts
at or beyond the shared steering preview. The solver rejects an incumbent
whose surveyed corridor or guide geometry disagrees with that preview.
The candidate continues to be scored from the actual entry, and the
receipt reports `handoff_shared_through` in survey stations.

`race-rollout route-joint-cutoff SCENE` ranks driven positions in a
surveyed distance range. The request supplies the observed-trace fields,
the `geometry`, and `nominal_m` and `tolerance_m`. It measures turns in
the guide and actual course on both sides over a speed-dependent
steering preview. `race-rollout route-joint-checkpoint SCENE` takes the
same observed-trace fields and the selected `checkpoint_gate` in the
ordered gate list. It exports the first full physics sample after that
crossing as a moving `entry` and compares its continuation with the
uninterrupted source run. The exported `model_state` includes the wheel
and drivetrain state, while `driver` carries the station and command
clock. Use that entry when refining the next overlapping window.

`race-rollout route-survey-sectors` reads a surveyed `geometry`, the
physical `timing_gate`, `start_m` along the survey, `window_m`,
`nominal_overlap_m`, `tolerance_m`, and reference `motion` samples from
standard input. Each motion sample has horizontal `position` in metres
and `velocity` and `speed` in metres per second. It ranks the survey cuts
using the survey and measured course over the steering preview. It
then finds the fewest windows that cover the full surveyed lap within
the cutoff score of the sequential choice. The receipt contains each
survey gate, its nominal offset, and the search intervals from the
entry. The final window stops on the original timing plane. Candidate
line coordinates still come from the surveyed geometry and solver.
