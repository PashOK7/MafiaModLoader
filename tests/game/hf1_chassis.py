"""Repeat a native Hf1 taxi drive on flat and seeded signed profiles.

Use the same real car, controls and startup state. Control durations are
whole periods of the step pattern, independent of the starting phase.
Only diagnostic child processes request the fixture. The release game
continues to draw its own road profiles. No route or race playback.
"""
import argparse
import json
import math
import os
import struct

from hf1_motion import PACE, TRACE, CITY, clocks, require, s, wait_elapsed
from hf1_irregular import PATTERNS, span
from hf1_subframe import memory

STEPS = {"16": (16000,), "4": (4000,), "0.5": (500,), **PATTERNS}


def profiles(g, car):
    shapes = []
    for w in car["wheels"]:
        flat, width, _, height, _ = struct.unpack("<5f", memory(g, int(w["wheel"], 16) + 0x1d0, 20))
        shapes.append((flat, width, height))
    return shapes


def measure(g, cycle, smooth, hand, phase):
    c = g.call
    wait_elapsed(g, 320)
    idle = c("car")
    require(idle["speed"] < .01 and abs(idle["rpm"] - 800) < 4 and len(idle["wheels"]) == 4 and
            math.dist(idle["pos"], [-1984.88, -4.9, 23.14]) < .02, idle)
    v = int(idle["car"], 16) + 0x98
    force, parking = struct.unpack("<2f", memory(g, v + 0x480, 8))
    brake, = struct.unpack("<f", memory(g, v + 0x498, 4))
    require(brake > 0 and force > 0 and parking > 0, (force, parking, brake))
    initial = profiles(g, idle)
    if not smooth:
        require(all(a > 0 and b > 0 and h != 0 for a, b, h in initial), initial)
    c(TRACE, start=True, car=True, ride=True, sync_key="F11",
      brake_ramp=brake, hand_ramp=parking, hand_max=force)
    gas = span(cycle, 3040)
    steps = [dict(action="Accelerate", frames=gas), dict(action="Steer Left", frames=gas, value=.15)]
    offset = gas
    if hand:
        frames = span(cycle, 320)
        steps.append(dict(action="Handbrake", frames=frames, after_frames=gas))
        offset += frames
    steps.append(dict(action="Brake", frames=span(cycle, 1680), after_frames=offset))
    # One virtual marker, one initial timer sample, two complete cycles
    # and a selected phase. The probe owns the clock for this entire test.
    delay = 2 + 2 * len(cycle) + phase
    for step in steps:
        step["after_frames"] = step.get("after_frames", 0) + delay
    steps.insert(0, dict(key="F11", frames=1))
    start = c(PACE)
    c("input.seq", steps=steps)
    origin = start["elapsed_ms"] + (2 * sum(cycle) + sum(cycle[:phase])) / 1000
    wait_elapsed(g, 2680, origin)
    moving = c("car")
    wait_elapsed(g, 7200, origin)
    end = c("car")
    coast = end["speed"]
    # The handbrake case engages reverse earlier. Keep the 7.2 s
    # observation and check the end of the resulting coast separately.
    if hand:
        wait_elapsed(g, 11520, origin)
        end = c("car")
    a = c(TRACE, stop=True)
    c("input.release")
    ride = a["ride"]
    final = profiles(g, end)
    require(smooth or final != initial, (initial, final))
    require(a["aligned"] and a["first_gas_ns"] == 1000 * cycle[phase], a)
    for pedal in (["hand", "brake"] if hand else ["brake"]):
        require(abs(ride[pedal]["first_dt"] * 1e6 - cycle[phase]) < .01, ride[pedal])
    require(abs(a["held_s"] - 3.04) < 1e-6 and a["max_error_ms"] < 1.01, a)
    require(a["edges"] == 1 and not a["repeated_edges"] and not a["repeats"], a)
    require(abs(a["updates"] - a["frames"]) <= 1 and abs(a["worlds"] - a["frames"]) <= 1, a)
    require(a["actor"]["pairs"] >= a["updates"] - 1 and not a["actor"]["misses"], a["actor"])
    require(abs(a["min_dt"] - min(cycle)*1e-6) < 1e-8 and abs(a["max_dt"] - max(cycle)*1e-6) < 1e-8, a)
    require(ride["moves"] > 0 and not ride["invalid"], ride)
    return dict(smooth=smooth, hand=hand, phase=phase, first_gas_ns=a["first_gas_ns"],
                profiles=initial, updates=a["updates"], zero_ms=a["zeros"],
                held=a["held_s"], peak=a["peak_speed"], steer=moving["steer_angle"],
                yaw=moving["body"]["angular_velocity"][1], speed=end["speed"], pos=end["pos"],
                speed_at_7200=coast, end_gear=end["gear"],
                settled=not end["body"]["awake"] and not any(end["body"]["angular_velocity"]) and
                not any(end["velocity"]), kg=idle["mass"], brake_ramp=brake, hand_ramp=parking, ride=ride)


def run(g, root, profile, cycle, smooth, hand, phase):
    for cap in clocks(g, [None, 0]):
        if cap is None:
            s.ep.wait_until(lambda: g.call("car"), lambda a: a["speed"] < .01 and abs(a["rpm"] - 800) < 3, 90)
        else:
            result = measure(g, cycle, smooth, hand, phase)
    return dict(cycle=cycle, drive=result)


def validate(d):
    r = d["ride"]
    require(7.7 < d["peak"] < 8.7 and .1 < abs(d["yaw"]) < .26 and .07 < abs(d["steer"]) < .15, d)
    require(d["speed"] == 0 and d["settled"] and all(math.isfinite(x) for x in d["pos"]), d)
    # Bound a shock on this road by the weight of the entire car. This
    # is a regression assertion for the initial taxi drive, never a limit
    # on the forces in the engine or on the SDK telemetry.
    require(0 < r["peak_n"] < d["kg"] * 9.81 and r["peak_y"] < .3 and r["bottom"] == 0 and r["lost"] < .05, d)
    for pedal in (["hand", "brake"] if d["hand"] else ["brake"]):
        p = r[pedal]
        duration = d[pedal + "_ramp"]
        require(p["presses"] == 1 and p["frames"] and p["error"] < .00001, d)
        require(abs(p["first"] - p["first_dt"] / duration) < .00001, d)
        if pedal == "hand":
            require(abs(p["peak"] - min(1., .32 / duration)) < .00001, d)
        elif d["hand"]:
            # Reverse turns the brake key into throttle before the ramp
            # is necessarily saturated. Verify the transition itself.
            require(p["reverse_frames"] and d["end_gear"] == -1 and 0 < p["peak"] <= 1., d)
        else:
            require(p["peak"] == 1., d)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pattern", nargs="+", choices=list(STEPS), default=list(STEPS))
    parser.add_argument("--road", nargs="+", choices=("seeded", "smooth"), default=["seeded"])
    parser.add_argument("--seed", type=int, default=2026)
    parser.add_argument("--phase", nargs="+", type=int,
                        help="zero-based starting indices in each pattern (default 0)")
    parser.add_argument("--all-phases", action="store_true", help="repeat for every starting index")
    parser.add_argument("--hand", action="store_true", help="pull the handbrake for 320 ms before braking")
    parser.add_argument("--control", action="store_true", help="observe original wheel forces without pass criteria")
    args = parser.parse_args()
    require(0 <= args.seed < 2**32, args.seed)
    require(not (args.phase and args.all_phases), "choose one phase option")
    cases = []
    for name in args.pattern:
        cycle = STEPS[name]
        for phase in (range(len(cycle)) if args.all_phases else args.phase or [0]):
            require(0 <= phase < len(cycle), (name, phase))
            cases.append((cycle, phase))
    s.configure("fast")
    os.environ["MML_HF1_ROUGHNESS_SEED"] = str(args.seed)
    os.environ["MML_HF1_ROAD_CONTROL"] = str(int(args.control))
    for road in args.road:
        smooth = road == "smooth"
        os.environ["MML_HF1_SMOOTH_ROAD"] = str(int(smooth))
        drives = []
        for cycle, phase in cases:
            os.environ["MML_HF1_STEP_US"] = ",".join(map(str, cycle))
            row = s.ep.one(s.BUILD, lambda *a: run(*a, cycle, smooth, args.hand, phase), 4, CITY)
            d = row["drive"]
            print(json.dumps(dict(**row, control=args.control, seed=args.seed)), flush=True)
            if not smooth and drives:
                require(d["profiles"] == drives[0]["profiles"], d)
            drives.append(d)
            if not args.control:
                validate(d)
        if len(drives) > 1:
            peaks = [a["peak"] for a in drives]
            delta = max(math.dist(a["pos"], b["pos"]) for a in drives for b in drives)
            print(json.dumps(dict(road=road, peak_delta=max(peaks) - min(peaks), stop_delta=delta)), flush=True)


if __name__ == "__main__":
    main()
