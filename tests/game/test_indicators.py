"""Shared HUD checks in an active mission with the player in a car."""


def check(ok, detail):
    if not ok:
        raise AssertionError(str(detail))


def indicators(g):
    c = g.call
    before = c("hud.list")
    original = c("hud.game")
    check(original["shown"] and not before["compass_by"], (original, before))
    ids = []
    picture = dict(file="2sight.bmp", alpha="2sight+.bmp")
    try:
        # A retained help string uses a temporary text ID. The console copies
        # the bytes immediately. These two paths have different lifetimes.
        text = "MML HUD test."
        check(c("hud.help", text=text)["ms"] == len(text) * 40 + 2500, "help duration")
        check(c("hud.console", text="Indicators", color="#FFE090")["shown"], "console")
        c("draw.picture", **picture, x=550, y=60, ms=600)
        ids.append(c("hud.marker", on="car", pos=[0, 2.1, 0], label="Taxi", radar=True, compass=True)["id"])
        taxi = c("hud.list")
        check(taxi["hud_flags"] & 128 and taxi["compass_by"] == ids[0] and int(taxi["compass_target"], 16), taxi)
        point = g.player()["pos"].copy()
        point[2] += 12
        ids.append(c("hud.marker", at=point, label="Target", radar=True, compass=True)["id"])
        g.sleep(120)
        hud = c("hud.list")
        marks = [m for m in hud["markers"] if m["id"] in ids]
        check(len(marks) == 2 and all(m["radar"] for m in marks), marks)
        check(hud["compass_target"] != taxi["compass_target"] and hud["compass_by"] == ids[1], hud)
        pic = next(p for p in hud["pictures"] if p["file"] == picture["file"] and p["by"] == "bridge")
        size = [pic["w"], pic["h"]]
        check(size == [128, 128], pic)
        check(not c("hud.game", show=False)["shown"], "HUD still visible")
        g.sleep(120)
        draw = c("draw.state")
        check(not draw["last_fault"] and draw["drawn_last_pass"] > 0, draw)
        check(c("hud.game", show=True)["shown"], "HUD did not return")
        check(c("hud.remove", id=ids[-1])["removed"] == 1, ids)
        ids.pop()
        again = c("hud.list")
        check(again["compass_by"] == ids[0] and again["compass_target"] == taxi["compass_target"], again)
        c("hud.marker", id=ids[0], at=point, radar=False, label="Moved")
        g.sleep(80)
        moved = next(m for m in c("hud.list")["markers"] if m["id"] == ids[0])
        check(not moved["radar"] and moved["label"] == "Moved", moved)
    finally:
        c("hud.game", show=True)
        for marker in reversed(ids):
            c("hud.remove", id=marker)
    after = c("hud.list")
    check(after["compass_target"] == before["compass_target"] and not after["compass_by"] and
          (after["hud_flags"] ^ before["hud_flags"]) & 128 == 0, (before, after))
    return size


def test_native(g):
    """Display markers, change the target, restore the mission compass."""
    g.check("HUD controls, native help, picture, radar and compass restored", indicators(g) == [128, 128])
