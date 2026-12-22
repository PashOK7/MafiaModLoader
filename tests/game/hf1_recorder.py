"""Check source and actor clocks on Hf1 entered directly from a save.

The camera provider observes the actual I3D_camera, then declines the
view. Inverting the f32 device transform can give an apparent shift of
millimetres even for a stationary camera far from the origin.
"""
import argparse
import json
import os
import struct

from hf1_motion import PACE, TRACE, CLIENT, PROBE, require, s, wait_elapsed
from hf1_subframe import memory


def clock(g):
    b = memory(g, "game+26bbe0", 0x1b0)
    state, = struct.unpack_from("<I", b, 0x158)
    real, scaled, rate = struct.unpack_from("<IIf", b, 0x1a0)
    require(state == 1 and rate == 1 and real == scaled, (state, rate, real, scaled))
    return real


def run(g, root, profile, slot, us):
    s.prepared_ready(root)
    s.pick(g, root, profile, slot, "fast", .1, 990104)
    c = g.call
    require(c(CLIENT + ".status")["owned"], "initial policy")
    c("mod.load", id=PROBE)
    try:
        require(c(PACE)["duration_ns"] == us*1000, "clock fixture")
        c(TRACE, start=True, native_camera=True)
        a = clock(g)
        wait_elapsed(g, 1020)
        b = clock(g)
        v = c(TRACE, stop=True)
        t = v["updates"]
        require(t > 50 and abs(v["frames"]-t) <= 1 and not v["repeats"], v)
        require(abs(b - a - t*us*.001) <= us * .001 * 8 + 5, (a, b, t))
        require(v["max_error_ms"] < 1.01, v)
        eye, f, joint = v["native_eye"], v["native_forward"], v["joint"]
        n = v["worlds"]
        require(eye["samples"] == f["samples"] == n, v)
        # All these recordings start with a slow pan. The gallery eye
        # stays fixed. Count aim changes separately from translations.
        require(f["exact"] > .90 * (n-1) and joint["exact"] > .90 * (n-1), v)
        if slot == 560:
            require(eye["chord"] == eye["distance"] == 0, eye)
        else:
            require(eye["exact"] > .9 * (n-1), eye)
        require(f["chord"] > .0001 and f["distance"] < f["chord"] * 1.18, f)
        return dict(slot=slot, step_us=us, start=a, end=b, worlds=n,
                    eye=eye, forward=f, joint=joint["exact"], device=v["eye"]["max_step"])
    finally:
        c("mod.unload", id=PROBE)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--slots", nargs="+", type=int, default=[290, 375, 385, 490, 560])
    parser.add_argument("--us", nargs="+", type=int, default=[500])
    args = parser.parse_args()
    s.configure("fast")
    for us in args.us:
        require(500 <= us <= 16000, us)
        os.environ["MML_HF1_STEP_US"] = str(us)
        for slot in args.slots:
            print(json.dumps(s.ep.one(s.BUILD, lambda *a: run(*a, slot, us), 4, dict(go="menu"))), flush=True)


if __name__ == "__main__":
    main()
