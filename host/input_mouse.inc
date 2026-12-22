// Shared by the retail device hook and the native input adapters.
void ApplyMouseHolds(int32_t *axes, uint8_t *buttons) {
    for (size_t i = 0; i < g_holds.size();) {
        Hold &h = g_holds[i];
        if (!h.mouse || !Begun(h)) { i++; continue; }
        if (h.mouse == kMove) {
            Cursor c = MenuCursor();
            if (!c.menu) {   // waits for a menu (its time: how long it may wait)
                if (Expired(h)) {
                    HWARN("input: no menu open: the cursor was not moved to (%g, %g)", h.mx, h.my);
                    g_holds.erase(g_holds.begin() + i);
                    continue;
                }
                h.frames--;
                i++;
                continue;
            }
            axes[0] = static_cast<int32_t>(lroundf(h.mx * c.sx)) - c.px;
            axes[1] = static_cast<int32_t>(lroundf(h.my * c.sy)) - c.py;
            g_holds.erase(g_holds.begin() + i);
            continue;
        }
        if (h.mouse == kWheel) {
            axes[2] += static_cast<int32_t>(lroundf(h.value * 120.0f));
            g_holds.erase(g_holds.begin() + i);
            continue;
        }
        if (Expired(h)) { g_holds.erase(g_holds.begin() + i); continue; }
        buttons[h.slot & 3] |= 0x80;
        h.frames--;
        i++;
    }
}

// A click for the menus: the cursor moved to (x, y) (800x600 units), the left button held 100 ms after 80 ms.
bool QueueClick(float x, float y, std::string *err) {
    if (!g_mouseOk || !MenusMouseKnown()) { *err = "the menus' mouse is not known for this build"; return false; }
    Hold move, button;
    DWORD now = GetTickCount();
    move.mouse = kMove;
    move.mx = x;
    move.my = y;
    move.ms = 2000;
    move.asked = now;
    move.name = "mouse";
    button.mouse = kButton;
    button.slot = 0;
    button.ms = 100;
    button.afterMs = 80;
    button.asked = now;
    button.name = "mouse button left";
    g_holds.push_back(move);
    g_holds.push_back(button);
    return true;
}
