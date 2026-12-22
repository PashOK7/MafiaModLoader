"""Time live Hf1 glass, debris and physical objects through native scripts."""
import argparse
import json
import math
import os
import struct
import time

from hf1_motion import CITY, PACE, clocks, require, s
from hf1_subframe import memory, pointer


def program(g, lines, **args):
    handle = g.tool("call", method="script.run", params=dict(code="\n".join(lines), timeout_ms=85000, **args))["id"]
    done = s.ep.wait_until(lambda: g.call("script.state", id=handle), lambda p: p["state"] != "running", 95)
    require(done["state"] == "done", done)
    return done


def snapshot(g, timer, ptr):
    # The same element must remain live at the same velocity during
    # a position read. Only sample an uninterrupted free flight.
    for _ in range(50):
        lo = timer()
        # The clock reply can precede this step's native object update.
        # Sample between updates and bracket the read with velocity checks.
        time.sleep(.011)
        row = memory(g, ptr, 20)
        frame, x, y, z = struct.unpack("<Q3f", row)
        pose = struct.unpack("<3f", memory(g, frame + 0x90, 12))
        check = memory(g, ptr, 20)
        hi = timer()
        if row == check:
            return dict(frame=frame, speed=[x, y, z], pose=pose, lo=lo, hi=hi)
    raise AssertionError("no coherent fragment sample")


def debris(g, timer, game):
    car = g.tool("spawn", car="Bolt-Thrower", at="car", ahead=24)["actor"]
    start = timer()
    s.ep.wait_until(timer, lambda value: value >= start + 84, 90)
    require(pointer(g, game + 0x348) == pointer(g, game + 0x350), "debris present before explosion")
    program(g, ["car_explosion 0", "end"], act={"0": car})
    header = struct.unpack("<6Q3f", memory(g, game + 0x348, 60))
    ptr, end = header[:2]
    require(end - ptr == 30 * 32 and header[-3:] == (0., -10., 0.), header)
    return arc(g, timer, ptr, 10., 420)


def glass(g, timer, game):
    require(g.call("engine.state")["mission"].lower() == "mise08-hotel", "wrong hotel checkpoint")
    # A high pane over an open drop. Select a falling piece before it bounces.
    loc = [-553.305, 15.67, -451.098]
    shapes = g.call("world.shapes", at=loc, radius=1.2, what="static")["shapes"]
    require(any(a["surface"] == 24 for a in shapes), "no glass in blast radius")
    actor = g.spawn_human("Paulie", loc)
    g.tool("teleport", actor=actor, to=loc)
    require(pointer(g, game + 0x310) == pointer(g, game + 0x318), "glass already broken")
    program(g, ["explosion 4,0.01", "end"], owner=actor)
    start, end = struct.unpack("<2Q", memory(g, game + 0x310, 16))
    require(0 < end - start <= 100*40 and (end-start) % 40 == 0, (start, end))
    gravity = struct.unpack("<3f", memory(g, game + 0x338, 12))
    require(gravity == (0., -8., 0.), gravity)
    ptr, count = struct.unpack("<QI", memory(g, start + 24, 12))
    require(0 < count < 32768 and memory(g, ptr + 52, 2) == bytes([1, 1]), count)
    result = arc(g, timer, ptr, 8., 240)
    require(memory(g, ptr + 52, 2) == bytes([1, 1]), "left free flight")
    return dict(panes=(end-start)//40, fragments=count, **result)


def arc(g, timer, ptr, gravity, ms):
    a = snapshot(g, timer, ptr)
    s.ep.wait_until(timer, lambda value: value >= a["hi"] + ms, 90)
    b = snapshot(g, timer, ptr)
    require(a["frame"] == b["frame"] and a["speed"][::2] == b["speed"][::2], (a, b))
    seconds = (a["speed"][1] - b["speed"][1])/gravity
    lo = b["lo"] - a["hi"]
    hi = b["hi"] - a["lo"]
    require(lo - .01 <= seconds*1000 <= hi + .01, (a, b, seconds, lo, hi))
    expected = [x + seconds * (v+w)/2 for x, v, w in zip(a["pose"], a["speed"], b["speed"])]
    drift = math.dist(b["pose"], expected)
    require(drift < .00025, (a, b, drift))
    return dict(sample_ms=[lo, hi], elapsed_ms=round(seconds*1000, 4), drift_mm=round(drift*1000, 4))


def physical(g, us):
    count = 72
    code = ["commandblock 1", 'model_create 0, "2bbat1.i3d"', "frm_setpos 0, 0", "create_physicalobject 0, 0, 1, 2",
            "frm_getpos 0, 3", "getticktime 250", "commandblock 0"]
    code += ["frm_getpos 0, %d" % (6 + i*3) for i in range(count)]
    code += ["commandblock 1", "getticktime 251", "destroy_physicalobject 0", "model_destroy 0", "commandblock 0", "end"]
    done = program(g, code, flt={"0": -1973., "1": 12., "2": 23.})
    v = done["flt"]
    y = v[4:6+count*3:3]
    require(done["ticks"] == count + 2 and len(v) == 252, (done["ticks"], len(v)))
    require(all(abs(x - us/1000) < .00001 for x in v[250:252]), v[250:252])
    require(math.isclose(y[0], 12.) and len(y) == count + 1 and
            all(a > b for a, b in zip(y, y[1:])), y)
    # The script-created body starts at -1 m/s with gravity -10 m/s^2.
    dt = us * 1.e-6
    drift = max(abs(pos - (12 - i*dt - 5*(i*dt)**2)) for i, pos in enumerate(y))
    require(drift < .00006, (us, drift, y))
    return dict(steps=count, displacement=round(y[0] - y[-1], 6), max_error_mm=round(drift*1000, 4))


def run(g, root, profile, us, hotel):
    def status():
        return g.call(PACE)

    def timer():
        state = status()
        return state["elapsed_ms"] + state["carry_ms"]

    # Pace the external reads, keeping the in-game diagnostic interval unchanged.
    for _ in clocks(g, [30]):
        s.ep.wait_until(status, lambda a: a["owned"] and a["active"] == 1 and
                        a["steps"] > 30 and a["duration_ns"] == us*1000, 50)
        game = pointer(g, pointer(g, "game+26bf00") + 0x30)
        if hotel:
            row = dict(glass=glass(g, timer, game))
        else:
            row = dict(body=physical(g, us), pieces=debris(g, timer, game))
    return dict(us=us, **row)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--us", nargs="+", type=int, default=[16000, 4000, 500])
    parser.add_argument("--case", nargs="+", choices=["city", "hotel"], default=["city", "hotel"])
    args = parser.parse_args()
    s.configure("fast")
    for us in args.us:
        require(100 <= us <= 16000, us)
        os.environ["MML_HF1_STEP_US"] = str(us)
        for case in args.case:
            options = CITY if case == "city" else dict(go="load", save=155)
            info = s.ep.one(s.BUILD, lambda *a: run(*a, us, case == "hotel"), 4, options)
            print(json.dumps(info), flush=True)


if __name__ == "__main__":
    main()
