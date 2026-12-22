"""One and two native Action entries, cancellation, frame lifetime and removal."""


def test_native_actions(g):
    g.check("player on foot", g.on_foot(), g.player())
    x, y, z = g.pos("player")
    g.call("world.teleport", actor="player", to=[x - 1.5, y, z - 7], dir=[0, 0, -1])
    g.sleep(350)
    def action():
        g.tool("input", steps=[dict(action="Action", ms=120), dict(wait_ms=200)])
    def items():
        return {r["id"]: r for r in g.call("interact.list")["items"]}
    def lines():
        return [r.get("text", "") for m in g.call("menu.state")["menus"] for r in m["controls"]
                if r.get("text") and not r.get("hidden", False)]
    def used(seq):
        return [e["data"]["id"] for e in g.call("events.since", seq=seq, types="USED")["events"]]
    near = g.call("use.add", on="player", pos=[0, 0, 0], label="Inspect map")["id"]
    far = g.call("use.add", on="player", pos=[0, 0, -1], radius=3, label="Read note")["id"]
    try:
        g.check("two text IDs", items()[near]["text_id"] != items()[far]["text_id"], items())
        seq = g.latest()
        action()
        choices = lines()
        g.check("native proximity order and text", "Inspect map" in " ".join(choices)
                and "Read note" in " ".join(choices), choices)
        g.tool("input", steps=[dict(key="Esc"), dict(wait_ms=300)])
        g.check("cancelling is silent", not used(seq), used(seq))
        action()
        choices = lines()
        g.tool("input", steps=[dict(key="2"), dict(wait_ms=300)])
        g.check("second choice exactly once", used(seq) == [far], (choices, used(seq), items()))
        g.call("interact.remove", id=far)
        seq = g.latest()
        action()
        g.check("single choice fires once", used(seq) == [near], (used(seq), items()))
        man = g.spawn_human("Paulie", [x - 1.5, y, z - 12])
        kid = g.call("use.add", on=man, label="Talk")["id"]
        g.call("world.remove", actor=man)
        g.made.remove(man)
        g.check("point follows its model lifetime", kid not in items() and near in items(), items())
    finally:
        for i in (near, far):
            if i in items():
                g.call("interact.remove", id=i)
