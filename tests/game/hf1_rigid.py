"""Verify Hf1 scene rigid-body integration and sleep eligibility after an impulse."""

import argparse
import json
import math
import os
import struct
import time

from hf1_fragments import program
from hf1_motion import PACE, clocks, require, s, wait_elapsed
from hf1_subframe import memory


def state(g, actor):
    # Both part slots, their selection, eligibility and step counter in
    # one bridge read. Retry if the actor is between two passes.
    for _ in range(25):
        g.call(PACE)
        time.sleep(.011)
        block = memory(g, actor, 0xc28)
        part, = struct.unpack_from("<I", block, 0xa8)
        delay, tick = struct.unpack_from("<2I", block, 0x140)
        steps, = struct.unpack_from("<I", block, 0x3f0)
        if part < 3 and tick == steps:
            return dict(delay=delay, steps=steps, awake=block[0xc24],
                        y=struct.unpack_from("<f", block, 0x170 + part*200)[0],
                        vy=struct.unpack_from("<f", block, 0x1bc + part*200)[0])
    raise AssertionError("no coherent body state")


def run(g, root, profile, us):
    c = g.call
    require(c("engine.state")["mission"].lower() == "mise11-vila", "wrong villa checkpoint")
    bodies = c("world.near", at="player", radius=300, type=9)["actors"]
    require(len(bodies) == 1 and bodies[0]["name"] == "@zidle", bodies)
    obj = bodies[0]
    addr = int(obj["actor"], 16)
    x, y, z = obj["pos"]
    inverse_mass, = struct.unpack("<f", memory(g, addr + 0x14c, 4))
    restitution, = struct.unpack("<f", memory(g, addr + 0xd6c, 4))
    drag, = struct.unpack("<f", memory(g, addr + 0x3c4, 4))
    gravity, = struct.unpack("<f", memory(g, "game+26b414", 4))
    require(inverse_mass > 0 and drag > 0 and gravity < 0, (inverse_mass, drag, gravity))

    with_source = [x, y+.36, z]
    clear = [x+3, y, z]
    # The blast source must be out of the body's path before the native
    # sweep, including the first 0.5 ms. Do both placements in one block.
    code = ["commandblock 1", "getactorframe 1,1", "getactorframe 0,0",
            "frm_setpos 0,0", "actor_setpos 0,0", "explosion 2,460",
            "frm_setpos 0,3", "actor_setpos 0,0", "frm_getpos 1,6", "commandblock 0"]
    count = min(72, 160000 // us)
    code += ["frm_getpos 1,%d" % (9 + i*3) for i in range(count)]
    code += ["end"]
    v0 = 460 * .1 * (1 - .36/2) * (1 + restitution) * inverse_mass

    def analytic(t):
        span = -math.expm1(-drag*t) / drag
        return y + v0*span + gravity*(t-span)/drag

    for _ in clocks(g, [30]):
        s.ep.wait_until(lambda: c(PACE), lambda t: t["owned"] and t["active"] == 1 and
                        t["duration_ns"] == us*1000, 40)
        g.tool("teleport", actor="player", to=[x-3.1, y, z], dir=[1, 0, 0])
        wait_elapsed(g, 60)
        source = g.spawn_human("Paulie", clear)
        before = state(g, addr)
        require(not before["awake"] and before["steps"] == 0, before)
        result = program(g, code, owner=source, act={"0": source, "1": obj["actor"]},
                         flt={str(i): f for i, f in enumerate(with_source + clear)})
        heights = result["flt"][7:9+3*count:3]
        require(result["ticks"] == count + 1 and len(heights) == count + 1, result["ticks"])
        # The actor moves from the inactive list after the firing block.
        require(heights[0] == heights[1] and all(a < b for a, b in zip(heights[1:], heights[2:])), heights)
        error = max(abs(h - analytic(i*us*1.e-6)) for i, h in enumerate(heights[1:]))
        require(error < .00002, (us, error, heights))
        pending = []
        for _ in range(165):
            sample = state(g, addr)
            pending.append(sample)
            require((sample["delay"] > 0) == (sample["steps"]*us < 80000), sample)
            if sample["delay"] == 0:
                break
        require(not pending[-1]["delay"], pending[-1])
        if us <= 500:
            require(pending[0]["delay"] and pending[0]["steps"] >= count - 1, pending[0])
        # Continue with the same virtual clock through the support decision.
        wait_elapsed(g, max(0, 440 - pending[-1]["steps"]*us/1000))
        end = state(g, addr)
        require(end["steps"]*us >= 80000 and math.isfinite(end["y"]), end)
        if not end["awake"]:
            require(end["vy"] == 0, end)
    return dict(us=us, moving=count-1, peak_mm=round(1000*error, 6), end=end,
                eligibility_samples=len(pending), observed_ms=pending[-1]["steps"]*us/1000)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--us", nargs="+", type=int, default=[16000, 4000, 500])
    args = parser.parse_args()
    s.configure("fast")
    for us in args.us:
        require(500 <= us <= 16000, us)
        os.environ["MML_HF1_STEP_US"] = str(us)
        row = s.ep.one(s.BUILD, lambda *a: run(*a, us), 4, dict(go="load", save=275))
        print(json.dumps(row), flush=True)


if __name__ == "__main__":
    main()
