"""Opt-in foreground check for the registered Hf1 lab. No keyboard or mouse input."""
import ctypes as c
from ctypes import wintypes as w
from pathlib import Path
import time

from mml_game import Game


user = c.WinDLL("user32", use_last_error=True)
user.GetForegroundWindow.restype = w.HWND
user.SetThreadDpiAwarenessContext(c.c_void_p(-4))
build = "mafia-re-x64"


class CursorInfo(c.Structure):
    _fields_ = [("size", w.DWORD), ("flags", w.DWORD), ("shape", w.HANDLE), ("point", w.POINT)]


def clip():
    rect = w.RECT()
    if not user.GetClipCursor(c.byref(rect)):
        raise c.WinError(c.get_last_error())
    return rect.left, rect.top, rect.right, rect.bottom


def game_window(pid, thread):
    windows = []

    @c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    def collect(handle, _):
        hwnd = w.HWND(handle)
        actual = w.DWORD()
        name = c.create_unicode_buffer(32)
        user.GetWindowThreadProcessId(hwnd, c.byref(actual))
        user.GetClassNameW(hwnd, name, len(name))
        if actual.value == pid and name.value == "LS3D" and user.IsWindowVisible(hwnd):
            windows.append(hwnd)
        return True

    user.EnumThreadWindows(thread, collect, 0)
    assert len(windows) == 1, windows
    return windows[0]


def check_window(hwnd, original):
    # Windows can leave the launch behind another application. Restore
    # only the LS3D window belonging to the process started by this test.
    if user.GetForegroundWindow() != hwnd.value:
        user.ShowWindowAsync(hwnd, 6)
        deadline = time.monotonic() + 4
        while not user.IsIconic(hwnd) and time.monotonic() < deadline:
            time.sleep(.02)
        user.ShowWindowAsync(hwnd, 9)
        deadline = time.monotonic() + 30
        while user.GetForegroundWindow() != hwnd.value or user.IsIconic(hwnd) or clip() == original:
            if time.monotonic() > deadline:
                raise RuntimeError(("Foreground capture failed", user.GetForegroundWindow() == hwnd.value, clip()))
            time.sleep(.05)
    rect, point = w.RECT(), w.POINT()
    if not user.GetClientRect(hwnd, c.byref(rect)) or not user.ClientToScreen(hwnd, c.byref(point)):
        raise c.WinError(c.get_last_error())
    client = point.x, point.y, point.x + rect.right, point.y + rect.bottom
    assert client != original, (client, original)

    def message(number, value=0):
        if not user.SendMessageTimeoutW(hwnd, number, value, 0, 2, 2000, None):
            raise c.WinError(c.get_last_error())

    def captured():
        info = CursorInfo(c.sizeof(CursorInfo))
        assert user.GetCursorInfo(c.byref(info))
        assert user.GetForegroundWindow() == hwnd.value, "Hf1 lost foreground during the test"
        assert clip() == client and not info.flags & 1, (clip(), client, info.flags, info.shape)

    message(0)  # WM_NULL waits for any pending startup restore to finish.
    captured()
    transitions = [(0x1C, 0x1C, 1), (6, 6, 1), (0x231, 0x232, 0), (0x211, 0x212, 0)]
    for stop, start, value in transitions * 5:
        try:
            message(stop)
            assert clip() == original, (stop, clip())
        finally:
            message(start, value)
        captured()
    # Leaving a system menu inside a move loop must not restore capture.
    try:
        message(0x231)
        message(0x211)
        message(0x212)
        assert clip() == original
    finally:
        message(0x232)
    captured()

    def wait_for(condition):
        deadline = time.monotonic() + 4
        while not condition():
            if time.monotonic() > deadline:
                raise RuntimeError(("Window transition failed", user.IsIconic(hwnd),
                                    user.GetForegroundWindow() == hwnd.value, clip()))
            time.sleep(.02)

    # Real focus loss and return as well as messages. No pointer warps.
    for _ in range(3):
        user.ShowWindowAsync(hwnd, 6)  # SW_MINIMIZE
        wait_for(lambda: user.IsIconic(hwnd) and clip() == original)
        user.ShowWindowAsync(hwnd, 9)  # SW_RESTORE
        wait_for(lambda: not user.IsIconic(hwnd) and user.GetForegroundWindow() == hwnd.value
                 and clip() == client)
        # ShowWindowAsync can still be inside the activation handler,
        # between ClipCursor and SetCursor. Synchronize with that thread.
        message(0)
        captured()
    print("client", client, "desktop", original, "activation, move, menu, nesting and 3 restores passed")


def run(game, background, save=None):
    status = game.tool("game_status")
    root = Path(status["game_dir"]).resolve(strict=True)
    lab = next(row for row in status["labs"] if row["game"] == build)
    if status["running"] or lab["running"] or Path(lab["dir"]).resolve() != root:
        raise RuntimeError("Expected the closed, registered Hf1 lab")
    before = clip()
    pid = game.tool("game_launch", profile=4, go="load" if save else "menu", save=save,
                    background=background, fullscreen=False)["started"]
    try:
        state = game.call("engine.state")
        assert state["adapter"] == "hf1" and state["mission"]
        assert (state["mission"] != "00menu") == bool(save), state["mission"]
        hwnd = game_window(pid, state["game_thread"])
        if background:
            assert user.GetForegroundWindow() != hwnd.value and clip() == before
        else:
            check_window(hwnd, before)
        deadline = time.monotonic() + 3
        while game.call("engine.state")["frames"] <= state["frames"]:
            if time.monotonic() > deadline:
                raise RuntimeError("Frames stopped")
    finally:
        status = game.tool("game_status")
        lab = next(row for row in status["labs"] if row["game"] == build)
        if lab["pid"] == pid and Path(lab["dir"]).resolve() == root:
            game.tool("game_close")
    assert clip() == before, clip()
    print(pid, state["mission"], "background" if background else "foreground", "shutdown passed")


if __name__ == "__main__":
    game = Game(build, 4)
    try:
        run(game, True)
        run(game, False)
        run(game, False, 375)
    finally:
        game.close()
