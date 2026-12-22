// An LS3D-shaped surface. Exercise the real drawing queue and the native vtable ABI.
#pragma once
#include "mml/engine_draw.h"
#include <cmath>
#include <cstring>

namespace hud {
using Slot = void (*)();
struct Surface { Slot *vtable; int states[4]; };
Slot graphMethods[23]{}, driverMethods[7]{};
Surface graph{graphMethods, {3, 5}}, driver{driverMethods, {0, 0, 0, 9}};
unsigned observed;
bool valid = true;
bool nearValue(float a, float b) { return std::abs(a - b) < 0.001f; }
int __stdcall set(void *ptr, int key, int value) {
    static_cast<Surface *>(ptr)->states[key] = value;
    return 0;
}
int __stdcall get(void *ptr, int key) { return static_cast<Surface *>(ptr)->states[key]; }
bool inDraw() { return graph.states[0] == 1 && graph.states[1] == 0 && !driver.states[3]; }
int __stdcall texture(void *ptr, void *map) {
    valid &= ptr == &graph && map == nullptr && inDraw();
    observed |= 1;
    return 0;
}
int __stdcall primitives(void *ptr, int type, int count, const void *vertices, int format) {
    float xy[2]{};
    std::memcpy(xy, vertices, sizeof xy);
    valid &= ptr == &graph && inDraw() && format == 1;
    if (type == 5 && nearValue(xy[0], 254.4f) && nearValue(xy[1], 14.4f)) return 0; // hello_rust
    if (type == 5 && count == 2 && nearValue(xy[0], 1327.2f) && nearValue(xy[1], 118.8f)) {
        observed |= 64; // tally
        return 0;
    }
    valid &= nearValue(xy[0], 420) && nearValue(xy[1], 90);
    if (type == 1 && count == 1) observed |= 2;
    else if (type == 2 && count == 4) observed |= 4;
    else if (type == 5 && count == 2) observed |= 8;
    else valid = false;
    return 0;
}
int surface(void **ig, void **drv, float *width, float *sx, float *sy, float *left) {
    *ig = &graph;
    *drv = &driver;
    *width = 1920;
    *sx = *sy = 1.8f;
    *left = 240;
    return 1;
}
unsigned language() { return 0x5552; } // RU
float width(const char *text, float size, unsigned) { return float(std::strlen(text)) * size * 0.5f; }
void text(const char *s, float x, float y, float height, unsigned, unsigned, unsigned) {
    valid &= inDraw();
    if (!std::strcmp(s, "\xcc\xe8\xf0")) { // Mir in CP1251
        valid &= nearValue(x, 420) && nearValue(y, 90) && nearValue(height, 36);
        observed |= 16;
    }
    if (!std::strcmp(s, "probe")) observed |= 32;
}
bool bind() {
    graphMethods[3] = reinterpret_cast<Slot>(texture);
    graphMethods[17] = driverMethods[5] = reinterpret_cast<Slot>(set);
    graphMethods[18] = driverMethods[6] = reinterpret_cast<Slot>(get);
    graphMethods[22] = reinterpret_cast<Slot>(primitives);
    MmlEngineDraw api{0, surface, language, width, text};
    if (mml_engine_bind_draw(nullptr) || mml_engine_bind_draw(&api)) return false;
    api.size = sizeof api;
    return mml_engine_bind_draw(&api) && !mml_engine_bind_draw(&api);
}
bool pass() {
    return mml_engine_draw() && valid && get(&graph, 0) == 3 && get(&graph, 1) == 5 && get(&driver, 3) == 9;
}
} // namespace hud
