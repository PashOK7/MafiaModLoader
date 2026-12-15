"""Replay candidate texture residency windows from DXVK's per-EndScene sampler trace."""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from dataclasses import dataclass
import json
from pathlib import Path

from dxvk_texture_audit import MIB, Texture


@dataclass
class Lifetime:
    texture: Texture
    first_tick: int
    last_tick: int | None = None


@dataclass
class Frame:
    index: int
    tick: int
    textures: frozenset[int]


def eligible(texture):
    # Keep mutable, shared and automatically generated GPU mip contents out of the model.
    return texture.managed_2d() and texture.usage == 0


def read_trace(lines):
    lifetimes = {}
    frames = []
    for line in lines:
        _, marker, record = line.partition("MML_TEXTURE ")
        if not marker:
            continue
        op, *fields = record.split()
        key, tick, *values = map(int, fields)
        if op == "create":
            if key in lifetimes:
                raise ValueError(f"Texture ID reappeared: {key}")
            lifetimes[key] = Lifetime(Texture(*values), tick)
        elif op == "destroy":
            lifetimes[key].last_tick = tick
        elif op == "frame":
            count, *ids = values
            unique = frozenset(ids)
            if count != len(unique) or len(ids) != count or not unique <= lifetimes.keys():
                raise ValueError(f"Invalid frame texture list: {key}")
            if frames and (key != frames[-1].index + 1 or tick < frames[-1].tick):
                raise ValueError(f"Missing or out-of-order frame: {key}")
            frames.append(Frame(key, tick, unique))
    if not frames:
        raise ValueError("No texture frames. Launch the patched DXVK with MML_DXVK_TEXTURE_FRAMES=1.")
    return lifetimes, frames


def mib(value):
    return round(value / MIB, 1)


def replay_prefetch(schedule, samples, sizes, budget):
    draws = defaultdict(list)
    for index, ids in enumerate(samples):
        for texture in ids:
            draws[texture].append(index)

    _, wanted = schedule[0]
    ready = {key: sizes[key] for key in wanted}
    peak_late = total_late = late_scenes = uploaded = 0
    for index, wanted in schedule[1:]:
        ready = {key: amount for key, amount in ready.items() if key in wanted}
        pending = [key for key in wanted if ready.get(key, 0) < sizes[key]]
        pending.sort(key=lambda key: (draws[key][bisect_left(draws[key], index)], key))
        remaining = budget
        for key in pending:
            if not remaining:
                break
            amount = min(remaining, sizes[key] - ready.get(key, 0))
            ready[key] = ready.get(key, 0) + amount
            remaining -= amount
        uploaded += budget - remaining
        late = 0
        for key in samples[index]:
            late += sizes[key] - ready.get(key, 0)
            # Charge any first-use fill outside the scheduled budget to this scene.
            ready[key] = sizes[key]
        peak_late = max(peak_late, late)
        total_late += late
        late_scenes += int(late > 0)

    return {
        "budget_per_scene_mib": mib(budget),
        "initially_ready_mib": mib(sum(sizes[key] for key in schedule[0][1])),
        "late_scenes": late_scenes,
        "peak_unscheduled_before_draw_mib": mib(peak_late),
        "total_unscheduled_before_draw_mib": mib(total_late),
        "scheduled_uploads_mib": mib(uploaded),
    }


def range_stats(lifetimes, frames, begin, end, keep_ms, prefetch_ms, prefetch_scenes=None, upload_mib=None):
    sizes = {key: event.texture.image_bytes for key, event in lifetimes.items() if eligible(event.texture)}
    timestamps = [frame.tick for frame in frames]
    candidates = set(sizes)
    samples = [frame.textures & candidates for frame in frames]
    begin_index = bisect_left(timestamps, begin)
    end_index = bisect_right(timestamps, end)
    if begin_index == end_index:
        raise ValueError(f"No captured frames between ticks {begin} and {end}")

    def size(ids):
        return sum(sizes[key] for key in ids)

    def alive_at(key, tick):
        span = lifetimes[key]
        return span.first_tick <= tick and (span.last_tick is None or tick <= span.last_tick)

    births = sorted((lifetimes[key].first_tick, size) for key, size in sizes.items())
    retirements = sorted((lifetimes[key].last_tick, size) for key, size in sizes.items()
                         if lifetimes[key].last_tick is not None)
    born = retired = live_bytes = 0
    retained = Counter()
    left = right = bisect_left(timestamps, timestamps[begin_index] - keep_ms)
    in_gpu = set()
    observed = set()
    peak_resident = peak_on_draw = peak_loaded = peak_reload = peak_unready = 0
    baseline_peak = 0
    schedule = []
    for index in range(begin_index, end_index):
        now = timestamps[index]
        end_of_window = (min(index + prefetch_scenes + 1, len(frames)) if prefetch_scenes is not None
                         else bisect_right(timestamps, now + prefetch_ms))
        while right < end_of_window:
            retained.update(samples[right])
            right += 1
        start_of_window = bisect_left(timestamps, now - keep_ms)
        while left < start_of_window:
            for key in samples[left]:
                retained[key] -= 1
                if retained[key] == 0:
                    del retained[key]
            left += 1

        used = samples[index]
        candidate = {key for key in retained if alive_at(key, now)} | used
        while born < len(births) and births[born][0] <= now:
            live_bytes += births[born][1]
            born += 1
        while retired < len(retirements) and retirements[retired][0] < now:
            live_bytes -= retirements[retired][1]
            retired += 1
        # The first simulated frame starts with its predicted set already resident.
        if index != begin_index:
            loaded = candidate - in_gpu
            peak_loaded = max(peak_loaded, size(loaded))
            peak_reload = max(peak_reload, size(loaded & observed))
            peak_unready = max(peak_unready, size(loaded & used))
        observed.update(used)
        baseline_peak = max(baseline_peak, live_bytes)
        peak_resident = max(peak_resident, size(candidate))
        peak_on_draw = max(peak_on_draw, size(used))
        in_gpu = candidate
        if upload_mib is not None:
            schedule.append((index, candidate))

    result = {
        "scene_count": end_index - begin_index,
        "keep_ms": keep_ms,
        "future_visibility_ms": prefetch_ms if prefetch_scenes is None else None,
        "future_visibility_scenes": prefetch_scenes,
        "peak_live_eligible_mib": mib(baseline_peak),
        "peak_single_scene_textures_mib": mib(peak_on_draw),
        "eligible_used_in_range_mib": mib(size(observed)),
        "peak_simulated_resident_mib": mib(peak_resident),
        "peak_new_upload_batch_mib": mib(peak_loaded),
        "peak_reload_batch_mib": mib(peak_reload),
        "peak_draw_with_no_prior_residency_mib": mib(peak_unready),
    }
    if upload_mib is not None:
        result["bounded_prefetch"] = replay_prefetch(schedule, samples, sizes, upload_mib * MIB)
    return result


def route_stats(lifetimes, frames, route):
    sizes = {key: event.texture.image_bytes for key, event in lifetimes.items() if eligible(event.texture)}
    candidates = set(sizes)
    timestamps = [frame.tick for frame in frames]
    answer = []
    previous = None
    for phase in route:
        start = bisect_left(timestamps, phase["begin"])
        end = bisect_right(timestamps, phase["end"])
        if start == end:
            raise ValueError(f"No rendered scene for {phase['label']}")
        samples = [frame.textures & candidates for frame in frames[start:end]]
        visible = frozenset().union(*samples)
        eye = phase["camera"]["eye"]
        row = {
            "label": phase["label"],
            "scenes": len(samples),
            "time_ms": phase["end"] - phase["begin"],
            "visible_mib": mib(sum(sizes[key] for key in visible)),
        }
        if previous is not None:
            previous_label, previous_eye, previous_visible = previous
            row.update(
                previous=previous_label,
                camera_displacement_m=round(sum((x-y)**2 for x, y in zip(eye, previous_eye))**0.5, 2),
                first_scene_new_mib=mib(sum(sizes[key] for key in samples[0] - previous_visible)),
                both_views_mib=mib(sum(sizes[key] for key in visible | previous_visible)),
            )
        answer.append(row)
        previous = phase["label"], eye, visible
    return answer


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--begin", type=int)
    parser.add_argument("--end", type=int)
    parser.add_argument("--route", type=Path, help="capture route markers in GetTickCount64 milliseconds")
    parser.add_argument("--keep-ms", type=int, default=3000)
    parser.add_argument("--upload-mib", type=int, help="cap scheduled uploads per captured EndScene")
    lookahead = parser.add_mutually_exclusive_group()
    lookahead.add_argument("--prefetch-ms", type=int, default=500,
                           help="lookahead in milliseconds using future scenes from the recording")
    lookahead.add_argument("--prefetch-scenes", type=int,
                           help="lookahead in EndScene intervals using the recording")
    args = parser.parse_args()
    if args.keep_ms < 0 or args.prefetch_ms < 0 or (args.prefetch_scenes is not None and args.prefetch_scenes < 0):
        parser.error("Residency windows must be nonnegative")
    if args.upload_mib is not None and args.upload_mib < 1:
        parser.error("Upload budget must be positive")
    try:
        with args.log.open(encoding="utf-8-sig", errors="replace") as log:
            textures, frames = read_trace(log)
        route = json.loads(args.route.read_bytes())["route"] if args.route else []
        begin = route[0]["begin"] if route else frames[0].tick
        end = route[-1]["end"] if route else frames[-1].tick
        result = range_stats(textures, frames,
                             begin if args.begin is None else args.begin,
                             end if args.end is None else args.end,
                             args.keep_ms, args.prefetch_ms, args.prefetch_scenes, args.upload_mib)
        if route:
            result["route_changes"] = route_stats(textures, frames, route)
    except (OSError, KeyError, ValueError) as err:
        parser.error(str(err))
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
