#pragma once
#include "mml/engine_input.h"
#include <limits>

namespace controls {
inline int step;
inline float held[60], pressed[60];
inline int keys(unsigned char *dst) {
    // One ordinary edge, a release, one left Ctrl and one right Ctrl edge.
    if (step < 3 || step == 4 || step == 5 || step == 7) dst[0x42] = 128;
    if (step == 4 || step == 5) dst[0x1d] = 128;
    if (step == 7) dst[0x9d] = 128;
    if (step == 8) { dst[0x42] = 128; return 0; }
    dst[0x11] = 0x80;
    return 1;
}
inline int actions(float **h, float **p) {
    *h = held;
    *p = pressed;
    held[12] = pressed[12] = held[18] = pressed[18] = 0;
    held[0] = 0.25f;
    held[1] = 0.75f;
    held[2] = std::numeric_limits<float>::quiet_NaN();
    pressed[1] = step == 4 ? 1.0f : 0;
    return step == 8 ? 257 : 60;
}
inline int binding(int slot, unsigned short *device, unsigned short *code) {
    *device = slot == 1;
    *code = slot == 1 ? 0x11 : 0;
    return 1;
}
inline bool bind() {
    MmlEngineInput input{sizeof input - 1, keys, actions, binding, MML_ENGINE_INPUT_KEYS | MML_ENGINE_INPUT_ACTIONS, [] { return .5f; }};
    if (mml_engine_bind_input(&input)) return false;
    ++input.size;
    return mml_engine_bind_input(&input) != 0;
}
// Synchronous witness of the slots the game would see. The command
// arrives after a bridge request so we can test the first update only.
inline bool filter(char op) {
    unsigned char raw[256]{};
    keys(raw);
    bool active = op == 'A' || op == 'S' || op == 'K';
    if (!mml_engine_keys(raw) || !mml_engine_actions()) return false;
    if (raw[0x11] != (op == 'K' ? 0 : 128)) return false;
    if (op == 'H' || op == 'J') {
        return raw[0x3c] && held[12] == .875f && pressed[12] == (op == 'H' ? 1.f : 0.f);
    }
    if (op == 'T') return held[18] > .01396f && held[18] < .01397f && pressed[18] == 1;
    if (held[12] || pressed[12] || raw[0x3c] || held[18]) return false;
    if (op == 'S') return held[0] == -0.5f && pressed[0] == 1 && held[1] == 0 && pressed[1] == 0;
    return held[0] == (active ? 0 : .25f) && held[1] == (active ? 0 : .75f);
}
} // namespace controls
