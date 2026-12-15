# Autopilot development plan

The deliverable is one Rust driver that plans a record attempt on a closed
course and drives through changing traffic in the game. It uses a cold CUDA
optimizer, live state feedback and bounded online replanning. RT and Tensor
cores are part of the initial pipeline design. Their first prototypes
precede the first integrated driving slice. The current
[architecture](JOINT_RACE_ARCHITECTURE.md) describes the design. This plan
defines the sequence of work and the evidence required to advance.

## Current checkpoint

The active work is the native Fair Play slice in stage 2. Its rolling
kilometre uses an actual upward 190 km/h crossing as the search entry.
The scored portion starts at the physical timing line and ends 752.452 m
later. The [current native control](JOURNAL.md#fair-play-transition-into-the-second-sector)
reached that plane in 19.513 s at 144.40 km/h during a clean drive through
the second-window finish. It crossed the timing line at 205.85 km/h.
The archive reached the first-sector plane in 19.223 s at 146.51 km/h.
The [fastest clean native sector](JOURNAL.md#fair-play-first-sector-target-at-15000-evaluations)
remains 19.383 s at 143.14 km/h. Match this earlier policy against the
current control before choosing the next search parent.
The held-out manual segment took 19.716 s, with a 198.181 km/h timing-line
crossing. Keep the 20.111 s film as the visual
regression. The [five-minute cold search](JOURNAL.md#fair-play-five-minute-cold-rolling-kilometre)
completed a clean 19.724 s native sector. It remained 0.154–0.198 s
slower on matched model entries. Retain the original kilometre as a
split when extending the search horizon from the frozen moving entry.

Stage 2 has three registered asphalt fixtures, standalone OptiX and
Tensor results, an offline continuation comparison, and a native
next-tick brake check. The OptiX map matched the tested CUDA ray
outputs and gained consistently only on Forest. Correlated manoeuvres
improved short-window completion counts with similar yield from the
FP32 and Tensor decoders. The native brake check confirmed 43 commands
at the next physics step across all three routes. Its longest foreground
check was 2.01 ms. These native tests used saved policies. Brubaker's
103.589 s lap records the brake intervention on the archived chord
policy. In the active tests the base policy handled the sampled windows
and no background result was selected.

The standalone 64-bit Rust/CUDA worker scored 72 archived moving
observations across the three routes and rejected reordered requests
and scene-version mismatches. Its observed-preview kernel now uses
the native guard's source station, phase, pedal state, edit cursor
and relative controls. First commands matched bit for bit in 540
paired candidate evaluations, including 108 off-asphalt outcomes
rejected on the same tick. The two Bolt fixtures matched position
through 16 ticks. The maximum measured Fair Play position difference
was 0.0611 mm. In separate native tests the existing guard stopped
all three cars during a sustained stall on allowed wheel materials.
The guard's clearance is a model measurement in these receipts.

The opt-in native CUDA probe exercised delivery on all three routes
with rendering enabled. Its background thread sent a measured
observation to the 64-bit worker and the foreground guard rechecked
the selected correction against the newer state. The probe dropped one
request and delayed one genuine response. Each lab rejected that late
response and applied the next qualified correction once. In all three
cases the native brake state changed to the selected 0.18 command, with
throttle closed. Successful replies were 16.3–48.5 ms old at acceptance
and were one to three source ticks old. This probe exercises one
correction on a saved policy.

The [native actuator audit](JOURNAL.md#2026-12-01--isolated-native-actuator-audit)
adds 45 Mafia 1.2 probes on the three asphalt routes. Their secondary
steering reached the native lock in one tick in both directions
through 70 km/h. The engine accepted overlapping throttle and brake,
clutch disengagement and recovery, an eight-tick handbrake application,
and upshift and downshift schedules. The
[follow-up](JOURNAL.md#2026-12-01--launch-latch-calibration-and-forest-body-contact)
adds the launch-latch transition to the shared Rust/CUDA model and
verifies it with archived and new native inputs. The rolling Forest
discrepancy is localized to native body contact. The model agrees with
the game before the collision even when all loaded wheel materials
remain allowed.

The [first native full-route drives](JOURNAL.md#2026-12-02--first-native-drives-of-the-survey-only-plans)
ran the ten-minute survey-only plans through the existing Rust feedback
driver. Each crossed every ordered gate in its first run. On a fresh
Countryside release the same plan contacted scenery and left the
allowed wheel surface before gate 13. Fair Play finished in 98.854 s,
18.764 s behind the manual reference and 0.023 s behind the model run
from its measured release. The pace gap makes linked trajectory and
control search a separate problem from improving tracking.

## Current execution order

Use the full-route pace and legality receipts to prioritize shared defects.
The [Fair Play comparison](JOURNAL.md#2026-12-02--whole-route-pace-priorities)
puts a slower split in 38 of the 40 timed intervals after the linked
refinement. Use local experiments as regressions for a diagnosed
mechanism, and measure its effect over the whole route before promoting
a change. Advance each stage when its model, control, legality and
latency checks pass. Beating the manual lap is the final native pace
check in [stage 6](#6-qualify-the-record-attempt-and-retire-superseded-paths).

Open work in stages 0 and 1 still includes geometry, actuator and
clearance qualification across cars and routes. Use the ordered Fair
Play review below to resolve the current stage 2 regressions before
extending the scored sector. Each item must have a repeatable witness,
a mechanism-level change and a matched native comparison. Scope
production decisions to surveyed geometry, calibrated dynamics and
measured state. Treat the pictured corners and times as regression
witnesses.

### Fair Play rolling-sector review

1. **Run-up join at 190 km/h.** The source and continuation guides
   agree at the measured crossing but a bump in the continuation
   enters the steering preview abruptly. Join the two profiles over
   physical distance in the surveyed corridor, with continuity of
   heading and curvature through the overlap. Require a smooth
   steering trace across the handoff, the same native release, the
   retained timing-line crossing speed, and a legal full sector.
   The [native join comparison](JOURNAL.md#fair-play-six-frame-review-and-rolling-handoff)
   passes on Fair Play. Use the joined policy for the wheel prediction
   comparison in item 2 and keep the three measured-entry checks when
   generating a new approach.
2. **Forecast wheel paths at 5.582 s.** The film draws the original
   standing forecast even though the game switches profiles at its
   own 190 km/h crossing. The recorded lateral body-to-forecast
   separation at the frame is 0.761 m. Drive the display and the
   comparison from the same observation and active policy, and
   compare each actual wheel contact with its predicted contact at
   the same tick and physical progress. The [native comparison](JOURNAL.md#fair-play-rolling-wheel-forecast-and-sector-controls)
   passes on Fair Play. The maximum separation was 1.53 mm at the
   same tick and 1.48 mm at the same projected guide station.
3. **Gear reversals near 8.782 s.** The film shows first requested
   to second at full throttle, followed by another downshift to
   first. The 19.688 s replay retained first through that interval.
   Record requested and engaged gears, clutch recovery and elapsed
   time. Give a clean downshift followed by sustained full power a
   matched trial on a jointly rebuilt approach and exit. Exercise
   the shared decision on other linked turns before closing it. The
   [Fair Play comparison](JOURNAL.md#fair-play-rolling-wheel-forecast-and-sector-controls)
   verified 3 to 1 and sustained power with the incumbent geometry.
   Rechecking the combined inside and finish fit restored the direct
   shift after the changed line advanced the original downshift. The
   later 2 to 3 to 2 sequence and other routes still need matched trials.
4. **Inside line at the right-hand kerb after 11.310 s.** Check
   whether the planner offers the inside route, which wheel or body
   constraint rejects it, and how its exit compares. Rank with
   calibrated grip, the legal kerb surface and the swept collision
   volume. Compare through the next turn as well as over the sector.
   The [native inside fit](JOURNAL.md#fair-play-rolling-wheel-forecast-and-sector-controls)
   moved the car 0.55 m toward the right-hand kerb and improved pace
   on three measured entries. Use this branch for further route and
   car qualification.
5. **Center running and another weave around 13.358 s.** Find why
   the guide holds the center then changes direction on the
   approach. Compare the joined line, predicted motion and native
   steering on the same release. Require a continuous path through
   the next bend and a physically useful lateral move. The matched
   linked fit gained about 0.09 s and slightly reduced the guide's
   counterturn. The subsequent inside fit reduced the native course
   counterturn from 2.33° to 1.17° through the photographed approach
   in the final combined run.
   Keep both the guide and realized course checks for qualification.
6. **Rightward steering around 17.678 s and braking near the
   finish.** The frame itself shows full throttle. Later brake
   commands coincide with the road guard. Attribute the rightward
   command to guide, feedback or the guard, then jointly plan the
   approach, finish and usable downstream continuation. Check exit
   speed, wheel and body clearance and the same physical finish
   plane. Keep the preview's terminal behavior independent of where
   scoring stops. The [native comparison](JOURNAL.md#fair-play-rolling-wheel-forecast-and-sector-controls)
   confirmed zero late guarded brake ticks and 137.94 km/h at the same
   finish in the combined policy. The earlier rightward command follows
   the steering preview of the active guide. Keep that part of the shape
   review open.

### Overlapping moving sectors

Plan one kilometre from the current observation. The nominal next
checkpoint is 300 m before the current finish. Choose a driven survey
section within 150 m of that checkpoint, preferring a clear steering
preview with low heading change in both the guide and the realized
course. Start the next one-kilometre search from this checkpoint. The
overlap adapts to 150–450 m and keeps the finish of a provisional plan
away from its committed boundary.

Carry the full vehicle state and absolute command tick across the
checkpoint. Preserve the committed prefix and the geometry already
inside the incoming steering and braking previews. The energy preview
uses the measured brake response and the guide's distance and curvature.
Carry its furthest read over the committed ticks into the next search.
Jointly replan the remaining overlap and the extension. Compare a
resumed unchanged plan against uninterrupted
motion. On a replacement, verify the first controls, retained prefix,
wheel legality and next finish before accepting the branch. Keep the
accepted predecessor if every candidate fails. Require consecutive joins
and a continuous native replay before an unattended long run. The first
[repeated sector check](JOURNAL.md#fair-play-overlapping-sector-checkpoints)
passed both joins in the game. The composed drive later reached a
prohibited wheel material, so full-route clearance remains open.

The [survey-based Fair Play layout](JOURNAL.md#fair-play-full-route-sector-layout)
has six windows to cover the 3,656.760 m from the rolling release to
the physical finish. The manual lap informed the straightness of the
cutoffs. Generate the trajectory from the survey and vehicle state,
then recheck the selected joins on that trajectory.

The [five-minute sector pilot](JOURNAL.md#2026-12-04--fair-play-sector-pilot-and-checkpoint-cursor)
exposed a stale action cursor in the first checkpoint replay. The
shared CPU moving rollout now resolves the cursor against the candidate
policy at the captured phase, matching CUDA. The same checkpoint
now matches its uninterrupted trace for every tick to the sector finish.
The next window also exposed a brake-preview dependency beyond the
retained steering guide. The corrected two-window chain preserves the
complete first checkpoint even in a replay from the original release.
Use that comparison at each cutoff, then check the assembled drive
against the native wheel materials and body contacts before the six
one-hour windows.

The full pilot passed from its original capture and exposed a native
material violation from a fresh 190 km/h capture. The forecast from
that live state predicted the same failure. Use independent measured
releases to qualify candidate selection, with a clean whole-route
incumbent for each release before the overnight refinement.

The repeated Fair Play test exposed a body impact on an otherwise
legal wheel path. Candidate shortlisting now checks the predicted
body sweeps against the contact geometry. The clean 86.471252 s
native baseline, five measured releases and the complete survey
body audit qualify the six one-hour Fair Play refinements. Keep the
successful whole-route policy unless the replacement reproduces all
five releases and passes the full surveyed body check.

The [overnight Fair Play result](JOURNAL.md#overnight-fair-play-result)
improved the native time to 86.345023 s with a clean finish. The
gain was 0.054 s on the same captured release. The accepted changes
came from the final two windows. The earlier local winners did not
survive full-route pacing or clearance checks.

#### Owner-led sector review

Use the 86.269849 s recording as the review baseline. Work through
the owner's reported defects in lap order, one sector at a time. Use
the HUD lap time to locate the first reported behaviour in telemetry.
Give the active sector five minutes of search from a measured entry.
For a work-matched comparison, use `work_trials` to count candidates
and record elapsed time as a measurement. The `linked_frontier`
experiment counts intermediate-gate evaluations inside the same
allowance and trims the last batch to fit it.
Keep the accepted prefix and the rest of the lap in place. Extend the
editable window into its overlap as needed to carry steering, braking
and exit state across the join.

Fix the shared driving or search mechanism identified by the evidence.
Derive its decisions from geometry, measured vehicle state and calibrated
physics across routes and cars. Use the reported location as a
reproducible test. Compare the sector before and after the fix on matched
entries through the exit. Replay the assembled lap for regression checks
while confining optimization to the active sector. Review the measured
result with the owner before moving to the next reported defect.

1. **Start-line approach.** Compare a smoother position and heading
   transition from the same moving state. Measure time and speed at
   the line and pace through the first turn. Keep a faster sector
   proposal pending if it loses on other measured releases.
   A smoother opening reached the timing line marginally faster on
   the filmed entry. Two other entries lost over a second at the
   linked exit, so the opening geometry stays in review.
   Replan the linked first corners independently from each measured
   approach, with brake onset, gear and line free to change together.
   Score at the same exit so changes farther ahead do not determine
   the verdict on the opening.
   The [matched start test](JOURNAL.md#matched-fair-play-start-weave-test)
   found a 0.3 ms difference on the filmed input after independently
   replanning both lines through the legal exit. Stability of the first
   downshift and exit gears across measured states still affects the
   comparison. Qualify pace across the held-out states before promoting
   a new start shape.
2. **Temporary upshift.** Replay a gear-only alternative with the same
   guide and pedals through the following acceleration. Measure the
   commanded gear, engaged gear and time at common survey gates
   against the baseline and the manual ghost. Validate the composed
   lap because the same downstream policy can react differently to
   a faster arrival.
   The shorter hold passed the scored native sector and six full
   model replays. Full native promotion still needs the finish.
3. **Hairpin and following acceleration.** Measure exit speed and
   score to the end of the observed full-power run, with a further
   check through the next link. Re-evaluate the accelerating gears
   when a different exit reaches the shift region at a different
   speed. The [hairpin review](JOURNAL.md#fair-play-hairpin-exit-through-the-following-acceleration)
   measured a clean gain on all seven recorded releases after that
   second control review. The [rotation review](JOURNAL.md#fair-play-hairpin-line-braking-and-rotation-review)
   improved the exit further by requesting first earlier and refitting
   the line. The native exit is 4.65 km/h below the manual ghost at
   the same plane. The [coupled rotation trials](JOURNAL.md#fair-play-braking-rotation-and-following-link-pace)
   generated more sideslip and lost time through the acceleration.
   The speed gap at the hairpin exit remains open. Score any further
   change at the exit, through acceleration, and through the next link.
4. **Entry to the next link.** Let the active window change position,
   heading, braking and exit speed together into the next overlap.
   Score through the linked exit so a fast local split cannot hide
   lifting or braking beyond the cutoff.
   The [link audit](JOURNAL.md#fair-play-braking-rotation-and-following-link-pace)
   located 0.703 s of manual gain between the end of acceleration and
   the next linked exit. The refitted continuation gained on all eight
   model inputs with the hairpin preserved. The native run held full
   power through that link and gained 0.435 s over the previous drive.
   It led the ghost by 0.055 s at the linked exit and trailed by 0.099 s
   at the next guard. Use the
   documented [first-sector evidence](JOURNAL.md#fair-play-first-sector-entry-shifts-and-linked-exit)
   for the next geometry comparison.
   It led the manual ghost by 0.174 s at the formal first-window exit
   and trailed by 0.409 s at the linked exit. Use both measurements
   from the [native split](JOURNAL.md#fair-play-first-sector-native-split-against-the-ghost)
   to check the handoff.

### Stage order

0. **Qualify reference geometry and driven line before tuning lap pace.**
   Reproduce the [Fair Play weave at 85.094 s](JOURNAL.md#2026-12-02--fair-play-reference-geometry-and-trajectory-qualification)
   and the earlier straight-line tracking regression. Keep the physical
   pavement bounds, reference guide and ordered gate mapping separate.
   A change in the width of a connected cross-section must preserve the
   freedom to drive straight or take a justified diagonal. Regenerate
   the line, speed targets and linked controls from measured releases.
   Verify each witness in the game and use the Countryside and Forest
   fixtures for shared changes. Compare survey, prepared reference,
   guide and driven path across every ordered interval on all three
   routes. Keep the standing approach in the audit. Record the spans
   refined by search and the spans inherited from a seed. Use lap times
   for diagnosis until the measured planned-line and driven-line
   defects pass these checks.
   The [cross-route rule](../AGENTS.md) forbids production fixes tuned
   for a single corner, car or route. Use a local witness to reproduce
   a general mechanism. Hold the physical corridor, releases, scored
   gates, baseline, metrics and acceptance criteria fixed in comparisons.
   Qualify shared fixes over all three routes and more than one car.
   The [survey-reference experiment](JOURNAL.md#2026-12-02--shared-joint-search-reference-and-cross-route-rule)
   separates the guide reference from the physical gate witness and
   interpolates lateral changes in metres. It remains opt-in through
   `MML_JOINT_SURVEY_REFERENCE=1`. Its Fair Play run improved the
   approach, added variation in the timed path and reached 25 of 52
   gates. Forest's actual line added variation. Keep this stage open
   until whole-route tracking and legal completion agree on independent
   measured releases.
   The [tracking-informed seed trial](JOURNAL.md#2026-12-02--tracking-informed-whole-route-seed-profiles)
   generated a clean Fair Play demonstration on a fresh release with
   the original gates and surface checks. It is an opt-in whole-route
   proposal family for visual review and repeated cross-route checks.
   The visual review adds three witnesses for shared proposal coverage.
   Carry the exit state through the setup for the following bend,
   score near-boundary lines against exact swept body and wheel
   geometry, and offer shallow paths across legal kerbs through
   linked bends. Use the manual drive as evidence that these manoeuvres
   are feasible. Let surveyed geometry and calibrated motion determine
   the generated line. Rank this review by the forecast line and
   preserve complete legal rollouts with the existing controller.
   Keep the clean route as a control.
   The [corridor-chord trial](JOURNAL.md#2026-12-02--geometry-only-review-of-chords-through-linked-bends)
   adds opt-in whole-route proposals for shallow passages through
   linked bends. Keep the standing route regressions, early lateral
   preparation and exact swept wall clearance open.
   The [continuous fit](JOURNAL.md#2026-12-02--continuity-between-straights-and-turns)
   lets the line change on both sides of a join. Use the three
   latest cyan witnesses and the whole-route measure to compare
   its forecasts against the clean chord witness.
   The [continuous fit with endpoint coverage](JOURNAL.md#2026-12-02--continuous-fit-with-endpoint-coverage)
   reduces counterturn in all three windows and preserves a shallow
   kerb passage on two measured Fair Play releases. The selected
   forecast completed the native drive on permitted wheel materials.
   Keep the option experimental. Diagnose the Countryside surface
   loss after gate 7, qualify the Forest proposals within the native
   fixture, and repeat the standing approach and clearance checks.
   The [continuous feasibility targets](JOURNAL.md#2026-12-02--continuous-feasibility-targets-at-route-branches)
   remove the inherited Countryside junction excursion. A clean
   feasibility field starts full-route refinement immediately.
   Compare the exported plan and driven trace across the surveyed
   corridor. The latest clean Countryside plan still uses mostly
   the central half of the road. Investigate the rejection and
   slower pace of wider proposals with the linked controller.
   The [control potential audit](JOURNAL.md#2026-12-02--control-potential-before-shape-ranking)
   found that all four wider finalists still carried a standing
   feasibility speed target through most of Countryside. Treat
   their elapsed times as completion evidence. Compare geometry
   families after comparable refinement of speed, braking and
   steering, with approach, apex and exit generated together.
   Keep the remaining changes of heading in long curves open
   for geometry review.

1. **Qualify the vehicle commands and offline search coverage.** Measure
   native actuator response in isolated input experiments. Use those
   measurements to calibrate Rust and CUDA, then compare the manoeuvre
   families in [stage 2](#2-build-the-replacement-on-one-demanding-slice).
   Show that each family can be generated, scored and exported at the
   required tick resolution. Record where candidates are excluded and
   why. Check model agreement against independent native captures.
   Attribute throttle and service brake across the whole route.
   The latest Countryside native comparison still contains
   straight-line brake commands, inherited feasibility pace and
   metre-scale tracking errors. Prioritize a matched comparison
   of linked line and actuator changes at the recorded entries
   before expanding the geometry ranking experiment.
   Record inherited speed targets, feedback interventions and
   independently searched commands in the same decision receipt.
   Before retiring a geometry family on pace, give it a comparable
   control proposal field on matched entry states. Qualify resulting
   policies through the linked exit and full-route releases.
   The [matched control stage](JOURNAL.md#2026-12-02--matched-control-search-for-distinct-guides)
   is available in cold search with `MML_JOINT_MATCHED_CONTROLS=1`.
   It gives every distinct guide with a clean initial full route
   the same actuator profiles where the original guides differ.
   The standing release is identical across a field. Full-route
   CUDA replays and Rust confirmation apply the existing legality
   checks. Use the exported family policies for independent starts.
   Keep this stage experimental while comparing the cost of the
   full-route field with the existing moving-entry experiment.
   Keep the six long arcs with matched full-throttle witnesses and the
   legal kerb pass in the command coverage receipts.
   Use the [accepted Fair Play geometry witness](JOURNAL.md#2026-12-02--brake-attribution-on-the-reviewed-fair-play-line)
   as the shape control for the next command experiments. The current
   replay brakes in five of the long arcs covered at full throttle by
   the manual witness. Carry those arcs and the linked exits into the
   stage 2 comparisons. Preserve the whole-route shape and legality
   checks when comparing the replanned continuations.
   Discover sustained accelerator lifts and service braking from the
   autopilot's own drive over the entire lap. Regenerate approach,
   apexes, exit, speed envelope and commands together. Keep the speed
   envelope as a proposal input. Require identical pedal commands
   when only the nominal speed changes on an executable full-throttle
   span. Try full throttle for the complete linked window and for
   shorter powered spans on identical moving observations. If full throttle
   cannot improve the linked exit and complete route, keep the reference
   policy until a state-conditioned braking continuation is qualified.
   For that continuation, solve service-brake effort every tick from
   current wheel loads, slip, available grip and the planned turning
   demand. Validate deceleration and control through the linked exit
   with the native vehicle. Check independent standing releases
   before promotion. Compare the selected results against manual
   throttle witnesses after search. The experimental `route-joint-throttle`
   command implements this comparison without manual input. The first
   Fair Play check found seven of the 15 witnessed intervals and
   reproduced one gain in the game. Earlier entries returned the same
   seven. Full linked spans subsequently matched 11 of the 15 manual
   witnesses in the model. The [linked power audit](JOURNAL.md#2026-12-03--nominal-speed-and-explicit-pedals)
   verified one 243 m span in the game. Extend the independent policy
   through the remaining intervals and qualify per-tick braking on
   required braking passages. Verify combinations through native
   linked exits before increasing the whole-route search budget.
   The [linked full-throttle trial](JOURNAL.md#2026-12-02--linked-full-throttle-proposal-coverage)
   found complete proposals on all three fixtures. The enabled
   Fair Play and Countryside searches returned slower finalists at
   equal short budgets. Keep the extra family opt-in. The
   [Fair Play tick audit](JOURNAL.md#2026-12-02--matched-fair-play-rollout-divergence)
   traced the largest gap to a spatial pedal interval whose exit the
   car barely reaches. The observed rollout now preserves the four
   roughness streams. The [speed-based brake release trial](JOURNAL.md#2026-12-02--speed-based-brake-release-through-linked-bends)
   clears the near-stop case on the same releases and has clean
   native witnesses on Fair Play and Countryside. Keep the
   proposal opt-in. The 55-second comparison below
   produced seven-release finishes on Forest and a single clean
   native witness. Continue testing independent releases.
   The [shape and pace comparison](JOURNAL.md#2026-12-02--measured-shape-and-pace-frontier)
   keeps complete rollouts on a two-objective frontier and seeds
   later refinements from a smoother result. It improved the paired
   native Countryside result and supplied clean diagnostic runs on
   Forest and Fair Play. Keep the option experimental. Compare
   finalists on additional measured releases before promotion.
   Preserve the accepted Fair Play shape as the
   comparison, including the junction windows and the kerb passage.
   The [independent release audit](JOURNAL.md#2026-12-02--independent-releases-and-local-trajectory-measurements)
   checked six new Fair Play, nine Countryside and seven Forest
   releases from the native archives. Every Fair Play alternative
   widened the kerb passage on the paired releases it finished.
   The whole-route shape control also missed one held-out finish.
   Carry the local witnesses into proposal selection. Preserve
   distinct linked approaches and compare the entry, passage and
   exit states on common releases. Generate the windows from
   surveyed route geometry for shared search. Keep the fixed Fair
   Play examples as review evidence. Reserve further measured
   releases for qualification after the next search change.
   The [protected refinement parent](JOURNAL.md#2026-12-02--protecting-the-refinement-parent-from-local-regressions)
   keeps a refinement source while exploratory policies continue
   to vary geometry and controls. Tracking error may change the
   speed proposal. Derive new guide geometry from the survey and
   explicit geometry proposals. Qualify changes to the accepted
   reference on separate measured starts and the fixed witnesses.
   The [matched slot comparison](JOURNAL.md#2026-12-02--matched-cost-of-the-protected-refinement-slot)
   keeps local shape measurements and archive rules active in both
   searches. `MML_JOINT_PROTECTED_SLOT=0` returns the refinement slot
   to normal parent selection. Both treatments retained the same
   protected policy in all three archives. The slot changed which
   local trade-offs the search discovered. Its benefit depends on
   the measured continuation. The [selective slot trial](JOURNAL.md#2026-12-02--selective-use-of-the-protected-refinement-slot)
   gives the protected parent a slot in windows where a matched
   replay supplies a local advantage. It found opportunities on
   Fair Play and Countryside, with most comparisons using an
   archived pace leader. The [paired continuation trial](JOURNAL.md#2026-12-02--paired-continuations-from-a-shared-measured-entry)
   gives the ordinary and protected families the same measured
   moving state. It records linked exits, the following gate and
   legal completion from separate parked releases. The
   [tick audit and six additional windows](JOURNAL.md#2026-12-02--brake-interval-divergence-and-new-paired-entries)
   tie the large timing errors to near-stop spatial brake intervals
   on Fair Play and Forest. Matched clean results support a protected
   slot in some Fair Play windows. The faster Countryside pair
   finished cleanly in the replay checks. Its changed path metrics
   warrant a closer look in a native run. Forest had mixed results
   on the parked releases.
   Repeat the paired experiment with a speed-dependent brake release
   family. Regenerate the guide and controls through the linked exit
   together. Qualify local gains from the same moving observations,
   independent parked releases and native drives before changing
   slot allocation. Keep the archive active and the accepted
   Fair Play line as the shape control.
   The [independent-control field and audit](JOURNAL.md#2026-12-02--shared-control-field-and-longitudinal-audit)
   exercised straights, transitions and linked bends in the shared cold
   search. The [longitudinal control follow-up](JOURNAL.md#2026-12-02--independent-longitudinal-controls)
   gives the shared feedback separate speed targets, decodes independent
   Tensor throttle and brake coefficients, and runs the same signed
   live commands on Rust, CUDA and the Mafia 1.2 fixture. The joint
   cold search now defaults to independent controls after its three
   native route finishes. The [75-second scheduling comparison](JOURNAL.md#2026-12-02--cold-search-batch-scheduling)
   measures time to the first complete proposal field, all-release CUDA
   finishes and Rust-confirmed pace. The [long-budget comparison](JOURNAL.md#2026-12-02--cold-search-returns-at-five-and-ten-minutes)
   records five-minute runs on all three routes and a matched ten-minute
   Fair Play run. Use the short matched-release budget for proposal and
   frontier experiments. Repeat the longer qualification after an
   improvement at equal short budget. Qualify repeated online
   continuations during native laps on all three asphalt fixtures.
   The initial actuator matrix, launch-latch calibration and live
   previous-speed transport are complete in 1.2. The
   [Rust/CUDA body audit](JOURNAL.md#2026-12-01--continuous-body-clearance-in-rust-and-cuda)
   exports native Bolt child spheres and surveyed triangles. It matches
   the Forest impact tick from predicted poses and distinguishes the
   tested submillimetre wall sweeps in isolation. The
   [box and seam audit](JOURNAL.md#2026-12-01--box-and-seam-clearance-with-optix-candidates)
   also qualifies the tested Forest bridge box and wall seam. The
   [corridor benchmark](JOURNAL.md#2026-12-02--optix-body-candidates-across-three-route-corridors)
   matches exhaustive CUDA bounds for all three surveys. The
   [resident contact comparison](JOURNAL.md#2026-12-02--resident-body-contact-pipeline)
   passes sparse OptiX or indexed CUDA candidates to the same exact
   CUDA contact query. Use indexed CUDA as the baseline when integrating
   body checks into trajectory candidates. Follow the
   [batch scheduling plan](#body-collision-batch-scheduling) for live
   and offline qualification. Qualify exact geometry exports, other
   primitive types, non-coplanar seams and different cars.
   Measure error from independent releases and use it to qualify
   near-wall candidates. Use the measured contact timing and pre/post-impact
   motion before assigning scoring behavior. Exercise the same absolute
   commands and gear events through the CUDA scorer and exported plans.
2. **Qualify the first closed-loop driving slice.** Carry the verified
   command semantics through asynchronous requests and foreground
   validation, then extend the lab's
   verified one-correction exchange to retain and revalidate
   continuations over successive observations. Cover a straight,
   transition and two linked turns from measured entries. Include the
   full-throttle and braking witnesses from stage 1. Generate entry,
   geometry, exit and independent pedal commands together through the
   continuation. Record why each evaluated candidate brakes, completes
   the drive or is excluded. Include the
   Countryside failure before gate 13 as a contact and surface case,
   and retain the archived Forest bridge impact and straight-line
   weaving as independent regressions. Run the exact body query in
   candidate acceptance, and measure native clearance independently.
   Keep the [five-minute Fair Play audit](JOURNAL.md#2026-12-03--fair-play-pedal-switching-and-forecast-weaving)
   as a regression for adjacent-tick pedal reversals, forecast weaving
   and suspected body contact with valid wheel materials. Measure pedal
   transitions and linked exit speed even when blue-line tracking is
   close. Score the actual forecast's excess turning on the approach
   and use the exact body query before certifying wall clearance.
   Compare the standing approaches by crossing speed across releases
   and preserve a fast approach with a verified continuation through
   final selection. Measure run-up and timed shape independently before
   showing a candidate. The same Fair Play search found a fast approach
   and selected a slower, weaving approach because the final balance
   used tracking and lap time while shape nomination started at the
   timing gate. Exercise the linked full-throttle proposal with the
   new feedback and verify the exit against the same entry state.
   Use repeated releases and compare realized motion,
   wheel clearance, gates and exit pace with the saved policies.
   Record observation-to-command latency and missed deadlines across
   sustained rendering loads, including queue wait from batching. Keep
   contact and fallback validation independent of worker completion.
   Require a live result on Countryside, Forest and Fair Play before
   promoting a shared driving change.

   **Fair Play sector work.** Start with the standing approach. Search
   for 300 seconds from the measured release and stop every candidate
   at the physical start line. Rank the legal approaches by interpolated
   crossing speed. Record release-to-line time for diagnosis and compare
   against the owner's native 198.181 km/h crossing as held-out evidence.
   Keep the first corner outside the standing-approach objective.
   Record the timing-line state for comparisons. For the active rolling
   sector, capture the first upward 190 km/h crossing and allow the
   continuation to prepare its timing-line crossing from that state.
   Work through the ordered defects in the
   [Fair Play review](#fair-play-rolling-sector-review) before advancing
   through the remaining corners. Preserve the affected exit state when a
   downstream experiment couples adjacent corners. Keep the active lab
   fixture installed between sector experiments and retain the prior
   binary as an on-disk comparison and recovery artifact.
   The [native run-up comparison](JOURNAL.md#2026-12-03--standing-run-up-to-the-fair-play-start-line)
   reached 203.089 km/h at the line with allowed wheel materials and
   no recorded body contact. It is an earlier standing-approach control.
   The [fixed-policy audit](JOURNAL.md#2026-12-03--why-the-full-lap-search-loses-the-faster-approach)
   found a faster complete policy in the same archive and confirmed
   that changing the post-line preview did not recover the lost approach
   speed. Preserve distinct crossing states for continuation search.
   Compare the first-sector exit time, clearance and tracking for each
   state before selecting a continuation.
   In the [standing acceleration review](JOURNAL.md#fair-play-standing-acceleration-review),
   the later handoff join recovered about 0.97 km/h on the matched
   native entrance and passed all eleven measured entrances. Keep the
   current standing search. The [powered continuation](JOURNAL.md#fair-play-powered-continuation-after-the-faster-handoff)
   preserved the timing-line and hairpin passage on all twelve measured
   entrances and gained 0.195–0.252 km/h at the guard. The next
   [energy-guided line](JOURNAL.md#fair-play-line-fits-guided-by-powered-corner-losses)
   preserved the same passage on thirteen entrances and drove a clean
   19.376 s sector. Keep that line as the sector control. Reopen the
   hairpin from matched pre-braking states to improve its minimum
   speed and powered exit. Compare arrival speed and cumulative time
   through the next acceleration plane, the sector and the guard.
   The [paired hairpin audit](JOURNAL.md#hairpin-speed-against-the-archived-78865-s-lap)
   found a speed-based brake release followed by a fixed-distance wait
   for throttle. Outward apex fits and earlier full-throttle samples
   did not improve the primary replay. Continue from feasible lines
   with linked changes to line, the continuous brake release and power
   return. Use paired time and speed through the following bend. The
   native and forecast paths agreed at the sample where both diverged
   4.35 m from the guide. The [motion-seeded review](JOURNAL.md#hairpin-fits-seeded-from-simulated-motion)
   projected the clean baseline rollout onto the survey. A guide that
   rejoined after the powered exit beat the control to the next
   acceleration plane on fourteen releases and to the guard on ten.
   A fresh game run exposed a release that left the surface in the
   following bend. The matched replay isolated a velocity-direction
   difference at the shared guide. The [velocity-aware review](JOURNAL.md#velocity-at-the-shared-guide)
   uses that release and compares projected drift and forward speed at
   the shared plane. Refit the course and score the later bends on
   matched releases. The clean native diagnostic gained through the
   first-sector guard on both captured native releases in paired
   replays. The farther result changed sign between those releases,
   with additional braking between gates 34 and 35 on the losing
   replay. Keep the full following window in pace qualification.
   The [continuation review](JOURNAL.md#continuation-bottlenecks-after-the-rejoin)
   found one release with a course mismatch at the shared plane and one
   with divergence that developed in the following bend. Propose the
   next line and controls from the first predicted wheel clearance loss
   or the strongest excess nominal braking episode. Keep the retained
   prefix, combine corrections for distinct failures, and qualify on
   the whole following window from the same measured states. Compare
   exit velocity and elapsed time against the retained pace control on
   new releases.
   The [pace loss audit](JOURNAL.md#pace-loss-against-the-archive-on-common-survey-planes)
   located a full-throttle distance loss on the legal first-sector line
   and a separate prolonged coast in the later bend. Preserve the legal
   surface and measure both distance and speed. Reopen the coupled
   approach, line and shift strategy where an earlier release state
   can carry speed forward. Include excessive coasting alongside
   unnecessary service brake when opening a continuation review.
   The [corner approach review](JOURNAL.md#alternative-braking-approaches-to-the-first-timed-sector)
   evaluates braking and guide shape together before the hairpin.
   Compare the widest alternatives with small feasible perturbations.
   Promote a Fair Play sector result only after it beats the archival
   time in a legal game run and carries competitive exit speed through
   the following window.
   The [observed continuation review](JOURNAL.md#continuation-selection-from-the-measured-hairpin-state)
   checks different exit guides and control sequences from the actual
   vehicle state, with a retained incoming preview. Qualify the portfolio
   on held-out releases, retain a legal base and measure the native
   decision latency before moving the selector to real-time driving.

3. **Scale fresh optimization to complete routes.** Jointly optimize
   trajectory and controls from the surveyed geometry and calibrated
   vehicle within five- and ten-minute end-to-end budgets. Measure pace
   and legal finish rates in the game across cars and all three routes.
   Recompute the Fair Play run-up from release. Use the 80.090697 s
   manual lap and the faster historical policy as comparison witnesses.
   Keep the [linked refinement](JOURNAL.md#2026-12-02--fair-play-timed-gates-2226)
   and the paired wheel-surface rejection before timed gate 8 as
   regressions for shared search and contact changes. Compare pace
   across straights, approaches, apexes, exits and successive linked
   turns. Keep exit speed, native wheel and body contacts, time spent
   generating and scoring candidates, and legal completion across
   releases in the whole-route receipts. Report the Forest 32-second
   split as informational. City traffic and tram-rail fixtures follow
   the asphalt qualification.

## Open control restrictions

The November 30 [cold search experiment](JOURNAL.md#joint-cold-policy-search)
added a spatial proposal generator and reused fleet feedback. It was
designated for replacement after the chord run still showed weaving.
Earlier route refinements tested some clutch, handbrake and shift
combinations. The December 1 [control audit](JOURNAL.md#2026-12-01--autopilot-control-coverage-audit)
found that the cold prototype dropped that coverage and that the live
CUDA probe has further command limitations of its own.

| Where | Confirmed restriction | Coverage required in the replacement |
|---|---|---|
| [Fleet feedback](../tools/race_rust/src/fleet.rs) | New independent joint plans command pedals from curvature, service brake response and estimated available tyre force. Steering uses the native lock with a per-step cap. Stored reference plans keep the original steering and speed regulators. | Qualify full routes in the game. Compare the guide, scored line and native path at matched stations. Check steering rate and the force estimate against measured steering response, wheel loads, slip, bank and grade. |
| [Cold joint candidates](../tools/race_rust/src/joint_search.rs) | Every family in the default field carries both pedal channels. The explicit legacy comparison field retains signed pedals and its straight filter. | Measure proposal coverage, confirmed pace and dispatch tail at five and ten minutes. |
| [Flying continuation seeds](../tools/race_rust/src/flying_search.rs), [record proposals](../tools/race_rust/src/record_search.rs), [automatic windows](../tools/race_rust/src/rollout.rs) and [pace trials](../tools/race_rust/src/pace_search.rs) | These families propose overlapping commands alongside conventional schedules. The analytic continuation preserves the requested net force when solving for overlapping commands. | Measure the coverage of each field and qualify the resulting exit motion. |
| [Tensor proposals](../tools/race_rust/src/joint_tensor_bench.rs) and [offline continuations](../tools/race_rust/src/joint_continuation_bench.rs) | Two correlated CUDA tiles carry independent throttle and brake coefficients into the same Rust candidate conversion. | Compare FP32 and Tensor at equal rollout budgets and verify selected commands. |
| [Relative live preview and CUDA observation](../tools/race_rust/src/rollout.rs) | Signed changes can release service brake and clutch, release parking brake, and request a forward gear. Candidate plans support spatial and timed gear edits evaluated on the native tick clock. | Qualify sustained linked manoeuvres, cumulative deadlines and repeated legal exits. |
| [Native CUDA delivery probes](../tests/game/native_guard_probe.py) | Signed throttle, brake and clutch were verified on the next Mafia tick in Countryside and Forest. The original emergency brake probe remains available. | Qualify actual applied command sequences and linked continuations on all three routes. |

## Engineering decisions from the current audit

| Existing component | Decision for the new driver | Evidence and remaining checks |
|---|---|---|
| Native contact stream, input bridge, route survey, ordered gates, telemetry and ghost | Preserve as measurement and integration infrastructure. Verify interfaces before reuse. | Applied controls are distinct from pending controls. Check tick alignment, actuator delay, contact semantics, read consistency and game-build coverage. |
| Rust and resident CUDA contact, suspension and drivetrain model | Qualify by subsystem. Reuse verified mechanics and replace failed mechanics independently. | CPU and CUDA agreement measures implementation parity. Native captures are the reference for correctness. Compare complete transitions around wheel lift, seams, grip changes, braking and shifts, and validate beyond the calibration cases. |
| Joint spatial search in `joint_search.rs` and the line-tracking combination in `fleet.rs` | Replace as the new driver's optimization and control core. Keep the existing paths available as comparison fixtures during migration. | The chord version drove 103.171 s in the game and still oscillated. An isolated adaptive steering experiment slowed Brubaker and lost the paved route on Bolt Thrower. |
| Existing fixed command replay and sector patch searches | Use for actuator diagnosis and baseline measurements. The new driver needs a state-conditioned policy and must replan complete linked sequences when braking changes. | Exact command delivery is useful for physics validation. It does not resolve an unexpected disturbance or blocked path. |
| Resident CUDA candidate kernels and CPU-parallel routines | Reuse qualified kernels as benchmarks. Replace the search scheduling and host-wide waits in the new path. | Threads already score candidates concurrently. The new scheduler must demonstrate more useful work per budget and acceptable live tail latency. |
| Current road query kernel and approximations | Benchmark against OptiX and native world queries. Qualify separately for each query type. | Hardware ray results and native footprint/sweep semantics can differ. The exact collision and ordered-gate scores remain authoritative. |
| Python search and orchestration | Keep fixture setup, experiment orchestration and reporting. Use Rust for the driving and search runtime. | Historical scripts remain reproducible while the new entry point is developed. |

Passing unit tests establishes regression coverage, not driving quality.
Any component without the required evidence stays outside the production
path. For a structural failure, preserve a reproducible counterexample and
replace the failing component behind a verified interface. Migrate callers
and remove obsolete runtime paths only after their replacements pass the
same checks. Keep experiment receipts and backups.

## 0. Freeze the evidence and acceptance protocol

Archive source revisions, executable and CUDA image hashes, calibrated
scenes, native input modes, ordered gates, legal surfaces, release
conditions and current results. Preserve the existing failed runs.
Use Brubaker and Falconer on Fair Play and Bolt Thrower on the open
Countryside course, followed by held-out route and vehicle combinations.
Add city fixtures for yielding, an occluded crossing, a merging car,
pedestrians, tram motion and rail crossings. Maintain distinct sets for
calibration, development and acceptance. The 80.090697 s manual lap is
for comparison only.

Extract representative batches from the three asphalt fixtures for RT
geometry and Tensor candidate scoring. Preserve small live batches and
large offline batches. Log timing boundaries from submission to result
and include the cost of staging or repacking buffers.

**Exit check.** Each result is attributable to a build, hardware setting,
release, policy and verified applied inputs. Define numerical motion,
contact and timing tolerances from native repeatability and actuator
resolution before evaluating the replacement. Record fixed deadlines
and scoring rules by mode. The Brubaker target is a legal native lap
below 80.090697 s from a plan generated within the cold budget.
For the current record-pace comparison, score the opening Fair Play
sector from the timing line to the surveyed cut 752.452 m later. Use
the archived 78.865 s Mafia 1.0 lap's 19.223 s crossing on those planes
at 146.51 km/h as the held-out target. The following guard records
19.837 s at 150.82 km/h in the same archive. Allow 15,000 candidate evaluations from the
measured 190 km/h release and the raw survey. Verify the selected
sector in the game and measure speed and legality through its overlap.
Retain an early handoff and a fast legal exit as distinct optimization
parents. Rank the promoted policy by the measured time through the
common follow-through gate. Record time and speed at both gates from
matched releases. Install the 78.865 s archive as a second timing-line
ghost alongside the resident 80.091 s manual reference.
The [handoff trial](JOURNAL.md#fair-play-exit-speed-and-trackmafia-archive-playback)
keeps the existing native sector as the pace control. Add the two newly
captured 190 km/h releases to the next matched policy comparison.
The [telemetry attribution](JOURNAL.md#fair-play-first-sector-telemetry-attribution)
isolates coast in the hairpin and the archive's shorter line through
the second link. Re-evaluate the lateral demand used for pedal reserve
with complete approach, apex and exit rollouts on matched releases.
The [braking audit](JOURNAL.md#braking-on-the-fair-play-hairpin-approach)
also finds that the preview uses the primary-input ramp for native
secondary braking. Give the preview the response of the selected
input mode and measure speed-band deceleration as well as time and
speed through the exit. Qualify the entire replan from the same
measured releases.
The [direct-response trial](JOURNAL.md#direct-service-response-in-the-coupled-fair-play-replan)
corrects that actuator mismatch and improves the first part of the
brake zone in the game. The elapsed time remains slower through the
guard. Review the early brake release and subsequent application as
one linked manoeuvre.
The linked brake search shortened the native 200–100 km/h distance
to 52.73 m. Qualify pressure and brake onset jointly with the apex,
exit geometry and accelerating gear. Require time and exit-speed
improvement at the common guard before promoting the faster brake
application.
The [five-minute cold trials](JOURNAL.md#fair-play-five-minute-cold-search-with-direct-braking)
retain the recorded 190 km/h release and the same sector and guard
planes. The faster native finalist gains time through 200–150 km/h
against both manual traces, then takes 1.297 s through 150–100 km/h
against 0.701 s on the owner's lap. It crosses the sector exit 12.35
km/h slower. Use the same wall budget to compare coupled proposals
that sustain effective pressure through that band and arrive at the
next section with a faster legal exit. Retain the approach geometry
as a competing search parent and measure when viable approaches
first appear.
The [retained-seed and brake composition changes](JOURNAL.md#fair-play-retained-search-seeds-and-coupled-brake-proposals)
keep the measured incumbent alongside the geometric refit and let a
new explicit pedal pair own its brake interval. The new cold replay
gained 0.157 s in the sector. A coupled rotation probe reduced braking
distance to 54.73 m but reached 100 km/h about 12 m earlier and lost
time through the guard. Move the stronger brake application closer to
the turn with the apex, exit and gear regenerated on the same releases.
Score the legal opportunity in the second link separately through the
same guard.
The [gear-hunting audit](JOURNAL.md#fair-play-gear-hunting-under-partial-throttle)
found automatic upshifts caused by a temporary lift and incomplete
clutch recovery. Score the next shift with the final pedals and verify
the gain when power returns. Review the direct downshift, braking,
apex and exit from identical releases and record both requested and
engaged gears in the game. Compare time and speed through the existing
guard before accepting a revised policy.
The [fresh standing search](JOURNAL.md#fair-play-fresh-standing-search-with-the-new-gearbox)
restored a clean native handoff and removed the repeated upshifts in
the measured hairpin. The first sector still loses time and exit
speed to both references. Use the freshly measured entry to regenerate
the path and controls through the following acceleration. Replan the
archived Forest and Fair Play approaches under the new gearbox before
qualifying the controller across routes.
The [first-sector replan on the fresh approach](JOURNAL.md#fair-play-first-sector-replan-from-the-new-standing-approach)
brings the native time to 19.654 s and the guard to 20.270 s at
149.13 km/h. The seventh observed entry was held out and confirmed
the gain. Carry the matched time winner and the higher exit-speed
parent into the next linked manoeuvre. Preserve the hairpin exit
gain and measure the remaining acceleration and speed loss up to the
guard on the same releases.
The [fresh direct-shift review](JOURNAL.md#fair-play-fresh-line-and-countersteering-after-a-direct-downshift)
confirmed that a legal run can still lose speed under full throttle
and diverge from its guide in the hairpin. Measure steering and
sideslip decay through the return to power. Verify the guide against
the driven path and measure the resulting exit speed and guard time
on matched releases before changing the retained reference.
Use the native wheel-frame rotation, contact-direction velocity and
distinct brake-lock, lateral-skid and driven-spin flags to attribute
loss during the next brake-onset and rotation search. Record road-edge
interventions after the rotation separately from planned braking.
The [contact-limited review](JOURNAL.md#fair-play-contact-limited-braking-and-matched-release-screening)
closed the entry-lock case for the measured candidate. Its guard time
and guide divergence still prevent promotion. Carry the contact law as
an option while evaluating the exit and following link against the
retained pace reference on equivalent entrances.
The [controlled-drift review](JOURNAL.md#fair-play-signed-drift-target-and-yaw-aware-recovery)
compares ordinary steering and signed slip targets through the same
guard. Measure lateral slip before and after the target returns to
zero, guide tracking, and the usable speed through the overlap. Keep
the native pace control until a contender improves the measured run.

**Current first-sector work.** Use the grip-based pace policy and
retain the earlier hairpin exit and faster guard alternatives as
separate parents. First replan acceleration and the linked bends
through the existing guard from measured hairpin exit states. Check
the protected exit against full replays from 190 km/h and compare time
and speed at the hairpin, sector and guard. Use the fixed asphalt and
kerb rules when attributing the archived gain near 625–662 m.

The [grip search](JOURNAL.md#fair-play-grip-continuation-from-the-measured-hairpin-exit)
found little gain with the exit state fixed. Select and evolve exits by
their position, course, speed, engaged gear, engine RPM and clutch state.
Move braking, change the apex and regenerate the exit and linked controls
as one proposal. Carry distinct exit states forward and rank their time
and speed through the existing guard. Compare feasible gear sequences
through the following acceleration using the calibrated powertrain.
The [grip exit review](JOURNAL.md#fair-play-grip-exits-and-continuous-power-through-the-guard)
includes legal continuous-power continuations to the guard. Use its
measured exit states to reopen the overlap around the rotation and
following acceleration. The [powered-link review](JOURNAL.md#fair-play-powered-link-after-the-hairpin)
scores the first powered split jointly with the full guard. Compare
time, exit speed and edge intervention on matched releases. Refit
the turn and acceleration together if a shorter route needs edge
correction to remain legal.
The [wheel forecast review](JOURNAL.md#fair-play-wheel-forecast-and-powered-exit-course)
records the limiting wheel and original pedal request. Refit the course
before the prediction reaches the edge and screen all clean initial
proposals on the other recorded releases. Use the per-wheel surface
checks across both sides of the link when selecting survivors.
Use the clean powered alternatives to reopen the next bends while
allowing the exit course to change. Rank the linked result by guard
time and speed on the same releases.
The [overlapping bend review](JOURNAL.md#fair-play-overlapping-bend-search-with-matched-crossing-speed)
adds CUDA crossing speed to the ranking. Both finalists passed the
native wheel and body audit. Both improved guard time and speed on
the ten matched entries rechecked with the current contact survey.
Keep the native pace control and the two linked finalists. Use the
current contact survey for subsequent searches and compare the same
measured entries through the next overlap. Keep the 752.452 m sector
plane and the 777.519 m guard while scoring the following bend and
its exit. Carry the standing release and both ghosts into native
comparison. Retain the additional rejected entry for Rust and CUDA
edge parity checks.

The [second-sector transition](JOURNAL.md#fair-play-transition-into-the-second-sector)
identified a reference guide kink at a surveyed junction that triggered
early braking. Check guide heading and swept wheel clearance when extending
a sector policy into unsolved geometry. Retain the committed controls and
both preview ranges when fitting the next guide. Keep the 1,209.474 m
bend exit and the 1,308.398 m window finish as separate measures of the
continuation's time and speed. The first-sector prefix is identical
through the guard on ten matched entrances. The finalist ran clean in
the game and reached the window finish in 32.205 s at 123.04 km/h.
Keep the first sector active until a clean native drive beats the
archived first-sector time. Compare speed at the sector plane and
the 777.519 m guard on matched entrances and check that the retained
overlap carries the gain into the next bend. Keep the second-window
drive as a continuation witness. Include the fresh entrance that
rejected both current policies after the hairpin. The
[coupled brake and exit review](JOURNAL.md#fair-play-coupled-brake-and-powered-exit-review)
passed the enlarged model set and drove 19.428 s cleanly in the game.
Carry the full measured state from the standing approach. Search for
usable speed and clean passage through the linked bends on the same
entrances. Keep the timing-line crossing speed as the separate ranking
for standing approach experiments.

The [observed continuation review](JOURNAL.md#continuation-selection-from-the-measured-hairpin-state)
selects a legal prepared exit at the captured game tick. Retain the
qualified approach and fallback coverage when growing new alternatives.
The best fresh native pass is 19.325 s at 144.49 km/h. The archive leads by
0.102 s and 2.02 km/h at the sector plane. Continue searching the
approach and linked acceleration together, with speed and time measured
through the existing overlap. Retain the slower final-window speed cases
in the next overlap check. Qualify runtime latency separately from the
paused replay proof.

The [powered bend review](JOURNAL.md#powered-bend-after-the-first-acceleration)
locates the steering and speed loss after acceleration with full power.
Fit shorter smooth arcs and their controls inside the same surveyed
corridor. Keep the hairpin and the committed acceleration guide while
selecting from the measured state nearer the bend. Score the full linked
exit against the same gates and keep both clocks for the native check.

The [residual proposal experiment](JOURNAL.md#december-6-residual-proposal-experiment)
trains a local candidate ranking from the first exact rollouts and
leaves the full review available by omitting `review_sampling`. The
first equal-budget comparison showed millisecond-scale gains and two
guard regressions. Keep the ordinary sampler for campaign searches.

For the asphalt repeatability baseline, record live matched-policy
checks on all three routes. Report release equivalence, ordered gate
times and legality separately for each. Archived ghosts and offline
CPU/CUDA agreement are comparison evidence for these checks.

## 1. Qualify interfaces and bring up RT and Tensor

Build a versioned Rust contract for timestamped observations, commands
and measured application. Separate static terrain and wheel contacts,
body collision queries and time-varying actor observations. Verify native
decoders and geometry adapters against the applicable 1.2 and 1.0 builds.
Measure query and timing behavior first on static scenes, then on
moving cars, pedestrians and trams. When map geometry and native contact
behavior differ, capture the failing material, surface and wheel state.

Use the first hardware experiments to settle the Rust and GPU interfaces.
The OptiX prototype consumes resident static triangle geometry and returns
distances, normals and native material identities. Compare it with the
existing CUDA query path and native results. The Tensor prototype runs a
small batched candidate scorer against a full-precision equivalent and
uses the authoritative CUDA rollouts for evaluation. Both prototypes use
the initial fixtures and the RTX 3070.

Define resident buffer ownership, scene and candidate IDs, batch layout,
precision boundaries and completion events while both prototypes are in
use. Geometry and scoring may use different layouts. Measure any device
repacking and synchronization in the same workload. Keep geometry hits,
approximate scores and authoritative rollout results distinct.

**Exit check.** Matched native and offline rollouts agree within the
baseline tolerances for pose, velocity, yaw, wheel loads, actuator state
and timing events. Test deterministic replay separately from uncertain
roughness and grip. Evidence identifies which uncertainty is observable
at a tick and which is only represented as a distribution. An ambiguity
that changes winner selection, legality or actuator timing blocks reuse.
Capture actual RT and Tensor execution and include a timeline for both
prototype paths before freezing their interface.

## 2. Build the replacement on one demanding slice

Implement a Rust state-conditioned driver for a straight, transition and
two linked turns. Generate steering, throttle, service brake, clutch,
handbrake and discrete gear requests jointly. Keep throttle and brake
independent. Specify command timing at native tick resolution where
required, even when the broad search uses coarser control knots.
Forward dynamics produce the body and wheel
paths. Preserve meaningful exit alternatives by course, speed, slip,
transmission state and legal continuation. Use online feedback and short
replanning horizons around these outcomes. Define the interface for
time-indexed obstacles now so adding traffic does not change the vehicle
controller contract.

The linked section is an integration fixture for the shared driver.
Production decisions follow the [cross-route rule](../AGENTS.md).
Measure transfer on the full routes before qualifying a fix.

**Control coverage before native slice integration.** Audit candidate
generation, CPU/CUDA simulation, ranking, export, the live request and
guard, and native application. Check the command that actually reaches
each actuator. Use offline experiments from matched entries to cover
both extremes of steering, a one- or two-tick reversal after induced
slip, simultaneous throttle and service brake, raising RPM with the
clutch disengaged followed by abrupt engagement, handbrake application
and release, and alternate upshift/downshift timing and gear holds.
Compare each family with a clean conventional approach from the same
entry and evaluate through the next linked exit. Verify applied wheel
angle, RPM, clutch coupling, handbrake force, requested and engaged
gear, slip, wheel clearance and elapsed time. Calibrate response with
isolated native measurements and validate on independent releases
across the three asphalt fixtures.

Audit restrictions and eliminations at every stage. A signed pedal
demand, a heuristic steering cap, a fixed pulse menu or a smoothness
threshold can hide legal faster candidates. Derive command semantics
and actuator responses from the game, and record any reduced search
representation or pruning rule with its lost coverage. Keep the
straight-line weaving regression and judge legal manoeuvres by their
realized motion, time and viable continuation. Apply the same checks to
FP32 and Tensor proposals. Record unsupported live controls explicitly
until the request and guard can validate them.
Use OptiX in a separate configuration to build a GPU-resident surface
map across the feasible width of the linked section. Record material,
normal, grade and distance to known seams and edges. Compare against
direct queries on the same candidate rollouts. Query the exact geometry
at ambiguous locations, around pavement boundaries, and where the map
does not cover the wheel. Preserve exact wheel, body and gate checks.

The first surface-map experiment used 1 m cells and OptiX primitive
proposals. Rust accepted only cells whose padded footprint intersected
a single triangle, and CUDA evaluated that triangle with the exact
intersection. A ray crossing a cell or touching an unresolved cell took
the indexed path. The frozen three-route ray corpora matched the direct
CUDA points and normals bit for bit. At 524,288 rays only Forest improved
in all five repeats. Countryside and Fair Play had mixed results. Keep
the indexed query in the rollout. Any further map design needs to
reduce total rollout time on the same candidates, with exact contact
checks and no route regression. Material, seam-distance and native
wheel/body parity are still open for a rollout integration.

The [wheel candidate benchmark](JOURNAL.md#2026-12-02--wheel-contact-index-by-measured-sweep-reach)
used the actual horizontal reach of the archived queries to build tighter
cell lists. It preserved primitive, point and normal results and lowered
resident CUDA query time on all three fixtures. Before changing the
rollout, compare a short-reach index with a general query for longer
sweeps. Select by each predicted sweep's actual horizontal reach. Measure
complete rollout speed and exact results on the same releases and
policies, including tilted wheels, seams and route departures.

Generate and verify several continuations from the same measured state.
Store the observation tick, scene version, entry-state validity region
and verified exit for each. Compare live selection and selective
replanning against a full replan from each new observation. Reuse an
eligible continuation while the GPU evaluates updates. Expire branches
whose state or scene assumptions no longer apply.

The offline continuation benchmark retained three policies for each
of four vehicle/route fixtures. Full revalidation cut the work relative
to a fresh 32-policy search but exceeded one physics tick on Forest
and Fair Play. A 16-tick contact and clearance check fits inside one
tick in the sampled eligible cases. Use this split to test asynchronous
replanning in the next slice: bounded foreground validation with
background exit verification. Qualify a braking continuation for
observations outside the entry region and for a late planner response.
Measure this with advancing native observations, game rendering and
all three registered route labs before applying the controller.

The opt-in native probe validates the first brake command on advancing
observations on all three routes. On a simulated planner stall the
foreground Rust guard checks a service-brake continuation and the lab
applies one command before observing again. The native worker uses
the current CPU preview path. Keep the 16-tick guard independent of
that worker while wiring measured state to the 64-bit CUDA search.
Exercise returned and expired CUDA results, sustained stalls and
native motion regressions before enabling the integrated controller.

Compare Tensor-generated manoeuvre proposals with the existing proposal
generator. Each proposal includes linked steering, throttle and braking
commands over the complete section. Send every proposed manoeuvre
through the full CUDA model in this experiment. Keep separate switches
for surface-map lookup, continuation reuse and Tensor proposals so the
matched trials can measure each effect.

The first proposal comparison ran three paired batches of 96 policies
per method on Countryside, Forest and Fair Play with Brubaker and
Falconer. A correlated basis yielded more asphalt-valid continuations
in the short windows on all four fixtures. Its FP32 and Tensor
implementations gave nearly the same yield. Decoder latency was small
relative to full simulation. The longer Countryside window yielded
zero valid continuations in all three modes. Keep the basis as an
offline candidate for a multi-step search with explicit clearance
checks. The linked-slice motion and native acceptance gates still
apply before changing the driver.

**Exit check.** Compare against the current approach from matched
entries. Audit realized lateral displacement and unnecessary steering
reversals, wheel legality, split time, exit speed and next-turn
continuation. Repeat across straight, curved and banked sections with
measured perturbations. Reject apparent gains that depend on an
unmatched entry, model/native disagreement or a degraded continuation.
Record map build time, exact queries avoided and the cost of resolving
ambiguous contacts. Measure the number of full-model evaluations and
elapsed time to the first fast legal continuation, and the best legal
exit at equal budget. Report observation-to-command latency and
deadline misses with and without continuation reuse. Compare isolated
paths and their combination on the same workload.

### Body collision batch scheduling

The [fixed-geometry batch benchmark](JOURNAL.md#2026-12-02--optix-batch-size-and-submission-count)
matched OptiX and exhaustive CUDA candidate bitsets in 316 configurations.
Combining the same 960 sweeps into one OptiX submission reduced latency
on all three routes compared with ten submissions of 96. Exhaustive CUDA
led at 96 sweeps. With
queries in route order, the first tested sizes from which OptiX led at
every larger size were 960 on Countryside, 192 on Forest and 256 on Fair
Play. Shuffling the same inputs raised the Forest and Fair Play crossover
sizes. Use these measurements to bracket the next experiment. They
cover candidate generation with dense bitsets and exhaustive CUDA.

- Keep scene geometry and candidate buffers resident. The current
  [comparison](JOURNAL.md#2026-12-02--resident-body-contact-pipeline)
  found lower median completion time for indexed CUDA at every tested
  size in route and shuffled order. Carry that path forward as the
  benchmark baseline. Keep OptiX available for comparisons on bigger
  or denser workloads. Confirm candidate parity and native contact
  results when changing either path. Preserve the unknown-geometry
  result until the route survey has qualified coverage.
- For offline search, combine ready sweeps on the same scene into one
  submission and preserve spatial locality. Measure size, ordering and
  queue depth against qualified continuations per second and the best
  verified route time at equal budget.
- For live driving, combine only ready work that shares a scene and can
  meet the earliest deadline in the batch. Dispatch small or urgent work
  using the qualified path with the lowest completion latency. Include
  queue wait, compaction, exact contact and result delivery in p50, p95
  and p99. Check deadline misses during native rendering and let those
  measurements set the dispatch threshold for the measured workloads.

## 3. Scale cold search across the CPU and CUDA

Expand from the slice to full runs from the stationary release. Combine
ready linked windows and independent variants and disturbance scenarios
in resident GPU batches. Use the measured [body collision batch
policy](#body-collision-batch-scheduling) for scenery checks. Overlap
preparation and ranking in a bounded Rust worker pool with asynchronous
GPU work. Measure the effect of batch size, reduction and compaction on
search progress. Track candidate count by fidelity, physics ticks per
second, transfer and synchronization cost, GPU memory use and best
qualified time over the full budget.

**Exit check.** Produce same-workload scaling results across CPU worker
counts, GPU batch sizes and queue depth. Compare at five and ten minutes
including calibration and export. Verify legal complete candidates from
their releases. Any cheap pruning stage must demonstrate retention of
exact-model winners on held-out fixtures, including samples from its
rejected set.

The [standing-release checkpoint audit](JOURNAL.md#2026-12-02--shared-cuda-rollout-prefixes-across-releases)
compares full replay with exact CUDA branching on each measured
release. A changed launch or road uses full replay. The Forest
winner survived the comparison. The measured runtime varied with
batch shape and checkpoint setup. Keep this mode experimental. Compare
checkpoint capture, batch duration, and host admission separately.
Profile branch and full replay at matched batch sizes. Use legal
finishes per second and the best verified time for promotion. Fair
Play continues to simulate its standing run-up from release for each
trial.

The [matched-width profile](JOURNAL.md#2026-12-02--cuda-rollout-timing-and-rust-confirmation)
measured a 2.1 ms cached Countryside group with a separate full-replay
tail taking 315.9 ms. Running the two launches sequentially also cost
more on Forest. Test independent completion and admission before
selecting a queue layout. Compare time to the first qualified result
and total qualified work at equal deadlines. Keep a full replay path
for changed launches and geometry.
The subsequent [coverage audit](JOURNAL.md#2026-12-02--cold-search-from-the-three-full-surveys)
found the full Countryside field used the contact mesh from the Forest
fork. Keep its timings as a scheduling control. Evaluate full-route
feasibility and timing on the corrected Countryside contact survey.

The [independent delivery audit](JOURNAL.md#2026-12-02--independent-cuda-rollout-delivery)
overlapped CUDA result delivery with Rust confirmation. Reordering
the exact work at release boundaries recovered the late Countryside
sector winner by 500 ms in both measured passes. A cold Forest
batch qualified more policies with full replay. Carry independent
delivery and release priority into an opt-in end-to-end search
comparison with the full and mixed paths. Measure cold setup, time
to the best confirmed result, and total qualified work at equal
budgets. Preserve the full scored archive and validate winner recall.

The [survey-only cold run](JOURNAL.md#2026-12-02--cold-search-from-the-three-full-surveys)
uses release-priority Rust workers behind full matched CUDA screening.
Its timed outputs include applied stored calibration and export. The
future guarded-rollout comparison still needs standalone CUDA stream
delivery and the mixed path on the same generated field, plus an
independent audit of CUDA-rejected candidates. The current CUDA archive
retains every full-screened policy's per-release score and the confirmed
incumbent trajectories.

The experimental joint search previously passed at most six nominal
CUDA finishes to Rust and stopped at a 0.1 s nominal deficit. Its
final objective compares the sum of matched-release times and uses the
slowest release to break ties. A candidate can lose the first release
by more than 0.1 s and still win that objective. The joint experiment
now ranks full CUDA finishes on all configured releases, then checks
them with Rust within the search budget. A Rust partial sum can
eliminate a candidate once it exceeds the confirmed incumbent total.
The receipt counts CUDA-eligible candidates and CPU trials and records
the largest observed finish-time disagreement. Prefix ranking still
uses the nominal release. A seed that passes every release can go
straight to full-route refinement. The scheduler uses broader fields
while it searches for its first matched finish, then refines in compact
batches. It prices each launch by measured CUDA wall time and the
requested route horizon. The receipt records the first complete
proposal field, the first matched proposal and the number of complete
fields. In the
[short fixture comparison](JOURNAL.md#2026-12-01--matched-release-selection-audit),
replaying each eligible finish on Rust cut the Countryside candidate
count from 3,552 to 480 under the same 24 s limit. Keep that mode as a
diagnostic in the joint experiment. In the replacement, compare a
GPU-resident archive ranked on all releases with deferred Rust
confirmation of the leading policies and a stratified audit that
includes CUDA-rejected candidates. When an audit exposes disagreement,
recheck the affected group before rejecting its candidates.
Measure winner recall and search depth at equal budgets.
On the frozen Countryside sector, deferred confirmation reduced Rust
time from 3.153 to 0.841 s and retained the reference winner. On Forest,
checking all nine finishes took less time than confirming leaders and
auditing rejects. Evaluate confirmation work against the number of
eligible policies and available time. Keep candidate priority separate
from eligibility and retain the whole scored field during the comparison.

Audit three remaining sources of premature elimination during that
comparison. The cold beam retains three parents and measures exit
diversity in planar position among the top 24 nominal results. The
lateral proposal corridor assumes a fixed transverse wheel footprint,
while the simulated footprint depends on heading and suspension. The
live worker maximizes gate progress when the gate is beyond its
horizon, so it can prefer a faster arrival with a worse next turn.
Compare progressive allocation with concrete downstream checks and
the physical exit state described in stage 2. Treat the corridor and
speed envelope as proposal geometry and score actual wheel contact
and executable continuation separately.

In the [Fair Play budget comparison](JOURNAL.md#2026-12-02--cold-search-returns-at-five-and-ten-minutes),
the first 300 seconds reached a 102.251 s matched mean. A separate
600-second run evaluated 3,663 complete CUDA policies and reached
100.753 s. Use a short matched-release comparison to test wider
physical exit diversity and combinations of linked windows. Track
the change in full-route pace and the first legal finish together.

The [physical exit-state comparison](JOURNAL.md#2026-12-02--physical-exit-states-and-coupled-cold-proposals)
adds an opt-in CUDA output and an experimental six-parent frontier.
Coupled proposals passed matched releases on Countryside and Fair
Play. The 75-second comparison did not improve pace. Keep this mode
experimental. The [coupled proposal ranking](JOURNAL.md#2026-12-02--ranking-coupled-proposals-from-matched-results)
uses matched single-window gains and physical exit differences. It
improved legal yield in the tested coupled fields. Prioritize the first
matched finish and preserve the depth of full-route search at equal
wall budget while allocating those fields.

The [three-process concurrency comparison](JOURNAL.md#2026-12-02--three-concurrent-cold-searches-on-one-gpu)
measured a shorter series wall time at lower search depth. The
concurrent Forest job returned without a matched finish. Use the
sequential series as the reference when comparing shared dispatch
across routes. Measure time to equivalent matched quality alongside
best confirmed results within a fixed wall budget.

## 4. Qualify RTX acceleration at full scale

Expand OptiX coverage and repeat the comparison against CUDA road queries
and native results, including seams, overlapping triangles, material
identity and both directions across a rail. Evaluate dynamic BVH updates
separately against simpler traffic broad-phase structures. Use verified
wheel and body tests for final collision decisions.

Qualify Tensor proposal generation over the complete search on calibrated
simulation data. Compare candidate diversity, exact simulations to the
first qualified result, and the best legal result within the 5- and
10-minute budgets. Use held-out vehicles and routes. For any separate
ranking experiment, compare reduced precision and the FP32 reference on
identical inputs. Measure missed feasible exits and winner recall before
considering pruning.

**Exit check.** Both backends run on the RTX 3070 with parity receipts.
Use each where it meets its accuracy requirements and improves the
whole workload or live deadline behavior. If an initial application
fails, retain its benchmark and try a better-suited stage. Authoritative
legality, native physics validation and the live feedback deadline must
remain independent of speculative acceleration.

## 5. Qualify live driving with faults and traffic

Connect asynchronous online search to per-tick observations. Tag results
with their observation tick and scene version. Reject expired results,
react on a measurable disturbance or conflict, and keep a feasible
continuation or braking action available without waiting for the GPU.
Model multiple actor futures, observed occlusion and uncertainty.
Check moving actor occupancy on the predicted timeline. Revalidate
reused continuations against that occupancy independently of the
cached static surface map. Test whether a verified alternative can
respond on the next tick to loss of grip, a bad exit or a blocked lane.
Give race and city modes separate objectives and collision constraints.
Inject delayed, dropped and reordered planning results. Test with
rendering and search competing for GPU time.

**Exit check.** Record observation-to-command delay in physics ticks,
p95 and p99 latency, missed deadlines, recovery and actual clearance.
Compare fixed replay, feedback and feedback with replanning on the same
hidden disturbance scenarios. Verify wheel and body motion over mapped
bumps and rails, and check collision-free yielding and stopping in the
held-out traffic cases.

## 6. Qualify the record attempt and retire superseded paths

Run the same cold optimizer and live controller on Brubaker, the second
Fair Play vehicle and a different route. Publish internally the full
native timing, legal finish rate, pace distribution, trajectory and
geometry receipts. Compare matched releases and repeat against hidden
perturbations. Verify the Fair Play ghost on the same start tick,
including all four wheels. The goal is a better legal native result
within the cold budget. A world-record claim additionally requires
confirmation of the category's build, timing, input and tooling rules.

**Exit check.** Brubaker beats the manual benchmark and the new driver
passes the shared motion and legality checks elsewhere without
vehicle-, gate- or turn-specific search rules. Document the exact
validated coverage, then migrate the racing entry points and retire
the incompatible runtime code after preserving its test witnesses.

## Status

Stage 0 has a checksummed asphalt snapshot at
`re/race-baselines/autopilot-stage0-asphalt-v1/manifest.json`. It includes
the three surveys, scenes and applicable native or model receipts,
historical policies, negative cases and the comparison-only manual lap.
The Rust source snapshot records the current working source independently
of the historical executable and image hashes.

The indexed Rust CPU and CUDA road query reference ran on the two Bolt
routes at 4,096 to 524,288 queries per batch. It matched hit classification,
hit position and normal on those inputs. The forest batch of 524,288
queries took 40.008 ms on CPU, 6.488 ms on resident CUDA and 12.300 ms
including the input and result copies. This benchmark uses archived wheel
rays and shifted probes. It does not measure native contact accuracy,
material parity, live small-batch latency or OptiX performance.

The [Stage 0 follow-up](RACE_STEERING.md#stage-0-geometry-and-model-workloads)
adds a Fair Play geometry workload, paired native captures and model
labels at `re/race-baselines/autopilot-stage0-asphalt-v2/manifest.json`.
Use an identical release fingerprint and seed for the deterministic
native control. On the qualified two-lane Countryside fixture, require
exact observed repeatability before using that fixture as a model
comparison. Keep separately captured releases to evaluate robustness.
Three short native pairs with varying wheel state diverged by up to
1.069 mm in the first second and 0.596 m over the capture. Those
observations define the tested noise range for this fixture.

The initial OptiX and Tensor prototypes can now use these workloads.
The [persistent route labs](RACE_BASELINES.md#persistent-route-labs)
ran all three asphalt fixtures concurrently, with receipts under
`re/race-baselines/autopilot-stage0-native-all-v1/`. The Forest matched
pair agreed bit for bit over 6,000 ticks. Its 33.647003 s pre-bridge
split is informational and its legal full finish was 86.813833 s.
The sequential Fair Play runs used the same archived plan and
different measured releases. They were legal but do not qualify as
a matched-release repeat. Keep that calibration gap and the archived
steering oscillations open. The initial candidate labels measure
CPU/CUDA agreement within a specified model. Native finish and
legality remain separate acceptance checks. City fixtures remain deferred.

The Stage 1 archive `re/race-baselines/autopilot-stage1-hardware-v1/`
links the hardware probes and matched Fair Play receipts. At 524,288
queries OptiX agreed with the Rust hit classification on all three
routes. Forest repeated one differing primitive pair 24 times with
the same material. Standard CUDA returns a point and normal. The
OptiX prototype returns primitive and distance, so compare a common
return contract before promoting any timing ratio. The Tensor test's
first learned scorer missed most held-out winners and did not improve
the resident kernel time. It stays out of the acceptance pipeline.

The [accelerator audit](RACE_STEERING.md#optix-and-tensor-audit)
compares equal ray output layouts and isolates Tensor packing and
duplicate work. Keep OptiX as a geometry candidate path until
endpoint and overlapping-surface semantics are qualified.
Measure any verification cost with the same output layout and
resident batch policy. Tensor precision is secondary to scorer
quality in the current workload. Require recall on independent
routes and a reduction in full-model evaluations at unchanged
winner quality before using it for pruning.
