// Hf1 draws its own relative mouse pointer. A windowed DirectInput device
// leaves the desktop pointer free to click through to other applications.
#pragma once
#include <windows.h>
#include <commctrl.h>

namespace hf1 {
// The primary swap chain and its LS3D window belong to the game thread.
// The desktop clip, in contrast, is shared by all applications.
class WindowCursor {
    HWND window = nullptr;
    RECT requested{}, owned{};
    bool clipped = false;
    bool inactive = false, sizing = false, menu = false;

    bool active() const {
        return window && !inactive && !sizing && !menu &&
               GetForegroundWindow() == window && GetFocus() == window &&
               IsWindowVisible(window) && IsWindowEnabled(window) && !IsIconic(window);
    }

    void release() {
        RECT current{};
        if (clipped && GetClipCursor(&current) && EqualRect(&current, &owned))
            ClipCursor(nullptr);
        clipped = false;
    }

    static LRESULT CALLBACK proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
        auto &self = *reinterpret_cast<WindowCursor *>(data);
        // Release before dispatch. The game may block inside the next
        // procedure or stop presenting altogether on a focus change.
        switch (msg) {
        case WM_NCDESTROY:
            self.detach();
            return DefSubclassProc(wnd, msg, wp, lp);
        case WM_KILLFOCUS: self.inactive = true; break;
        case WM_SETFOCUS: self.inactive = false; break;
        case WM_ACTIVATE: self.inactive = LOWORD(wp) == WA_INACTIVE; break;
        case WM_ACTIVATEAPP: self.inactive = !wp; break;
        case WM_ENTERSIZEMOVE: self.sizing = true; break;
        case WM_EXITSIZEMOVE: self.sizing = false; break;
        case WM_ENTERMENULOOP: self.menu = true; break;
        case WM_EXITMENULOOP: self.menu = false; break;
        case WM_WINDOWPOSCHANGED: case WM_SHOWWINDOW: case WM_ENABLE: case WM_SIZE: break;
        case WM_SETCURSOR:
            if (reinterpret_cast<HWND>(wp) == wnd && LOWORD(lp) == HTCLIENT && self.active()) {
                SetCursor(nullptr);
                return TRUE;
            }
            [[fallthrough]];
        default: return DefSubclassProc(wnd, msg, wp, lp);
        }
        if (!self.active()) self.release();
        LRESULT result = DefSubclassProc(wnd, msg, wp, lp);
        if (self.window == wnd) self.refresh(true);
        return result;
    }

public:
    bool attach(HWND wnd) {
        if (wnd && wnd == window) return true;
        detach();
        DWORD pid = 0;
        if (!wnd || GetWindowThreadProcessId(wnd, &pid) != GetCurrentThreadId() ||
            pid != GetCurrentProcessId() || GetAncestor(wnd, GA_ROOT) != wnd) return false;
        if (!SetWindowSubclass(wnd, proc, reinterpret_cast<UINT_PTR>(this),
                               reinterpret_cast<DWORD_PTR>(this))) return false;
        window = wnd;
        inactive = sizing = menu = false;
        refresh(true);
        return true;
    }

    void detach() {
        release();
        if (window) RemoveWindowSubclass(window, proc, reinterpret_cast<UINT_PTR>(this));
        window = nullptr;
    }

    void refresh(bool transition = false) {
        if (!active()) { release(); return; }
        RECT client{}, current{};
        POINT origin{};
        if (!GetClientRect(window, &client) || IsRectEmpty(&client) ||
            !ClientToScreen(window, &origin) || !GetClipCursor(&current)) {
            release();
            return;
        }
        OffsetRect(&client, origin.x, origin.y);
        if (!clipped || !EqualRect(&current, &owned) || !EqualRect(&client, &requested)) {
            // Exclude the title bar and frame too. The virtual menu pointer
            // can be over a button while Windows would start a window drag.
            if (!ClipCursor(&client)) return;
            requested = owned = client;
            GetClipCursor(&owned); // Windows may intersect the request with the desktop.
            clipped = true;
        }
        // GetCursor reports this input queue's selection. During activation
        // it can already be null while the desktop still shows an arrow.
        // Select the shape explicitly on return, even without WM_SETCURSOR.
        // Never adjust ShowCursor's counter or hide an overlay's cursor.
        CURSORINFO info{sizeof(CURSORINFO)};
        if (GetCursorInfo(&info) && (transition || (info.flags & CURSOR_SHOWING)) &&
            PtInRect(&client, info.ptScreenPos) && WindowFromPoint(info.ptScreenPos) == window)
            SetCursor(nullptr);
    }
};
} // namespace hf1
