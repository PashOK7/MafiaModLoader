# Minimum-time driving architecture

The objective is a legal native finish from the surveyed route and a calibrated
vehicle in a cold planning budget of five to ten minutes. The 80.090697 s
Brubaker run is a native comparison. It is not a training input, an initial
trajectory, a brake schedule or evidence of a published category record.

The [development plan](AUTOPILOT_DEVELOPMENT_PLAN.md) records component
dispositions, implementation order and acceptance evidence.

## What the prototypes established

- The first joint cold experiment completed the model lap in 107.783 s. Its
  guide deviated by 7.02 m from the chord of the start straight. A legacy
  repair changed that policy before the 108.647 s native drive.
- Replacing the independently sampled straight offsets with feasible chords
  reduced the guide deviation in the same section to below 0.1 mm. The exact
  native replay finished in 103.171 s at 166.963 km/h on the timing line.
  It retained lateral oscillation. The fixed-plan Rust replay moved roughly
  0.6 m to either side of the start chord without using an edge correction
  or a steering trim. A straight guide alone therefore does not qualify a
  drive.
- Replacing only the tracking law with a velocity-course feedback probe
  added 1.384 s to Brubaker's offline release-to-finish time. The same
  probe on the archived Bolt/Countryside policy left the paved corridor
  after 20 of 46 gates. The diagnostic was removed from the runtime.
- The chord experiment screened 5,976 CUDA rollouts in 270.459 s of planner
  time. CUDA kernel and synchronization time was 243.968 s. Candidate
  generation took 2.112 s on the host. Moving that generator alone to CUDA
  cannot resolve the current throughput limit.
- The archived direct per-tick controller left the pavement even on runs
  with exact applied inputs. The later rolling controller sometimes took
  locally legal braking actions that stalled its run-up. The new design
  needs verified control execution and a meaningful downstream objective.

## Optimize controls and physical states together

A candidate carries independent steering, throttle, service brake and
clutch commands, plus handbrake and discrete gear requests. Use the
game's measured command semantics and actuator response. The
representation must preserve overlapping pedal inputs and short
native-tick actions, including full steering reversals.
The simulated state sequence is its trajectory. State includes body pose
and velocity, angular velocity, steering actuator state, suspension and tyre
state, four wheel contacts, engine speed, clutch and engaged gear. Gear
changes are discrete events where the native input contract allows them.
The objectives and constraints are evaluated on that state sequence.

The timed score is the elapsed time between the ordered scoring planes.
The standing run-up still starts at the measured release. Compare entry
speed only after a legal continuation through the first linked sector is
known. Enforce loaded wheel materials, native collision limits, gate order
and actuator limits. The preview of the achieved path, wheel paths and
braking in the game must come from the same rollout that was scored.

Parameterize controls in overlapping linked windows with coarse spline knots
through straights and more degrees of freedom around turn-in, braking,
apexes and exits. Add tick-resolved events for short steering corrections,
clutch engagement, handbrake and shifts. A straight can accommodate a
diagonal approach to the next turn. Measure unnecessary steering reversals
and lateral motion for the weaving regression. Use smoothness to choose
among comparably fast legal continuations and preserve faster feasible
manoeuvres with abrupt commands.

Keep the surveyed corridor, the guide and the predicted path distinct.
Treat every measured departure as a tracking error. Use signed lateral
distance at the same ordered guide station to compare the controller's
guide, the scored trajectory displayed in cyan and the native body path.
The audit applies no deadband. A timing difference along the line is a
separate observation. Compare the native displacement with the predicted
wheel clearance on that side to identify exhausted reserve before a
material rejection. This estimate carries the forecast's wheel geometry
and does not replace actual wheel or swept body collision checks.

Steering and the physical stopping calculation use the same active guide,
including lateral bias. The physical controller uses the native steering
lock instead of the legacy speed-derived angle cap. The existing per-step
steering rate still needs verification against the native actuator.
The final pedal command stays within the road-edge
limits after plan edits and recovery actions. Continue to regenerate and
score guide and commands together when the trajectory cannot be followed.
Require the tracking evidence alongside the lap time before promoting a
new plan. A finish alone does not qualify agreement with the line.

The independent joint search measures lateral error against the active
guide on each physics tick in CUDA and Rust. It records the largest
absolute deviation and the root mean square weighted by travelled
distance. Once the ordered gates and surface checks pass, the search
retains candidates that trade off peak error, weighted RMS and time.
It selects the candidate with the smallest maximum relative loss against
the measured best in each objective. Each tracking measure uses its
worst value across the matched releases. The
standing approach keeps its entry-speed comparison. Incomplete linked
prefixes retain the pace frontier and carry a separate low-error parent.
Complete candidates retain pace and accuracy challengers for revisions.
Rust confirms each retained final candidate on all matched releases
before comparing their trade-offs and exporting the winner.
The `MML_JOINT_RANK=pace` comparison uses the previous time-only order
on the same controller, route and release inputs.

The moving search can retain a separate parent for an intermediate
gate inside a linked window. The resident split kernel records its
crossing in the full-horizon rollout. Rust confirms passage along the
ordered route, and a later window can descend from a quicker prefix.
On existing CUDA images the search reruns a rotating subset through
the gate and accounts for those reruns in the work allowance. Under
`linked_frontier`, the final batch is sized to fit the allowance.
The exported pace winner scores through the full requested horizon.
The measured brake episode supplies gear-only changes and joint line
and gear trials. Gear changes use the legal gearbox controller.
Straight-line and temporary gear-hold proposals are paired where their
edited intervals overlap. Their individual variants can be combined
across successive descendants.

Generate new guide geometry within the surveyed corridor. Retain the
guide and its policy while evaluating each descendant. The experimental
shape archive protects one refinement parent. A replacement must finish
on the same releases and match or improve its measured shape in each
sector and joined passage, as well as its route score. Other search
branches may explore trade-offs. Use held-out native starts and the
fixed review witnesses before replacing an accepted reference.

The nominal state and control sequences are outputs of the search and
initial guesses for online planning. The executable driver is a policy
conditioned on measured vehicle and world state. Optimize and verify its
feedback and replanning alongside the nominal controls.

Use the nominal speed envelope to seed and diagnose candidate pace.
Longitudinal commands belong to the executable policy. With its
control span, geometry and initial observation fixed, changing the
nominal speeds must leave the accelerator and brake commands intact.
When a projected continuation needs braking, solve the command from
measured grip, wheel state and the required motion through the linked
exit. New independent joint searches carry a calibrated longitudinal
model. It reads guide geometry, current speed and yaw, wheel load and
tyre calibration, and the service brake ramp. Speed hints remain
available for proposal generation and diagnostics. Stored reference
drives carry their original controller for replay.

The first longitudinal model integrates the available braking work
over the measured distance to future curvature. A turn that exhausts
that work calls for service brake. The current turn and measured yaw
reserve lateral grip when computing pedal effort. The force model
uses calibrated static wheel load and speed-dependent aero load.
Qualification still needs the actual changing wheel loads, slip and
road banking in the feedback loop.

Direct collocation is an option for initializing a reduced minimum-time
problem. Use it to propose correlated steering, speed and boundary states.
The stock game's contact and gear transitions need qualification by forward
integration. GPU sampling of control policies can then explore both sides
of a bend, alternate braking approaches and useful exit states. Existing
racetrack optimal-control and GPU path-integral work inform these two
choices. [Minimum-time vehicle control study](https://portal.fis.tum.de/en/publications/minimum-time-optimal-control-for-vehicles-with-active-rear-axle-s/) · [GPU sampling of control policies](https://arxiv.org/abs/1509.01149)

## Closed-loop driving under uncertainty

- The offline search uses five to ten minutes to produce multiple feasible
  approaches and continuation values beyond the online horizon. Retain
  alternatives that matter when grip, starting state or available space
  changes. Search from surveyed geometry and calibrated vehicle
  observations. The owner's trace is held out for comparison.
- Each physics tick the Rust control loop observes the applied controls,
  timestamped pose and velocity, yaw, steering and wheel/suspension
  state where verified. It applies the first command of a fresh plan, or
  evaluates the bounded feedback of the previously qualified continuation
  at the measured state. Asynchronous short-horizon CUDA replanning updates
  the plan when useful, using remaining downstream time and reachable exits
  to discourage locally fast dead ends. Replan immediately when a measured
  disturbance or predicted conflict invalidates the plan. Check the
  observation age and feasibility before applying a result. The tick loop
  never waits for GPU completion and can choose a feasible braking or
  avoidance branch when continuations expire. Verify the input-to-actuator
  delay and measure reaction in physics ticks.
- Separate mapped disturbances from uncertain ones. Use surveyed mesh,
  material and native contact observations for permanent bumps, banks and
  grooves. Tram rails need measured wheel-level behavior in both crossing
  directions, across angles and speeds, before assigning any grip or
  contact effect. Independently estimate residual disturbances from the
  difference between predicted and observed motion. Sample plausible
  correlated disturbances and matched release variation during offline
  evaluation. The online controller sees telemetry available at that
  tick. It does not get the simulator's future random draws.
- Represent static wheel contact, swept body clearance and dynamic actor
  occupancy separately. In city mode, extrapolate several plausible
  paths for vehicles, pedestrians and trams from current game observations.
  Treat occlusion and observation age explicitly. Check time-indexed
  body overlap and wheel traversability independently. In a blind crossing
  the driver must retain a viable stopping or yielding option. In a
  closed race the timed objective favors a fast legal run, with measured
  finish rate and pace distribution across hidden realizations. In city
  mode clearance, right of way and a reachable stop constrain the goal.
  Both modes use the same Rust planning and actuator interfaces.
- Test isolated disturbances and repeat native runs over held-out
  releases. Record the fastest legal run, median, tail and legal finish
  rate separately. Compare the same offline plan in replay, feedback and
  online replanning modes to attribute gains. In live city tests also
  measure contact/near-miss rates, recovery and observation-to-command
  latency including p95, p99 and deadline misses with rendering active.

Robust sampling-based model predictive control provides a reference
for the online formulation. Its assumptions and compute budget need to
be verified for the game. [Robust Model Predictive Path Integral Control](https://arxiv.org/abs/2102.09027)

## Use CUDA for throughput

1. Generate a wide population using a reduced vehicle model calibrated from
   native data. Preserve multiple reachable exit states with different
   speeds, position, course, yaw, tyre state and gear. Retain states whose
   verified continuation can repay a slower split.
2. Refine several independent linked windows together on GPU with adaptive
   sampling in control space. The reduced model allocates expensive checks.
   Measure whether it keeps exact-model winners in its shortlist on held-out
   cars and routes before increasing its pruning authority.
3. Use the existing contact and drivetrain model for a separate, large
   batched forward check. Verify complete candidates from their own
   stationary releases. Prefix proposals or coarse boundary states do not
   confer qualification. Keep the standing run-up fresh for every checked
   trial.
4. Keep surveyed geometry, tyre tables, candidates and scores resident.
   Move sampling and ranking to the GPU where measured transfer or host
   serialization cost justifies it. Profile branch divergence between early
   failures and long survivors before introducing compaction or persistent
   queues. Measure candidate count, actually simulated physics ticks, their
   fidelity, time to the first qualified lap and best qualified time within
   both budgets. [NVIDIA CUDA Best Practices](https://docs.nvidia.com/cuda/cuda-c-best-practices-guide/index.html#data-transfer-between-host-and-device)

### Parallel search and scheduling

The resident kernels already score independent candidates in parallel.
The host still waits at dependent round boundaries, and a batch that
contains only one window may leave capacity unused. Physics ticks
within one rollout remain ordered. Expose concurrency across independent
control proposals, uncertainty scenarios and linked windows whose entry
states are ready. Keep dependent stages ordered where the next candidate
needs a predecessor's result.

Use a bounded Rust CPU worker pool for independent preparation, ranking
and high-fidelity checks. Keep GPU submission asynchronous and reuse
resident scene data and batch buffers. While the GPU scores an earlier
batch, workers can prepare queued independent work. Compare batching with
compatible horizons against mixed-length batches, and evaluate device-side
compaction if early terminations leave execution lanes idle. Multiple
streams or larger batches are options to measure on an otherwise identical
workload.

Tune batch size and the amount of work in flight on the actual machine.
Offline, target the highest useful physics throughput and best legal lap
within budget. In the live game, bound dispatch duration and leave
rendering and command delivery enough time to meet their deadlines.
Record completed physics ticks per second, active lane and memory
behavior, CPU/GPU idle periods, stress-test frame times and replanning
deadlines. Report the scaling curve and compare winning plan quality at
equal budget. Utilization is a diagnostic alongside these results.

### RTX acceleration experiments

The development machine reports a GeForce RTX 3070. Keep native scoring
and geometry semantics independent of the acceleration backend. Divide
the benchmark into geometry, vehicle dynamics, proposal/ranking, scene
updates and dispatch. Compare total search time and live deadline misses
on the same traces with the game rendering.

Bring up both paths while designing the resident scene and candidate
interfaces, then exercise them in the first integrated driving slice
with independent reference comparisons. Full-route benchmarking qualifies
their use at scale. The development plan specifies the entry and exit
checks for each stage.

- RT cores through OptiX accelerate triangle ray tests and acceleration
  structure traversal. Benchmark batches of static ground and visibility
  queries first, with resident static geometry. Compare native hit order,
  material IDs, normals, distances and seams. A ray is not a swept tyre
  or body shape. Retain the native narrow phase or verify an equivalent
  sweep, and size dynamic BVH updates against a simpler grid and swept
  bounds for traffic. Include dispatch, synchronization and update costs.
  [NVIDIA OptiX](https://developer.nvidia.com/blog/how-to-get-started-with-optix-7/) · [RT core operations](https://developer.nvidia.com/blog/?p=11872)
- Tensor cores accelerate dense matrix multiply and accumulation. Try a
  batched reduced-model surrogate, continuation scorer or proposal
  generator on telemetry and simulation data. Compare FP32 with accelerated
  modes, checking retention of full-model winners, missed feasible exits
  and quality after exact validation. Contact branching, stock drivetrain
  integration and ordered gate tests remain on their qualified paths.
  Small live batches need separate latency tests.
  [NVIDIA cuBLAS documentation](https://docs.nvidia.com/cuda/cublas/)

## Verify before driving in the lab

The first controlled slice covers a straight, its transition and two linked
turns. Compare the same surveyed corridor, vehicle and entrance state in the
current and new models. This controlled slice may isolate a measured entry
state for diagnosis. Full qualification still simulates from the release.
Audit actual lateral deviation and steering reversals on the straight, early
turn-in and wheel clearance, and exit speed and time through the following
gate. Extend the test across the full route and fresh release samples.

Only stage a native drive after the archived CPU and CUDA rollouts agree on
gate sequence and contact legality and the offline motion audit passes.
Test Brubaker and a second vehicle in Fair Play, and a standing start on
Countryside with a different road shape and wheelbase. Display the manual
ghost on the Fair Play start plane and verify all four animated wheels.
Compare actual native elapsed time and measured wheel paths. Keep the current
experimental planner separate until it demonstrates an improvement under
these checks.

A record claim needs the accepted category rules, including the build,
vehicle, course, timing, inputs and permitted tooling, and a reproducible
native witness. A minimum found by sampling is a candidate record time.
