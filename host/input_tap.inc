// Internal keyboard pulse, consumed by the ordinary hold queue.
void InputTapKey(int key, int frames) {
    Hold h;
    h.key = true;
    h.slot = key & 0xFF;
    h.frames = frames;
    h.asked = GetTickCount();
    h.name = DikName(h.slot);
    g_holds.push_back(h);
}
