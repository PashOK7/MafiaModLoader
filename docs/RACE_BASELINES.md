# Racing regression baselines

## Three asphalt reference drives

These are Mafia 1.2 native witnesses for the autopilot development plan.
Report the full-route time and the former Forest split threshold
separately. The 32 s threshold is informational in current validation.

| Route | Vehicle | Reference | Native witness |
| --- | --- | ---: | --- |
| Countryside, 1,315.807 m and 28 gates | Bolt-Thrower (`thunderbird00.i3d`) | 39.712140 s | `re/race-baselines/countryside-1316m-2026-11-28/prepared-winner.json` |
| Forest right fork, bridge and T-junction, 2,285.965 m and 46 gates | Bolt-Thrower (`thunderbird00.i3d`) | 85.648650 s | `re/race-baselines/countryside-t-junction-2286m-2026-11-28/bolt-85.648650-witness.json` |
| Fair Play flying lap | Brubaker 4WD (`miller00.i3d`) | 80.090697 s manual | `re/race-baselines/fair-play-2026-11-29/manual-80.090697-ghost.json` |

Use the surveys under `countryside-1316m-2026-11-28`,
`countryside-t-junction-2286m-2026-11-28` and
`fair-play-brubaker-cold-1000-2026-11-29` within `re/race-baselines/`.
The 39.945649 s Countryside cold result is a separate baseline.
The 85.648650 s Forest record passed all 46 gates with no grass. Its gate
15 split was 33.211629 s. Use 86.092449 s with a 31.506837 s split for
the historical gate-15-under-32 s qualification.

### Persistent route labs

The local `labs` registry contains these reusable Mafia 1.2 copies.

| Route | Bridge selector | Installation |
| --- | --- | --- |
| Fair Play | `1.2` | `W:/MafiaLAB` |
| Countryside | `race-countryside` | `W:/MafiaRaceLab-Countryside` |
| Forest | `race-forest` | `W:/MafiaRaceLab-Forest` |

Use the 1.2 aliases with `bolt_fleet.py --game ALIAS` for the
Countryside and Forest fixtures. Fair Play uses the existing 1.2
selector. Treat simultaneous native validation as a separate load
condition when comparing frame pacing. Each launch and close targets
its own registered folder and exact PID.

The faster Forest witness preserves lane 0 of
`build/race-continuation-audit/replan-probe-traces.json`.
Its SHA-256 is `5c4b8f51f76e95d90e52e32469531b374b3176e43e5d984571404c83874bdfc3`.
The manual ghost SHA-256 is
`86ba9b44ce1a4b10a7132c99f17c9c5971b12aab5dcf9165906e132824707563`.
The manual lap is held out from optimizer inputs.

### Route-specific cold-search input

The Countryside CUDA worker fixture under `autopilot-stage2-native-cuda-v1`
shares the Forest contact mesh. Its observations precede the route fork.
The mesh loses projected permitted pavement at Countryside station
289.558 m and has no pavement samples at 518 subsequent survey stations.
Use the full 28-gate survey and route-specific contact triangles for a
Countryside cold search. `build/joint-cold-20261202/` records the projected
coverage comparison and the scene assembled from the native Countryside
material-1 survey. A wheel-level probe also found a narrow seam near
350 m, so centreline coverage is a preflight diagnostic. It does not
establish a legal four-wheel passage.

## Fair Play circuit, 2026-11-29

The recorded reference lap for the solo Mafia 1.2 `mise06-autodrom`
survey measures approximately 3,320 m. The test starts 500 m before
the first finish-line crossing. The scored flying lap runs between two
crossings of the physical finish line, with 46 ordered gates in the
receipt. The strict benchmark checks the loaded wheel materials from
the last solve of each tick and the accumulated grass flag from the
start of the run-up through the finish.

| Car and benchmark | Flying lap | Evidence |
| --- | ---: | --- |
| Brubaker 4WD, first native baseline | 108.839113 s | `build/fair-play-brubaker-first-native.json`, grass rule |
| Brubaker 4WD, CUDA search and native validation | 107.053951 s | `build/race-flying-cuda/brubaker-native.json`, asphalt rule |
| Brubaker 4WD, local pace continuation and native validation | 101.866545 s | `build/race-flying-cuda/brubaker-local-pace-native.json`, asphalt rule |
| Brubaker 4WD, line repair and native validation | 98.150289 s | `build/race-flying-cuda/brubaker-line-repair-native.json`, asphalt rule |
| Brubaker 4WD, joint line and action search with native validation | 90.075808 s | `build/race-flying-cuda/brubaker-joint-continued-native.json`, asphalt rule |
| Brubaker 4WD, measured braking search with native validation | 88.816880 s | `build/race-flying-cuda/brubaker-late-brake-followup-native.json`, asphalt rule |
| Falconer Yellowcar, CUDA search and CPU validation | 149.824659 s | `build/race-flying-cuda/falconer-plan.json`, asphalt rule, modeled |
| Falconer Yellowcar, local pace continuation and CPU validation | 148.422406 s | `build/race-flying-cuda/falconer-local-pace-plan.json`, asphalt rule, modeled |
| Falconer Yellowcar, line repair and native validation | 145.682668 s | `build/race-flying-cuda/falconer-line-repair-native.json`, asphalt rule |

The user comparison is 78.9 s. The supplied time has no matched
vehicle settings, trace, release or pavement audit attached. The
original game opponent recordings for both builds are in
`build/race-reference-a59v5jeb/`. They provide the surveyed gate
order and sampled positions with wall-clock timestamps. They have
27 native gates and a different timing contract from the solo test.

The checksummed local archive is `re/race-baselines/fair-play-2026-11-29/`.
It preserves the original pacer recordings, the plans, the native traces
and the executable and CUDA image. To
compare the reported steering issue, use the same timing planes in both
native traces. Gates 34–37 contained lap seconds 75–83 in the 101.867 s
run. Sector time fell from 10.213435 to 8.045142 s. Minimum speed rose
from 74.6 to 105.8 km/h and exit speed rose from 105.4 to 134.1 km/h.
The sum of absolute changes in the measured front-wheel angle across the
sector fell from 48.6 to 21.7 degrees. Service brake above 2 percent fell
from 1.552 to 0.784 s. Both runs passed the recorded pavement checks.

With the solo 1.2 lab open, reproduce the final plan in the game from
the repository root using a fresh receipt path.

```powershell
$baseline = 're/race-baselines/fair-play-brubaker-braking-2026-11-29'
& "$baseline/race-rollout.exe" fair-play drive "$baseline/brubaker-late-brake-followup-plan.json" build/fair-play-native-repeat.json
```

The joint search archive contains both search outputs, the native result,
and a replay of the first winner's actions on the original line. That
combination left asphalt in the model. The first winner's geometry and
target speeds with ordinary feedback took 97.015024 s on its matched
release, compared with 92.226508 s with the selected actions.
In the 90.075808 s result, gates 34–37 took 6.641332 s and minimum
speed rose to 136.7 km/h. Total front-wheel angle variation across the
same sector was 24.3 degrees.

The late-brake archive preserves the control search, the subsequent
searches, both improved native laps and the corresponding executable.
The first prolonged brake application moved 16.0 m later along the
baseline line. With a 3 percent pedal threshold its duration fell from
3.840 to 3.312 s and its mean command rose from 15.3 to 21.2 percent.
Speed fell from 71.1 to 58.0 km/h at gate 11 and rose from 93.8 to
94.4 km/h at gate 12. The complete gates 9–12 interval improved from
9.914 to 9.582 s. The brake pulse before gate 29 moved about 7.1 m later,
shortened from 0.320 to 0.224 s and rose from 42 to 85 percent.

## Fair Play cold search with a 1,000 m run-up

Both solvers started from the same freshly surveyed circuit with no timed
plan or stored actions. The first timing plane is 1,000.4 m from the release
along the surveyed reference. The 52 ordered gates include eleven run-up
gates. Only the interval between the two finish-line crossings scores.

| Measurement | Prior solver | Calibrated cold seeds |
| --- | ---: | ---: |
| Best modeled lap in the first CUDA batch | 115.355 s | 101.663 s |
| Search time at a 65 s dispatch budget | 75.582 s | 69.968 s |
| Best modeled lap after search | 108.832 s | 97.295 s |
| Native flying lap | 108.830 s | 97.258 s |
| Native run-up time | 34.895 s | 30.484 s |
| Native speed at first crossing | 178.1 km/h | 184.5 km/h |

The comparison uses separate fresh releases. Both native laps passed
all ordered gates and recorded pavement checks. In the calibrated run
the light brake application just after the first timing crossing lasted
0.816 s. The first sustained braking for the slow turn began 0.619 s
later in the lap and roughly 22 m farther along the approach than in
the prior solver's lap.

The run-up overlap and short-lift trials produced an additional clean
98.315931 s lap. It reduced service-brake application above 3 percent
in the first four seconds from 0.816 to 0.032 s. Time from the start
line to gate 14 fell from 2.687669 to 2.552655 s, and the minimum speed
in those four seconds rose from 162.3 to 184.8 km/h. It crossed the
start at 184.7 km/h and the finish at 184.8 km/h. The earlier
97.257539 s plan was quicker over the complete lap.

A separate one-batch diagnostic continued from the 97.257539 s plan
and retained its timed-lap geometry. It copied the late-lap route,
pace and gear-hold intervals into the run-up, then applied full power
through the brief post-start lift on the original line. Search time
was 10.543 s. The native replay finished in 96.696523 s and passed all
52 gates and recorded pavement checks.

| Native measurement | Original cold winner | Run-up diagnostic |
| --- | ---: | ---: |
| Run-up time | 30.484 s | 27.842 s |
| Speed at start | 184.5 km/h | 193.4 km/h |
| Speed at finish | 194.0 km/h | 193.9 km/h |
| Braking above 3 percent in the first four seconds | 0.816 s | 0.064 s |
| Start to gate 14 | 2.688 s | 2.452 s |

The archive is `re/race-baselines/fair-play-brubaker-cold-1000-2026-11-29/`.
The one-batch diagnostic is historical. Its original continuation
cannot establish whether the post-start lift was necessary. Current
brake changes require regeneration of the downstream line and actions.

### Shared rolling window continuation

The Brubaker continuation starts from the saved 96.696523 s native
plan above. Rust and CUDA agreed at 91.179028 s on the search release.
The search evaluated 5,045 CUDA candidates in 113.988 s with a 125 s
budget. The seven overlapping windows from 0–10 to 30–40 accounted
for 4,008 candidates and improved the qualified seed by 4.464 s.
With the same input and budget on a separate fresh release, the old
whole-lap search reached 91.143415 s in 132.378 s with 5,647 candidates.
At 114.88 s its best GPU lap was approximately 91.430 s.

On the fresh native release, Rust predicted 91.842928 s. The game
finished in 92.105091 s, 4.591 s ahead of the saved kilometer-run-up
baseline. All 52 ordered gates and recorded asphalt checks passed.
The car crossed the start at 193.4 km/h after a 27.839 s run-up.
Service braking above 3 percent occupied 0.064 s of the first four
timed seconds. The separate 500 m test retains its own 88.816880 s
record.

The checksummed archive is
`re/race-baselines/fair-play-brubaker-common-sectors-2026-11-29/`.
It contains both search plans, the new native replay, the runner and the
CUDA image. Use the geometry survey for current cold runs.

### Kerb policy and independently settled releases

The 1,000 m Brubaker benchmark now has a clean 88.149268 s native
lap with asphalt and kerbs allowed. The previous 92.105091 s kilometre
reference used asphalt alone. The human 80.090697 s reference passes
all the new timed gate spans and remains 8.058571 s faster.
All 52 native gates passed on the selected plan. The wheel observer
found 22 ticks on kerb and no grass or dirt contact.

The search used the 89.794033 s native plan as its incumbent,
screened 6,463 CUDA candidates and qualified 88.172182,
88.252811 and 88.230682 s on three captured settled starts.
The in-game replay used a fourth start with an 88.142112 s forecast.
The native start speed was 196.7 km/h versus 198.2 km/h in the manual
trace. The archived 86.196161 s single-release model plan did not
qualify in either native attempt.

Plans, replay receipts and the matched-gate audit are in
`build/fair-play-kerbs-20261129/`.

### Fresh standing releases

Score the run-up by speed at the exact start crossing and qualification
through the opening four gates. Keep elapsed time from the stationary
release to the line for diagnostics only. Score the complete lap from the start
crossing to the finish. Every candidate begins at the surveyed stationary
release. Saved run-up reuse remains disabled until a general improvement
beats the native manual entry speed of 198.181 km/h with a clean
continuation. The owner's ghost appears at the native start crossing on
every live Fair Play test.

At the actual stationary release, the fastest forecast that completes
the lap sets the entry-speed floor for choosing among the retained
policies. Use the quickest timed lap within 0.10 m/s of that entry.

The full-power approach revision found a 90.154 s native lap in
287.625 s including search and calibration. It started the lap at
189.496 km/h and passed all 52 gates on asphalt and kerbs. The separately
ranked opening reached 194.983 km/h in the model. The two receipts are
`power-approach-cold.json` and `power-approach-native.json` under
`build/fair-play-cold-target-20261129/`.

The earlier fastest qualified cold plan ran 89.903 s natively at
189.249 km/h on the timing line. Search and calibration took
281.269 s, with 14,073 CUDA trials. All 52 gates and legal native
wheel materials passed, and the ghost started at the same crossing.
The receipts are `joined-opening-cold.json` and
`joined-opening-native.json` in the same directory. A separate
194.991 km/h opening was disqualified by a later material 6 contact.
The compatibility-screened plan crossed at 194.985 km/h and ran a
clean 90.664 s native lap after 280.173 s of search and calibration.
Its receipts are `compatible-join-cold.json` and
`compatible-join-native.json`. A later fresh search with exit-speed
screening crossed at 196.212 km/h and completed a clean 94.494 s
native lap with all 52 gates and the synchronized ghost. Search and
calibration took 278.982 s. Its receipts are
`release-options-cold.json` and `release-options-native.json`.

The previous qualified native cold records were 89.171 s and
196.556 km/h at the timing line, measured on the same clean lap.
Search and calibration took 278.031 s with 14,503 CUDA trials and
zero reused approach ticks. All 52 gates and wheel materials
passed and the animated manual ghost started at the same crossing.
Native recovery applied one correction during the timed lap.
The receipts are `linked-pace-cold.json` and `linked-pace-native.json`.

The signed-bend revision raised the native cold line-speed record to
196.913 km/h with an 88.940 s lap. It qualified all 52
gates and wheel materials, synchronized the manual ghost and used
zero reused approach ticks. Search and calibration took 275.936 s
with 14,970 CUDA trials. There were no live recovery interventions.
The receipts are `signed-bends-cold.json` and `signed-bends-native.json`.

The current qualified native timing-line speed record is
197.751 km/h, achieved on a clean 86.820 s lap with the
synchronized manual ghost. Search and calibration took 553.862 s
and 30,052 CUDA rollouts from rest. The captured-release check
selected the first alternate because the nominal 84.774 s
policy could not finish from that state. The receipts are
`outside-linked-repair-extended-cold.json` and
`outside-linked-repair-extended-native.json`.

The full-route adaptive steering revision ran an 88.559 s native
cold lap. It crossed at 195.759 km/h and qualified all
52 gates, native wheel materials and the synchronized manual ghost.
Search and calibration took 280.981 s with 14,408 CUDA rollouts and
zero reused approach ticks. The receipts are
`adaptive-authority-cold.json` and `adaptive-authority-native.json`.

Adaptive steering enabled from the first gate after the timing line
previously set the five-minute record at 87.096 s and reached
196.878 km/h at the line. It qualified all 52 gates, allowed wheel
materials and the synchronized ghost. Search and calibration took
281.262 s with 15,882 CUDA rollouts and zero reused approach ticks.
The receipts are `timed-authority-cold.json` and
`timed-authority-native.json`.

The current five-minute search record is 86.129 s at 196.683 km/h
with all 52 gates, legal wheel contacts and the synchronized
ghost. Search and calibration took 279.606 s, with 15,520 CUDA
rollouts and zero reused ticks. The last joint field qualified
three of 146 complete proposals. The receipts are
`diverse-standing-openings-cold.json` and
`diverse-standing-openings-native.json`.

The earlier circuit-wide comparison ran 86.502 s at 196.564 km/h
after 280.664 s and 14,087 CUDA rollouts. Its circuit batch
accounted for 672 rollouts in 7.372 s on the device. The receipts are
`full-circuit-batch-cold.json` and `full-circuit-batch-native.json`.

The earlier extended 550 s search ran a qualified native cold lap
at 86.963 s and 196.660 km/h on the timing line. Search and calibration
took 555.435 s and 29,768 CUDA rollouts. The released policy qualified
all 52 gates, legal wheel contacts and the synchronized ghost.
The receipts are `window-temperature-extended-cold.json` and
`window-temperature-extended-native.json`.

The current extended-search record is 84.419 s at 196.901 km/h on the
timing line, with all 52 gates, legal wheel materials and the
synchronized four-wheel manual ghost. Search and calibration took
548.720 s with 29,668 CUDA rollouts and zero reused ticks. Live
recovery intervened twice. The receipts are
`timed-power-coverage-extended-cold.json` and
`timed-power-coverage-extended-native.json`.

The earlier linked-turn triplet record was 84.615 s at 194.998 km/h
after 546.312 s and 29,150 CUDA rollouts from rest. Three of seventeen
timed continuation joins qualified. The receipts are
`linked-triplets-extended-cold.json` and `linked-triplets-extended-native.json`.

The extended grade-aware search ran 86.198 s at 196.651 km/h with
all 52 gates, legal wheel materials, and the synchronized manual
ghost. Search and calibration took 544.615 s and 27,918 CUDA
rollouts from rest. Sixteen of nineteen continuation joins
qualified. The receipts are `graded-envelope-extended-cold.json`
and `graded-envelope-extended-native.json`.

The five-minute momentum comparison ran 86.603 s at 196.633 km/h
with all 52 gates, legal wheel contacts and the synchronized ghost.
Search and calibration took 276.318 s with 14,234 CUDA rollouts.
The receipts are `opening-repair-momentum-cold.json` and
`opening-repair-momentum-native.json`.

The equal-entry join comparison ran a clean 86.541 s at 196.603
km/h with all 52 gates and the synchronized manual ghost. Search
and calibration took 281.724 s and 15,111 CUDA rollouts from rest.
None of 116 proposed opening continuations passed the matched
full-lap speed floor. The receipts are `equal-entry-joins-cold.json`
and `equal-entry-joins-native.json`.

The next-gate and final-replan comparison screened 15,114 CUDA
rollouts in 283.207 s including calibration. One of 126 late
replans qualified. The resulting native lap was 88.815 s at
196.684 km/h with 52 gates and a synchronized ghost. The receipts
are `next-gate-final-replan-cold.json` and
`next-gate-final-replan-native.json`.

The linked standing-bend comparison ran a clean 86.583 s at
196.569 km/h with all 52 gates and a synchronized ghost. The
fresh search took 281.668 s including calibration with 14,358
CUDA rollouts. The receipts are `linked-standing-bends-cold.json`
and `linked-standing-bends-native.json`.

The grade and timing-line transition comparison ran a clean
87.463 s at 196.513 km/h with all 52 gates and synchronized ghost.
Search and calibration took 280.034 s with 16,330 CUDA rollouts.
The receipts are `graded-coverage-line-transition-cold.json`
and `graded-coverage-line-transition-native.json`.

The calibrated turn-in comparison ran 86.833 s at 196.579 km/h
with all 52 gates and a synchronized ghost. Search and calibration
took 282.050 s with 15,873 CUDA rollouts. The receipts are
`calibrated-turn-in-cold.json` and `calibrated-turn-in-native.json`.

The current line-speed record for a search within five minutes
is 197.006 km/h, with a clean 88.356 s lap and synchronized ghost.
Search and calibration took 283.653 s and 14,379 CUDA rollouts.
The receipts are `timed-field-budget-captured-join-cold.json` and
`timed-field-budget-captured-join-native.json`.

The extended powered turn-in comparison ran a clean 85.738 s at
196.701 km/h after 547.391 s and 31,494 CUDA rollouts. Its first
tight exit interval stayed above 73.338 km/h with 26.405 degrees
of measured steering in first gear under throttle. The receipts
are `powered-turn-in-extended-cold.json` and
`powered-turn-in-extended-native.json`.

The early handover comparison ran a clean 87.856 s at
196.704 km/h after 278.064 s and 15,141 CUDA rollouts.
The receipts are `early-join-refined-opening-cold.json` and
`early-join-refined-opening-native.json`.

The extended compact turn-in comparison ran a clean 85.636 s
at 196.637 km/h after 554.554 s and 29,927 CUDA rollouts. The
captured-state forecast selected the first alternate. The
receipts are `compact-powered-turn-extended-cold.json` and
`compact-powered-turn-extended-native.json`.

Timed power-loss proposals and a joined nominal sector seed gave
a clean native 86.529 s at 196.567 km/h after 281.120 s and
16,234 CUDA rollouts. The configured ghost started on the same
timing line, and 636 live checks raised no warnings. The receipts
are `timed-power-nominal-cold.json` and `timed-power-nominal-native.json`.

The extended four-bend comparison ran a clean 85.889 s at
196.622 km/h after 553.623 s and 29,693 CUDA rollouts from rest.
The first captured-state alternate finished with the synchronized
ghost and 632 warning-free live checks. The last sector sweep
generated no four-bend proposals. The receipts are
`four-linked-turns-extended-cold.json` and
`four-linked-turns-extended-native.json`.

The parallel-window comparison took 283.480 s after calibration
and search. Its native alternate crossed at 197.649 km/h, then
failed the material check after 32 gates when one wheel loaded
material 7. This run does not qualify as a clean lap or line-speed
record. Its receipts are `parallel-late-window-confirmation-cold.json`
and `parallel-late-window-confirmation-native.json`.

The successful manual-reference film ran 86.350 s at 196.656 km/h
after 277.641 s of search and calibration and 16,303 CUDA rollouts
from rest. It passed all 52 native gates, synchronized the ghost
and completed 635 live checks without warnings. The files are
`film-retry-fresh-cold.json`, `fair-play-next-best-retry-film-native.json`
and `fair-play-next-best.mp4`.

The first continuous refinement round ran 82.679 s natively at
196.896 km/h, starting from the previously qualified timed policy
and regenerating its opening. The result promoted automatically
and is recorded in `build/fair-play-optimizer/run-00001/native.json`.

The first search with continuation joins screened 13,863 CUDA rollouts
in 280.875 s including calibration. It crossed the line at 196.788 km/h
and synchronized the manual ghost. The fourth retained policy passed
the settled-release forecast in 88.511 s, then touched material 6 on
one wheel after 35 native gates. It does not qualify as a clean lap.
The receipts are `continuation-join-cold.json` and
`continuation-join-native.json`.

Alternating the ten-gate search with windows sized from measured speed,
calibrated braking and surveyed gate spacing produced a clean 88.349 s
lap at 196.722 km/h. Search and calibration took 273.230 s with
12,495 CUDA rollouts and zero reused ticks. It passed all 52 gates and
synchronized the ghost. It did not improve either native record.
The receipts are `physical-windows-cold.json` and `physical-windows-native.json`.

The powered-corner variant ran a clean 88.306 s at 196.630 km/h with
all 52 gates and the synchronized ghost. Its separately ranked opening
modeled 196.995 km/h. Search and calibration took 279.068 s with
12,931 CUDA rollouts and zero reused ticks. No live intervention was
needed. Its receipts are `powered-corner-cold.json` and
`powered-corner-native.json`.

The calibrated corner-envelope variant ran a clean 88.834 s at
196.624 km/h in the game, with all 52 gates and the synchronized
ghost. Search and calibration took 277.269 s with 13,298 CUDA
rollouts and zero reused ticks. The receipts are
`calibrated-corners-cold.json` and `calibrated-corners-native.json`.

The opening-exit continuation variant ran a clean 87.769 s at
196.601 km/h with all 52 gates and the synchronized ghost.
It screened 13,599 CUDA rollouts in 276.652 s including calibration,
with two alternate run-up joins and zero reused ticks. The receipts
are `opening-exit-rejoins-cold.json` and `opening-exit-rejoins-native.json`.

The power-window and reshaped run-up gear variants ran a clean
88.147 s at 196.721 km/h, with all 52 gates and the synchronized
ghost. Search and calibration took 274.874 s for 13,126 CUDA rollouts.
The receipts are `power-window-preference-cold.json` and
`power-window-preference-native.json`.

The downforce-envelope comparison completed a clean 87.366 s at
196.564 km/h with all 52 gates and the synchronized ghost. Search
and calibration took 283.698 s for 14,917 CUDA rollouts. The
separately ranked opening modeled 197.098 km/h. The receipts are
`downforce-corner-envelope-cold.json` and `downforce-corner-envelope-native.json`.

### First tight turn with a variable brake profile

The sector starts and finishes at the positions occupied at lap seconds 5
and 15 of the original kilometer-run-up replay. The optimizer also
measures from a guard gate before the original brake onset so that it
charges approach braking to the result.

| Brubaker plan | Sector, native | Guard to exit, native |
| --- | ---: | ---: |
| Original kilometer-run-up reference | 10.002931 s | 10.962377 s |
| Coupled continuation with flat main brake | 9.582214 s | 10.512984 s |
| Sampled variable brake profile | 9.572938 s | 10.502455 s |

All three 1.2 replays passed 20 ordered gates and recorded asphalt checks.
The variable profile's main application ranged from 25.1 to 32.1 percent
and lasted 2.320 s. It started at lap second 4.992, after a separate
32 ms precursor at 4.496 s. The difference between the two optimized
replays is smaller than the variation observed between individual releases.

The checksummed archive is
`re/race-baselines/fair-play-brubaker-first-turn-2026-11-29/`.

```powershell
$baseline = 're/race-baselines/fair-play-brubaker-first-turn-2026-11-29'
& "$baseline/race-rollout.exe" fair-play drive "$baseline/variable-brake-plan.json" build/fair-play-first-turn-repeat.json
```

### First turn with brake commands at 16 ms resolution

The spatial plan repeated at 9.581158 s between the sector gates.
The revised line and tick-brake plan ran 9.534521 s with all 20 gates
and asphalt checks passing. Exit speed rose from 108.8 to 110.0 km/h.
The native receipt verifies all 288 saved brake commands against the
applied trace. The brake search refined the two applications and the
gap between them. The second application started at lap second 7.678
instead of 8.050, with a mean command of 16.5 instead of 21.2 percent.
The minimum speed remained near 8.96 s.

The checksummed archive is
`re/race-baselines/fair-play-brubaker-tick-brake-2026-11-29/`.
It includes the 1.2 lab driver with tick-brake support.

```powershell
$baseline = 're/race-baselines/fair-play-brubaker-tick-brake-2026-11-29'
& "$baseline/race-rollout.exe" fair-play drive "$baseline/tick-plan.json" build/fair-play-tick-brake-repeat.json
```

### Alternate apex and entry/exit lines

Early, reference and late apex stations are crossed with inside and
outside entry and exit targets and with separate feedback and pedal
schedules. Three of 72 explicit combinations completed the two
initial CUDA screens. The regular continuation remained the quickest
in those searches. All four native replays in the comparison completed
the same gates with the recorded pavement checks passing.

| Brubaker search | Native sector, first | Native sector, repeat |
| --- | ---: | ---: |
| Control without the explicit apex combinations | 9.520309 s | 9.515499 s |
| Updated search followed by tick-brake refinement | 9.504362 s | 9.533717 s |

The archive is `re/race-baselines/fair-play-brubaker-apex-search-2026-11-29/`.
It includes the final planner's protected-beam checks for Brubaker
and for the Falconer Yellowcar standing-start route in Countryside.

### Progressive apex changes and a coasting gap

The revised exit line and control sequence were replayed after
restoring the prior approach. The native spatial plan covered the
first-turn sector in 9.484608 s. The per-tick variant covered it in
9.503005 s and verified 313 saved brake commands. Both passed the
20 ordered gates and recorded asphalt checks in Mafia 1.2. The
spatial plan coasted for about 0.43 s between brake applications.
Its exit speed was 110.0 km/h. The previous best was 9.504362 s.

The plans, model comparisons and native receipts are in
`re/race-baselines/fair-play-brubaker-apex-continuation-2026-11-29/`.

### Brake search with cooling

The Mafia 1.2 releases used the same starting placement, approach line
and spatial actions. The measured sector starts at gate 15 (zero-based)
and ends at gate 19. Each drive passed all 20 ordered gates on asphalt.

| Plan | Measured first-turn sector | Verified brake commands |
| --- | ---: | ---: |
| Spatial control | 9.473524 s | — |
| Earlier coordinate refinement | 9.485562 s | 313 |
| First cooled search | 9.458959 / 9.458864 s | 289 each |
| Continued cooled search | 9.449239 / 9.440199 s | 289 each |

The first CUDA search improved the model's guard-to-exit time by
0.035080 s after coordinate refinement. The second search added
0.006454 s after refining the saved schedule on its new calibration.
The two searches took 29.929 and 33.256 s, excluding live setup.
The plans and receipts are in
`re/race-baselines/fair-play-brubaker-thermal-2026-11-29/`.

### Paired exit proposals

The repeated brake-only continuation covered the first-turn sector in
9.414787 and 9.420145 s. Both Mafia 1.2 releases passed all 20 gates on
asphalt and verified 289 saved commands. The fresh control with the
previous plan took 9.460771 s.

The first paired brake, throttle and steering candidate ran 9.187498 s
on its clean release. A repeat put a wheel on material 6. A second
paired candidate also failed both native asphalt checks. The clean
brake-only continuation remains the repeatable benchmark. The plans and
receipts are in `re/race-baselines/fair-play-brubaker-joint-exit-2026-11-29/`.

## Countryside 1,316 m, 2026-11-28

The route is the 1,315.807 m Countryside Freeride survey in mission
`freekrajina`, driven in Mafia 1.2 with the Bolt-Thrower and secondary
controls. Its exact centerline, asphalt triangles, direction and 28 timing
gates are in the archived survey. The road network SHA-256 is
`3327f5c2bca3636db06f6bf3d6d1e5967658716b9189f34b32ff2e3e7c85ee5a`.

| Benchmark | Native finish | Conditions |
| --- | ---: | --- |
| Prepared-plan record | 39.712140 s | Lane 9 in the stage 40 comparison. The prepared plan used active Rust adjustments during the run. |
| Cold-search record | 39.945649 s | All 16 cars finished cleanly on wheel seed 583863. Rust built the plan from the survey and stationary calibration. |
| Previous clean cold result | 40.542814 s | The preceding cold run, preserved as a comparison ghost. |

The cold search took 291.413 s while video encoding was active. All seven
modeled scenarios finished in 39.934127–39.969876 s. Compare the prepared
and cold categories separately. For a cold regression check, preserve
the same inputs and report search wall time, the seven modeled finishes,
clean native finishes and cumulative timing-gate splits. Keep the historical
evidence when adding a new result.

The local snapshot is `re/race-baselines/countryside-1316m-2026-11-28/`,
outside the build output directory. Its manifest lists SHA-256 and size
for the survey, calibration, requests, policies, native receipts, winner
witnesses, executable, fixture DLL and Full HD video. The prepared preview
configuration and trace are retained for comparison. The record itself
used asynchronous adjustments.

Run a fresh cold search from the repository root with the current Rust
executable. Substitute the archived executable to reproduce the original
solver. The reproduction request fixes `starts` at one, as in the record.
Use a new filename for each result.

```powershell
$baseline = 're/race-baselines/countryside-1316m-2026-11-28'
$planner = 'build/race-rust/release/race-rollout.exe'
Get-Content -Raw -LiteralPath "$baseline/cold-request-reproduce.json" |
    & $planner route-cold "$baseline/calibration.json" > build/countryside-cold-new.json
```

To validate a newly generated plan in the 1.2 lab, use the same route and
sixteen cars. The two saved ghosts show the preceding cold run and the
prepared record. Use the newly measured winner's own witness when adding
the wheel overlay.

```powershell
python -B tests/game/bolt_fleet.py build/countryside-native-new.json --long-route "$baseline/survey.json" --sport --cold-result build/countryside-cold-new.json --deadline 48 --camera-lane 0 --lite --video --video-output build/countryside-native-new.mp4 --ghost "$baseline/preceding-cold-ghost.json" --ghost "$baseline/prepared-winner.json"
```

## Countryside right branch, 746 m

The Bolt-Thrower follows the right fork and finishes before the bridge in
the 1.2 lab, using secondary controls. The survey is
`build/bolt-branch-survey-43.json` and the seven-release model uses
`build/bolt-branch-request-43.json` and `build/bolt-branch-calibration-43.json`.

| Measurement | Finish | Evidence |
| --- | ---: | --- |
| Fastest clean native finish | 31.759128 s | `build/bolt-branch-record-film-70.json`, lane 1 |
| Fastest verified film | 31.767707 s | `build/bolt-branch-record-leader-71.json`, lane 0 |
| Historical native qualification | 31.960852 s | `build/bolt-branch-field-native-50.json`, lane 3 |
| Native winner repeated on the saved release and filmed | 31.990825 s | `build/bolt-branch-record-film-69.json`, lane 1 |
| Prior filmed temperature field | 32.052853 s | `build/bolt-branch-field-film-52.json`, lane 4 |
| Historical cold model, worst of seven | 32.006798 s | `build/bolt-branch-aggressive-180-plan-63.json` |
| First incumbent continuation, worst of seven | 31.762816 s | `build/bolt-branch-record-plan-69.json` |

The first continuation finished in 32.088867 s in the matched native
session and 31.759128 s in the next session. The second session's leader
changed between qualification and capture, so the camera footage was
rejected. A separate run filmed the continuation finishing in 31.767707 s
with the stock chase camera, projected wheel paths and native audio.
The two 31.990825 and 32.101276 s ghosts share the game clock. The
1920×1080 NVENC video and AAC audio passed full decode. The movie is
`build/bolt-branch-record-leader-71.mp4`.

The local snapshot is `re/race-baselines/countryside-right-branch-746m-2026-11-28/`.
Its manifest checksums the survey, calibration, search and native receipts,
record traces, two comparison ghosts, CUDA image and verified film.

The 2026-11-29 paired exit search ran 31.590315 s on the fixed
Bolt-Thrower release, against a repeatable 32.239163 s for the
archived plan on the same release and 32.042685 s for pressure-only
refinement. It passed all 15 gates and verified 297 brake commands.
The short finish is gate 15 on the bridge continuation below.
See `re/race-baselines/countryside-right-branch-746m-paired-2026-11-29/`.

## Countryside bridge and T-junction, 2,286 m

The full 46-gate route preserves the original approach timing. Qualifying
runs must reach gate 15 strictly below 32 s, complete every gate and
keep the wheels off grass. These Bolt-Thrower results use native 1.2
physics and secondary controls from the same fixed-release fingerprint.

| Measurement | Gate 15 | Finish |
| --- | ---: | ---: |
| Clean full-route winner and filmed repeat | 31.515946 s | 89.873262 s |
| Second clean contact-profile candidate | 31.515946 s | 90.065764 s |
| First comparison ghost | 31.686317 s | 94.288552 s |
| Second comparison ghost | 31.697262 s | 94.371108 s |

The search varied geometry, target speeds and controls across the whole
route. The clean winner was selected after testing reduced entry-speed
profiles around a wheel departure observed in native validation. The
saved comparison witnesses, wheel overlay and recording all run from
the same mission clock. Ghost motion uses every native 16 ms tick.

The checksummed snapshot is
`re/race-baselines/countryside-t-junction-2286m-2026-11-28/`. Reproduce the
filmed run in the 1.2 lab from the repository root.

```powershell
$baseline = 're/race-baselines/countryside-t-junction-2286m-2026-11-28'
python -B tests/game/bolt_fleet.py build/t-junction-repeat.json 1 --sport --long-route "$baseline/survey.json" --cold-result "$baseline/winner.json" --settle-seed 583863 --deadline 96 --lite --video --video-output build/t-junction-repeat.mp4 --video-encoder h264_nvenc --capture-every 2 --ghost "$baseline/comparison-94.289.json" --ghost "$baseline/comparison-94.371.json" --future-path "$baseline/winner-witness.json" --overlay-scene "$baseline/calibration.json"
```

### Wheel margin and line recovery

The fastest qualified native finish and its filmed repeat took
86.183863 s, with gate 15 in 31.507479 s. At the former 42–44 s exit
the matched spatial window took 1.687 s instead of 1.984 s. At the
former 72 s exit it took 1.239 s instead of 1.422 s. Both windows
recorded zero service brake in the winner.

The guarded model search adjusted entry profiles and throttle timing.
Its native trial still touched grass at the late exit. The line-only
recovery used the measured wheel positions to derive and test steering
reference changes with the same speeds and pedals. Native qualification
rejected five of the six modeled line candidates. See the checksummed
`re/race-baselines/countryside-t-junction-wheel-clearance-2026-11-28/`
snapshot and the geometry and fixture in the original snapshot above.

```powershell
$baseline = 're/race-baselines/countryside-t-junction-2286m-2026-11-28'
$line = 're/race-baselines/countryside-t-junction-wheel-clearance-2026-11-28'
python -B tests/game/bolt_fleet.py build/t-junction-line-repeat.json 1 --sport --long-route "$baseline/survey.json" --cold-result "$line/winner.json" --settle-seed 583863 --deadline 96 --lite --video --video-output build/t-junction-line-repeat.mp4 --video-encoder h264_nvenc --capture-every 2 --ghost "$baseline/winner-witness.json" --ghost "$baseline/comparison-94.289.json" --future-path "$line/winner-witness.json" --overlay-scene "$baseline/calibration.json"
```

### Model-only line and the second-gear comparison

The robust search used the surveyed geometry and the earlier
simulation-only seed. Its first native run, matched-start comparison,
and filmed repeat each finished in 86.092449 s with the protected
gate in 31.506837 s. Holding second in the last brief upshift cycle
qualified after reoptimizing the line, speed targets and pedals. It
took 86.696377 s. The comparable corner interval took 3.672206 s in
second versus 3.414086 s with the brief third gear.

The snapshot is
`re/race-baselines/countryside-t-junction-robust-line-2026-11-28/`.
It contains the local replay, bridge audit and both gear policies.

The 2026-11-29 paired brake, throttle and steering plan ran 86.749188 s
through all 46 gates on a matched Bolt-Thrower release in Mafia 1.2.
The pre-bridge gate took 31.771058 s. The fleet verified 206 brake
commands and kept the loaded wheels on asphalt and the bridge deck.
The recovered control took 86.973873 s and missed the 32 s split by
19 ms. The historical best remains 86.092449 s. See
`re/race-baselines/countryside-t-junction-paired-2026-11-29/`.

Recreate the search and filmed comparison from the repository root.

```powershell
$baseline = 're/race-baselines/countryside-t-junction-2286m-2026-11-28'
$clearance = 're/race-baselines/countryside-t-junction-wheel-clearance-2026-11-28'
$robust = 're/race-baselines/countryside-t-junction-robust-line-2026-11-28'
$planner = 'build/race-rust-wheel-88/release/race-rollout.exe'
& $planner route-robust-line "$baseline/calibration.json" "$baseline/model-request.json" "$clearance/guarded-search.json" "$robust/resident.cubin" 0.12
python -B tests/game/bolt_fleet.py build/t-junction-robust-repeat.json 1 --sport --long-route "$baseline/survey.json" --cold-result "$robust/winner.json" --settle-seed 583863 --deadline 96 --lite --video --video-output build/t-junction-robust-repeat.mp4 --video-encoder h264_nvenc --capture-every 2 --ghost "$robust/gear-hold-ghost.json" --ghost "$clearance/winner-witness.json" --future-path "$robust/winner-witness.json" --overlay-scene "$baseline/calibration.json"
```
