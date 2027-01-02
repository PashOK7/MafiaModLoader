// The load progress UI pumps the same LS3D window as the main loop.
// Dispatching WM_CLOSE inside Open tears down the device before the
// partially loaded scene's destructor. Return it to the normal message
// queue only after the outermost engine operation has unwound.
#pragma once
#include <windows.h>
#include <commctrl.h>

namespace hf1 {
class WindowClose {
    using Busy = bool (*)() noexcept;
    HWND window = nullptr;
    Busy busy = nullptr;
    bool pending = false;
    WPARAM wparam = 0;
    LPARAM lparam = 0;

    static LRESULT CALLBACK proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
        auto &self = *reinterpret_cast<WindowClose *>(data);
        if (msg == WM_NCDESTROY) {
            self.detach();
        } else if (msg == WM_CLOSE) {
            if (self.busy()) {
                if (!self.pending) {
                    self.wparam = wp;
                    self.lparam = lp;
                    self.pending = true;
                }
                return 0;
            }
            self.pending = false;
        }
        return DefSubclassProc(wnd, msg, wp, lp);
    }

public:
    bool attach(HWND wnd, Busy predicate) noexcept {
        if (!predicate || !wnd) return false;
        if (wnd == window) return true;
        DWORD pid = 0;
        if (GetWindowThreadProcessId(wnd, &pid) != GetCurrentThreadId() ||
            pid != GetCurrentProcessId() || GetAncestor(wnd, GA_ROOT) != wnd) return false;
        if (!SetWindowSubclass(wnd, proc, reinterpret_cast<UINT_PTR>(this),
                               reinterpret_cast<DWORD_PTR>(this))) return false;
        detach();
        window = wnd;
        busy = predicate;
        return true;
    }

    void detach() noexcept {
        if (window) RemoveWindowSubclass(window, proc, reinterpret_cast<UINT_PTR>(this));
        window = nullptr;
        pending = false;
        busy = nullptr;
    }

    bool waiting() const noexcept { return pending; }

    bool resume() noexcept {
        if (!pending || busy()) return false;
        // Never re-enter game shutdown on the stack of a load or render.
        // On a full queue keep the request for the next safe boundary.
        if (!PostMessageW(window, WM_CLOSE, wparam, lparam)) return false;
        pending = false;
        return true;
    }
};
} // namespace hf1
