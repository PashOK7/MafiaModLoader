"""Replay a static surface-map benchmark with the Stage 1 OptiX ray prototype."""

import argparse
import json
from pathlib import Path
import struct
import subprocess
from time import perf_counter


def report(*command):
    return json.loads(subprocess.check_output([str(arg) for arg in command]))


def write_json(path, data):
    with path.open("x", encoding="utf-8") as file:
        json.dump(data, file, indent=2, allow_nan=False)
        file.write("\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("rollout", "cubin", "optix", "ptx", "mesh", "scene", "fixture", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    args.output.mkdir()
    start = perf_counter()
    rays = report(args.rollout, "surface-map-probes", args.scene)["rays"]
    probe_build_ms = (perf_counter() - start) * 1000
    inputs = args.output / "probes.bin"
    outputs = args.output / "hits.bin"
    with inputs.open("xb") as file:
        for ray in rays:
            file.write(struct.pack("<7f", *ray["origin"], *(-v for v in ray["up"]), ray["reach"]))
    optix = None
    primitives = []
    optix_wall_ms = None
    if rays:
        start = perf_counter()
        optix = report(args.optix, args.ptx, args.mesh, inputs, outputs)
        optix_wall_ms = (perf_counter() - start) * 1000
        primitives = [primitive for primitive, _ in struct.iter_unpack("<If", outputs.read_bytes())]
        if optix["queries"] != len(rays) or len(primitives) != len(rays):
            raise RuntimeError("OptiX output length differs from the probe count")
    suggestions = args.output / "primitives.json"
    write_json(suggestions, primitives)
    result = report(args.rollout, "surface-map-bench", args.scene, args.fixture, suggestions, args.cubin)
    record = dict(probe_build_wall_ms=probe_build_ms, optix_process_wall_ms=optix_wall_ms,
                  optix=optix, comparison=result)
    write_json(args.output / "receipt.json", record)
    print(json.dumps(record, indent=2))


if __name__ == "__main__":
    main()
