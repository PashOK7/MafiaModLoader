"""Join native regional-index camera samples to DXVK EndScene and managed uploads."""

import argparse
from bisect import bisect_left, bisect_right
from collections import defaultdict
from dataclasses import dataclass
import json
import math
from pathlib import Path
from dxvk_texture_coverage import correlate
from dxvk_texture_residency import eligible, mib


@dataclass(frozen=True)
class Transfer:
    key: int
    clock: int
    preload: bool
    dirty: int
    submitted: bool


def describe(output):
    capture = json.loads((output / "transition.json").read_bytes())
    logs = (output / "Game_d3d9.log").read_text(encoding="utf-8-sig", errors="replace").splitlines()
    lifetime, frames, _, clocks = correlate(logs)
    frequency = capture["frequency"]
    transfers = []
    for line in logs:
        _, separator, record = line.partition("MML_TEXTURE transfer ")
        if separator:
            key, _, clock, preload, dirty, submitted = map(int, record.split())
            transfers.append(Transfer(key, clock, bool(preload), dirty, bool(submitted)))
    assert transfers, "Use a backend with managed transfer audit"
    assert all(transfer.key in lifetime for transfer in transfers)
    by_id = defaultdict(list)
    for transfer in transfers:
        by_id[transfer.key].append(transfer)
    collected = [(view, bisect_left(clocks, view["clock"])) for view in capture["views"]]
    assert all(a[1] < b[1] for a, b in zip(collected, collected[1:])), "Repeated native EndScene match"
    arrivals = [(view, index) for view, index in collected
                if math.dist(view["eye"], capture["destination"]) < .1 and
                sum(a*b for a, b in zip(view["forward"], capture["opposite"])) > .995]
    assert arrivals, "The destination camera was not rendered"
    first, first_index = arrivals[0]
    assert 0 < first_index < len(clocks), "The arrival must have a previous and current EndScene"
    before_idx = [index for view, index in collected if index < first_index]
    assert before_idx, "The initial position was not rendered"
    assert before_idx[0] > 0, "The initial position needs a previous EndScene"
    previous_observed = set().union(*(frames[index].textures for index in before_idx))
    candidates = {key for key, entry in lifetime.items() if eligible(entry.texture)}
    watcher_start = clocks[before_idx[0] - 1]

    def amount(keys):
        return mib(sum(lifetime[key].texture.image_bytes for key in keys))

    def frame_result(view, index, seen):
        assert 0 < index < len(clocks)
        end = clocks[index]
        previous_end = clocks[index - 1]
        used = frames[index].textures & candidates
        fresh = used - seen
        requested_early = set()
        positive_early = set()
        prior_real_upload = {}
        uploaded_on_draw = {}
        failed_on_draw = {}
        for key in fresh:
            for transfer in by_id[key]:
                if transfer.clock > end:
                    break
                if watcher_start < transfer.clock <= previous_end and transfer.preload and transfer.submitted:
                    requested_early.add(key)
                    if transfer.dirty:
                        positive_early.add(key)
                if transfer.clock <= previous_end and transfer.dirty and transfer.submitted:
                    prior_real_upload[key] = transfer
                if previous_end < transfer.clock <= end and not transfer.preload:
                    if transfer.submitted:
                        uploaded_on_draw[key] = transfer
                    else:
                        failed_on_draw[key] = transfer
        return {"frame": frames[index].index, "used_managed": len(used), "new_managed": len(fresh),
                "new_mib": amount(fresh), "requests_before_scene": len(requested_early),
                "requested_mib": amount(requested_early), "earlier_observed_payloads": len(prior_real_upload),
                "early_preload_payloads": len(positive_early),
                "without_early_request": len(fresh - requested_early),
                "without_early_request_mib": amount(fresh - requested_early),
                "draw_uploads": len(uploaded_on_draw),
                "draw_dirty_mib": mib(sum(t.dirty for t in uploaded_on_draw.values())),
                "draw_upload_failures": len(failed_on_draw), "active": view["state"]["active"],
                "block_changes": view["state"]["block_changes"]}

    before_changes = capture["before"]["block_changes"]
    activated = next(((view, index) for view, index in arrivals
                      if view["state"]["block_changes"] > before_changes), None)
    useful = [t for t in transfers if watcher_start <= t.clock <= clocks[first_index - 1] and t.preload]
    result = {
        "first_arrival": frame_result(first, first_index, previous_observed),
        "first_native_block_change": None,
        "prior_preload_requests": len(useful),
        "prior_positive_preload_payloads": sum(t.dirty > 0 and t.submitted for t in useful),
        "prior_dirty_mib": mib(sum(t.dirty for t in useful if t.submitted)),
        "block_changes_total": arrivals[-1][0]["state"]["block_changes"] - before_changes,
    }
    if activated:
        view, index = activated
        previous = set().union(*(frames[i].textures for _, i in collected if i < index))
        result["first_native_block_change"] = frame_result(view, index, previous)
        result["block_change_ms_after_arrival"] = round((view["clock"] - first["clock"]) * 1000 / frequency, 2)
    pictures = output / "pictures.json"
    if pictures.is_file():
        shots = json.loads(pictures.read_bytes())
        result["pictures"] = {"drops": shots["dropped"], "matched": len(shots["matched"]),
            "arrival_frames": [frames[bisect_right(clocks, round(p["wall_s"] * frequency)) - 1].index
                               for p in shots["matched"]]}
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path, help="a capture folder or a run containing one folder per game")
    args = parser.parse_args()
    folders = [args.run] if (args.run / "transition.json").is_file() else sorted(args.run.iterdir())
    try:
        report = {folder.name: describe(folder) for folder in folders if (folder / "transition.json").is_file()}
    except (OSError, KeyError, ValueError, AssertionError) as error:
        parser.error(str(error))
    if not report:
        parser.error("No transition.json beside a DXVK log")
    print(json.dumps(report, indent=2))
