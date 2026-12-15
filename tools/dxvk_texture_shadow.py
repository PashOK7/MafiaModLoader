"""Join regional SDK audit transitions to the texture samples recorded by DXVK."""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from dataclasses import dataclass
import json
from pathlib import Path

from dxvk_texture_coverage import correlate
from dxvk_texture_residency import eligible


@dataclass
class Retirement:
    identity: int
    begin: int
    image_bytes: int
    queued: int | None = None
    ready: int | None = None
    forgotten: int | None = None
    end: int | None = None
    first_host_draw: int | None = None
    first_host_draw_mapped: bool | None = None


def analyze(capture, lines):
    lifetimes, frames, _, clocks = correlate(lines)
    handles = defaultdict(list)
    for line in lines:
        _, marker, record = line.partition("MML_TEXTURE ")
        if not marker:
            continue
        op, *fields = record.split()
        if op == "handle":
            identity, _, native, interop = map(int, fields)
            for handle in {native, interop}:
                handles[handle].append(identity)
        elif op == "reclaim":
            raise ValueError("An audit capture must not release any real texture images.")

    phases = list(capture["phases"].items())
    transitions = list(capture.get("initial_events", []))
    transitions.extend(entry for _, phase in phases for entry in phase["events"])
    transitions.sort(key=lambda entry: entry[0])
    samples = defaultdict(list)
    first = bisect_left(clocks, min(transitions[0][0] if transitions else clocks[-1],
                                   phases[0][1]["views"][0]["clock"]))
    last_observation = max(phases[-1][1]["views"][-1]["clock"], transitions[-1][0] if transitions else 0)
    cutoff = min(len(clocks), bisect_left(clocks, last_observation) + 1)
    for index in range(first, cutoff):
        for identity in frames[index].textures:
            samples[identity].append(index)
    phase_starts = [phase["views"][0]["clock"] for _, phase in phases]
    active, retirements = {}, []
    unmatched = []
    invalid = []

    for clock, native, _, kind in transitions:
        if kind == 5:
            for entry in active.values():
                entry.end = clock
            active.clear()
            continue
        if kind == 1:
            if native in active:
                active[native].end = clock
            tick = frames[min(bisect_left(clocks, clock), len(frames) - 1)].tick
            matches = [ident for ident in handles[native] if lifetimes[ident].first_tick <= tick and
                       (lifetimes[ident].last_tick is None or tick <= lifetimes[ident].last_tick)]
            if len(matches) != 1:
                active.pop(native, None)
                unmatched.append([clock, native, matches])
                continue
            identity = matches[0]
            texture = lifetimes[identity].texture
            if not eligible(texture):
                invalid.append(identity)
            row = Retirement(identity, clock, texture.image_bytes)
            retirements.append(row)
            active[native] = row
        elif native in active:
            row = active[native]
            if kind == 2:
                row.queued = clock
            elif kind == 3:
                row.ready = row.end = clock
                active.pop(native)
            elif kind == 4:
                row.forgotten = clock
            elif kind in (6, 7) and row.first_host_draw is None:
                row.first_host_draw = clock
                row.first_host_draw_mapped = kind == 6

    outcomes = Counter()
    deadline_causes = Counter()
    rows = []
    for entry in retirements:
        index = bisect_right(clocks, entry.begin)
        drawing = samples[entry.identity]
        offset = bisect_left(drawing, index)
        draw_index = drawing[offset] if offset < len(drawing) else None
        result = "unused_on_recorded_route"
        when = None
        cause = None
        if draw_index is not None:
            begin_scene = clocks[draw_index - 1] if draw_index else 0
            if entry.ready and entry.ready <= begin_scene:
                result = "ready_before_scene"
            elif entry.end and entry.end <= begin_scene:
                result = "ownership_reset_before_draw"
            elif entry.ready and entry.ready <= clocks[draw_index]:
                result = "ready_during_first_scene"
            elif entry.forgotten and entry.forgotten <= clocks[draw_index]:
                result = "sampled_after_index_lost_it"
            else:
                result = "sampled_before_predicted_ready"
            if result in ("sampled_after_index_lost_it", "sampled_before_predicted_ready"):
                if entry.queued is None:
                    cause = "never_queued"
                elif entry.queued > clocks[draw_index]:
                    cause = "queued_after_first_scene"
                else:
                    cause = "queued_but_still_pending"
                deadline_causes[cause] += 1
            when = phases[max(0, bisect_right(phase_starts, clocks[draw_index]) - 1)][0]
        outcomes[result] += 1
        rows.append({**vars(entry), "outcome": result, "phase": when, "deadline_miss_cause": cause,
                     "first_sample_frame": frames[draw_index].index if draw_index is not None else None})

    events = []
    for entry in retirements:
        events.append((entry.begin, entry.image_bytes))
        stop = [time for time in (entry.end, entry.forgotten, entry.queued) if time is not None]
        if stop:
            events.append((min(stop), -entry.image_bytes))
    current = peak = 0
    for _, delta in sorted(events):
        current += delta
        peak = max(peak, current)
    return {"outcomes": dict(outcomes), "deadline_miss_causes": dict(deadline_causes),
            "per_transition": rows, "unmatched_releases": unmatched,
            "ineligible_releases": invalid, "peak_modeled_bytes": peak,
            "native_samples": len(samples), "phases": {label: phase["status"] for label, phase in phases}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="directory containing one or more live capture directories")
    parser.add_argument("--capture", choices=("regional", "frustum", "lod"), default="regional")
    args = parser.parse_args()
    results = {}
    name = "shadow.json" if args.capture == "regional" else f"shadow-{args.capture}.json"
    for capture in sorted(args.root.glob(f"*/{name}")):
        lines = (capture.parent / "Game_d3d9.log").read_text(encoding="utf-8-sig", errors="replace").splitlines()
        results[capture.parent.name] = analyze(json.loads(capture.read_text(encoding="utf-8")), lines)
    if not results:
        raise SystemExit("No captured shadow runs found")
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    main()
