"""Summarize opt-in MML_DXVK_MEMORY_TRACE records in the loader's mml.log."""

import argparse
from collections import defaultdict
from datetime import datetime
import json
from pathlib import Path
import re


MIB = 1024 * 1024
MISSION = re.compile(r"\[host\] mission '([^']+)' (opens|loaded)")


def mib(value):
    return round(value / MIB, 1)


def elapsed_ms(opened, loaded):
    return round(((loaded - opened).total_seconds() % 86400) * 1000)


def summarize(samples):
    cpu = [sample["cpu"] for sample in samples if "cpu" in sample]
    heaps = defaultdict(list)
    for sample in samples:
        for heap in sample["heaps"]:
            heaps[heap[0]].append(heap)

    return {
        "samples": len(samples),
        "sources": sorted({sample["site"] for sample in samples}),
        "cpu": {
            "address_limit_mib": mib(cpu[0][0]),
            "min_free_address_mib": mib(min(row[1] for row in cpu)),
            "min_largest_free_region_mib": mib(min(row[2] for row in cpu)),
            "first_system_commit_mib": mib(cpu[0][3]),
            "peak_system_commit_mib": mib(max(row[3] for row in cpu)),
            "min_system_commit_headroom_mib": mib(min(row[4] - row[3] for row in cpu)),
            "peak_texture_mapping_mib": mib(max(row[6] for row in cpu)),
            "peak_texture_backing_mib": mib(max(row[5] for row in cpu)),
        } if cpu else None,
        "heaps": [{
            "index": index,
            "device_local": bool(rows[0][1] & 1),
            "peak_estimated_process_usage_mib": mib(max(row[3] for row in rows)),
            "min_reported_budget_headroom_mib": mib(min(row[2] - row[3] for row in rows)),
            "peak_dxvk_allocated_mib": mib(max(row[5] for row in rows)),
            "min_dxvk_budget_headroom_mib": mib(min(row[4] - row[5] for row in rows)),
            "peak_dxvk_used_mib": mib(max(row[6] for row in rows)),
        } for index, rows in sorted(heaps.items())],
    }


def scan(lines):
    samples = {}
    loads = []
    current = None
    phase = "startup"
    for line in lines:
        if match := MISSION.search(line):
            name, event = match.groups()
            clock = datetime.strptime(line.split()[0], "%H:%M:%S.%f")
            phase = f"{name}/{event}"
            if event == "opens":
                current = (name, clock)
            elif current and current[0] == name:
                loads.append({"name": name, "load_ms": elapsed_ms(current[1], clock)})
                current = None

        _, separator, record = line.partition("MML_MEMORY ")
        if not separator:
            continue
        kind, tick, site, *values = record.split()
        key = (int(tick), site)
        sample = samples.setdefault(key, {"phase": phase, "site": site, "heaps": []})
        row = tuple(map(int, values))
        if kind == "cpu" and len(row) == 7:
            sample["cpu"] = row
        elif kind == "heap" and len(row) == 7:
            sample["heaps"].append(row)
        else:
            raise ValueError(f"Unrecognized memory record: {record.rstrip()}")

    if not samples:
        raise ValueError("No memory samples. Enable MML_DXVK_MEMORY_TRACE before starting the game.")

    phases = defaultdict(list)
    for _, sample in sorted(samples.items()):
        phases[sample["phase"]].append(sample)
    return {
        "all": summarize(list(samples.values())),
        "phases": {name: summarize(group) for name, group in phases.items()},
        "mission_loads": loads,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    with args.log.open(encoding="utf-8-sig", errors="replace") as log:
        print(json.dumps(scan(log), indent=2))


if __name__ == "__main__":
    main()
