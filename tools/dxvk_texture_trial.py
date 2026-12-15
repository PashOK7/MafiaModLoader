"""Verify physical SDK texture releases and GPU readiness against DXVK scenes."""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
import ctypes
import json
import math
from pathlib import Path
import statistics

from dxvk_texture_coverage import correlate


def load_capture(folder):
    return json.loads((folder / "shadow-lod.json").read_bytes())


def frame_times(capture):
    result = {}
    for label, phase in capture["phases"].items():
        times = sorted(phase["profile"]["frames"]["wall_ms"])
        if times:
            result[label] = {
                "frames": len(times), "median_ms": round(statistics.median(times), 3),
                "p95_ms": round(times[math.ceil(.95 * len(times)) - 1], 3),
                "p99_ms": round(times[math.ceil(.99 * len(times)) - 1], 3),
                "max_ms": round(times[-1], 3),
            }
    return result


def trial(folder, baseline):
    read_log = lambda name: (folder / name).read_text(encoding="utf-8-sig", errors="replace").splitlines()
    capture = load_capture(folder)
    lines = read_log("Game_d3d9.log")
    _, frames, _, clocks = correlate(lines)
    samples, releases, transfers, play = (defaultdict(list) for _ in range(4))
    for index, frame in enumerate(frames):
        for texture in frame.textures:
            samples[texture].append(index)
    for line in lines:
        _, marker, row = line.partition("MML_TEXTURE ")
        if not marker:
            continue
        kind, *fields = row.split()
        if kind == "reclaim":
            identity, _, clock, amount, allocator = map(int, fields)
            releases[identity].append((clock, amount, allocator))
        if kind == "transfer":
            identity, _, clock, explicit, amount, ok = map(int, fields)
            if amount and ok:
                transfers[identity].append((clock, bool(explicit)))
    for line in read_log("mml.log"):
        _, marker, row = line.partition("MML_TEXTURE_PLAN ")
        if marker:
            kind, identity, clock, amount, duration = row.split()
            play[int(identity)].append((kind, int(clock), int(amount), int(duration)))
    frequency = ctypes.c_int64()
    if not ctypes.windll.kernel32.QueryPerformanceFrequency(ctypes.byref(frequency)):
        raise RuntimeError("QueryPerformanceFrequency failed")
    phases = list(capture["phases"].items())
    starts = [phase["views"][0]["clock"] for _, phase in phases]
    finished = phases[-1][1]["views"][-1]["clock"]
    results = []
    timeline = []
    for identity, entries in releases.items():
        for index, (released, amount, allocator) in enumerate(entries):
            limit = entries[index + 1][0] if index + 1 < len(entries) else float("inf")
            events = {kind: clock for kind, clock, _, _ in play[identity] if released < clock < limit}
            restored = [(clock, explicit) for clock, explicit in transfers[identity] if released < clock < limit]
            draw = next((frame for frame in samples[identity]
                         if released < clocks[frame] < limit), None)
            ready = events.get("ready")
            phase = first_scene = lead = None
            result = "no_return_draw"
            if draw is not None and clocks[draw] <= finished:
                first_scene = frames[draw].index
                phase = phases[max(0, bisect_right(starts, clocks[draw]) - 1)][0]
                scene_start = clocks[draw - 1] if draw else 0
                observed = events.get("draw")
                if any(not explicit and stamp <= clocks[draw] for stamp, explicit in restored):
                    result = "draw_triggered_upload"
                elif ready and ready <= scene_start:
                    result = "ready_before_scene"
                    lead = (scene_start - ready) * 1000 / frequency.value
                elif ready and observed and ready <= observed <= clocks[draw]:
                    result = "ready_before_draw"
                    lead = (observed - ready) * 1000 / frequency.value
                else:
                    result = "readiness_missed_or_unproven"
            results.append({
                "id": identity, "image_bytes": amount, "allocator_bytes": allocator, "phase": phase,
                "first_scene": first_scene, "result": result, "ready_lead_ms": lead,
            })
            timeline.append((released, allocator))
            if restored:
                timeline.append((restored[0][0], -allocator))
    current = peak = 0
    for _, delta in sorted(timeline):
        current += delta
        peak = max(peak, current)
    upload_times = defaultdict(int)
    for entries in play.values():
        for kind, clock, _, elapsed in entries:
            if kind == "upload":
                upload_times[bisect_left(clocks, clock)] += elapsed
    return {
        "outcomes": dict(Counter(row["result"] for row in results)), "peak_allocator_bytes": peak,
        "released_total_bytes": sum(row["allocator_bytes"] for row in results), "releases": results,
        "plan_events": dict(Counter(kind for entries in play.values() for kind, *_ in entries)),
        "max_upload_cpu_us": max((elapsed for entries in play.values()
                                  for kind, *_, elapsed in entries if kind == "upload"), default=0),
        "max_frame_upload_cpu_us": max(upload_times.values(), default=0),
        "frame_times": {"baseline": frame_times(load_capture(baseline)), "trial": frame_times(capture)},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("trial", type=Path)
    args = parser.parse_args()
    results = {file.parent.name: trial(file.parent, args.baseline / file.parent.name)
               for file in sorted(args.trial.glob("*/shadow-lod.json"))}
    if not results:
        parser.error("No trial captures found.")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
