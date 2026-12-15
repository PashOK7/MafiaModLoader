"""Compare SDK source sets with the textures used after a captured camera turn."""

import argparse
from bisect import bisect_left
from collections import defaultdict
import json
import math
from pathlib import Path

from dxvk_texture_residency import eligible, mib, read_trace


def correlate(lines):
    lifetime, frames = read_trace(lines)
    identities = defaultdict(list)
    clocks = []
    for line in lines:
        _, separator, record = line.partition("MML_TEXTURE ")
        if not separator:
            continue
        kind, *fields = record.split()
        if kind == "handle":
            key, tick, _, interop = map(int, fields)
            if lifetime[key].first_tick != tick:
                raise ValueError(f"Texture handle does not match creation: {key}")
            identities[interop].append(key)
        elif kind == "clock":
            frame, tick, clock = map(int, fields)
            clocks.append((clock, frame, tick))
    expected = [(frame.index, frame.tick) for frame in frames]
    if not identities or [(frame, tick) for _, frame, tick in clocks] != expected:
        raise ValueError("The trace needs a handle and a high-resolution clock for the same recording.")
    if any(a[0] > b[0] for a, b in zip(clocks, clocks[1:])):
        raise ValueError("Frame clocks are out of order.")
    return lifetime, frames, identities, [clock for clock, _, _ in clocks]


def camera_matches(view, eye, direction):
    return math.dist(view["eye"], eye) < 0.1 and sum(a*b for a, b in zip(view["forward"], direction)) > 0.995


def first_turn(capture, frames, clocks):
    eye = capture["eye"]
    before = after = None
    for view in capture["views"]:
        if camera_matches(view, eye, capture["opposite"]) and before is not None:
            after = view
            break
        if camera_matches(view, eye, capture["direction"]):
            before = view
    if before is None or after is None:
        raise ValueError("Both camera directions must appear in the SDK recording.")
    original = bisect_left(clocks, before["clock"])
    turned = bisect_left(clocks, after["clock"])
    if turned <= original or turned >= len(frames):
        raise ValueError("The SDK camera transition does not map to distinct recorded scenes.")
    return frames[original], frames[turned]


def evaluate(capture, lifetime, frames, identities, clocks):
    before, after = first_turn(capture, frames, clocks)
    needed = {key for key in after.textures if eligible(lifetime[key].texture)}
    new = needed - before.textures

    def size(keys):
        return mib(sum(lifetime[key].texture.image_bytes for key in keys))

    rows = []
    for snapshot in capture["collections"]:
        prepared = set()
        unmatched = 0
        for handle in snapshot["textures"]:
            living = [key for key in identities.get(handle, ())
                      if lifetime[key].first_tick <= snapshot["end"]
                      and (lifetime[key].last_tick is None or after.tick <= lifetime[key].last_tick)]
            if len(living) == 1:
                if eligible(lifetime[living[0]].texture):
                    prepared.add(living[0])
            else:
                unmatched += 1
        rows.append({
            "radius_m": snapshot["radius_m"],
            "collection_ms": round(snapshot["ms"], 2),
            "collected": snapshot["collected"],
            "source_handles": snapshot["wrapped_textures"],
            "interop_handles": len(snapshot["textures"]),
            "unmatched_interop_handles": unmatched,
            "missing_regions_by_reason": snapshot["missing"],
            "eligible_prepared_mib": size(prepared),
            "uncovered_first_scene_mib": size(needed - prepared),
            "uncovered_new_after_turn_mib": size(new - prepared),
        })
    return {
        "first_scene": after.index,
        "previous_scene": before.index,
        "first_scene_eligible_mib": size(needed),
        "new_after_turn_mib": size(new),
        "collections": rows,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("capture", type=Path, help="SDK source sets and rendered camera samples")
    args = parser.parse_args()
    try:
        lines = args.log.read_text(encoding="utf-8-sig", errors="replace").splitlines()
        capture = json.loads(args.capture.read_bytes())
        report = evaluate(capture, *correlate(lines))
    except (OSError, KeyError, ValueError) as err:
        parser.error(str(err))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
