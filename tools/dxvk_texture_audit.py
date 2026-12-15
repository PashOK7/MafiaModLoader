"""Summarize MML_DXVK_TEXTURE_AUDIT output from a DXVK D3D9 log."""

import argparse
from collections import defaultdict
from dataclasses import dataclass
import json
from pathlib import Path


MIB = 1024 * 1024
D3DPOOL_MANAGED = 1
D3DRTYPE_TEXTURE = 3


@dataclass
class Texture:
    width: int
    height: int
    depth: int
    levels: int
    layers: int
    format: int
    pool: int
    usage: int
    resource_type: int
    image_bytes: int
    packed_bytes: int
    shared: int
    last_sample_ms: int | None = None

    def managed_2d(self):
        return self.pool == D3DPOOL_MANAGED and self.resource_type == D3DRTYPE_TEXTURE and not self.shared


def total(textures):
    return {
        "count": len(textures),
        "image_mib": round(sum(t.image_bytes for t in textures) / MIB, 2),
    }


def scan(lines, after_frame, recent_ms):
    images = {}
    heap_samples = []
    image_samples = []
    dimensions = []
    for line in lines:
        _, marker, record = line.partition("MML_TEXTURE ")
        if not marker:
            continue
        op, *fields = record.split()
        key, tick, *values = map(int, fields)
        if op == "create":
            images[key] = Texture(*values)
        elif op == "destroy":
            images.pop(key, None)
        elif op == "sample" and key in images:
            images[key].last_sample_ms = tick
        elif op == "frame":
            for texture_id in values[1:]:
                if texture_id in images:
                    images[texture_id].last_sample_ms = tick
        elif op == "heap" and tick >= after_frame:
            heap, flags, budget, estimate, allocated, used = values
            heap_samples.append({
                "frame": tick,
                "heap": heap,
                "device_local": bool(flags & 1),
                "driver_budget_mib": round(budget / MIB, 2),
                "process_usage_estimate_mib": round(estimate / MIB, 2),
                "dxvk_allocated_mib": round(allocated / MIB, 2),
                "dxvk_used_mib": round(used / MIB, 2),
            })
            if heap == 0:
                # The heap event identifies the snapshot. Its first field is monotonic time.
                managed = [image for image in images.values() if image.managed_2d()]
                recent = [t for t in managed if t.last_sample_ms is not None and key - t.last_sample_ms <= recent_ms]
                unsampled = [t for t in managed if t.last_sample_ms is None]
                groups = defaultdict(list)
                for t in managed:
                    groups[t.width, t.height, t.levels, t.format].append(t)
                dimensions = [{
                    "width": w, "height": h, "mips": levels, "d3d_format": fmt, **total(textures),
                } for (w, h, levels, fmt), textures in groups.items()]
                image_samples.append({
                    "frame": tick, "all_images": total(list(images.values())), "managed_2d": total(managed),
                    "sampled_recently": total(recent), "no_sample_recorded_since_creation": total(unsampled),
                })
    if not heap_samples:
        raise ValueError("No matching heap snapshots. Enable MML_DXVK_TEXTURE_AUDIT and let the game present frames.")
    return {
        "recent_window_ms": recent_ms,
        "heap_samples": heap_samples,
        "image_samples": image_samples,
        "top_managed_2d_at_last_sample": sorted(dimensions, key=lambda group: group["image_mib"], reverse=True)[:20],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--after-frame", type=int, default=0)
    parser.add_argument("--recent-ms", type=int, default=3000)
    args = parser.parse_args()
    if args.recent_ms < 1 or args.after_frame < 0:
        parser.error("recent-ms must be positive and after-frame must be nonnegative")
    try:
        with args.log.open(encoding="utf-8-sig", errors="replace") as log:
            report = scan(log, args.after_frame, args.recent_ms)
    except (OSError, ValueError) as err:
        parser.error(str(err))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
