# Vehicle telemetry and trajectory baselines

`vehicle.trace` keeps up to 3.5 seconds of occupied-car history in RAM. Its
manual capture can include the approach and the aftermath of an incident. The
automatic incident capture still writes at its trigger. Schema 1 now carries
the world-space forward axis and native wheel steering angle alongside the
existing position, velocity, controls, wheel loads and contact marks.

## Reproduce

Build the x86 loader and install it in the configured labs. From the repo root:

```bat
python tests/game/run.py vehicle_prediction vehicle_trace --profile 1.2=4 --profile 1.0=Run
python tools/vehicle_prediction.py PATH_TO_CAPTURE\vehicle-trace.json
```

The native cases print the paths to each manual capture under `build/`. They
use the small-city freeride with traffic and pedestrians disabled and restore
its starting save between manoeuvres. The analysis tool accepts multiple
captures and prints per-file JSON with the sample count, median and p95 error
in metres for each horizon and model. Older schema-1 captures are readable.

The three models extrapolate constant planar velocity, constant planar
acceleration, or constant speed with a constant turn rate. Acceleration and
turn rate use the newest observation and the most recent observation at least
100 ms earlier. The clock sums `mission_step_ms`. Position and velocity come
from the same post-native phase. Actual points are interpolated between
adjacent samples at 100, 250 and 500 ms. Missing ticks or steps larger than
100 ms break the span. Contact marks in the evaluation window classify errors
after the prediction has been made. Origins below 1 m/s are reported separately
when the window contains no recorded contact. Contact times have tick resolution.

## Lab baseline

Two repetitions per game build, four manoeuvres per repetition. The start car
reached about 3 to 5 m/s. The reported intervals span the two builds and use p95
after pooling the two repetitions for each build. Windows overlap within a run.

| Manoeuvre | Horizon | Constant velocity p95 | Constant acceleration p95 |
|---|---:|---:|---:|
| Acceleration and coast | 250 ms | 0.108–0.114 m | 0.087–0.088 m |
| Braking | 250 ms | 0.213–0.216 m | 0.152–0.200 m |
| Turn | 250 ms | 0.097–0.102 m | 0.121–0.122 m |
| Windows containing a vehicle impact | 500 ms | 1.270–1.384 m | 1.795–1.826 m |

The turn-rate model did not improve p95 over constant velocity in the turn
fixture. That fixture includes entry and exit phases at low speed. The results
do not establish performance on kerbs, road camber, fast corners, or other
vehicle models. They support offline comparison and do not establish that a
forecast should drive the controls.

The traces contain first and reverse gear only. For a manual gearbox assistant,
record controlled upshifts and downshifts under load across several cars.
Verify the native gear ratios and compare predicted RPM after each shift with
measured RPM. Start with advisory outputs and assess
repeat recommendations around shift boundaries. A steering assistant needs
separate longer runs, distinct speed ranges and road/contact coverage before
settling the SDK's runtime prediction contract.
