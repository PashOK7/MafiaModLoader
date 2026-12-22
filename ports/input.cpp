// Read the game's own device and control state. No process-wide keyboard hooks.
#include "host.h"
#include "mml/engine_input.h"
#include "mml/engine_menus.h"
#include "json.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace host {
extern MmlEngineMenus engineMenus;
using json = nlohmann::json;
#include "input_bindings.inc"
#include "input_capture.inc"

namespace {
#include "input_holds.inc"
bool MenusMouseKnown() { return engineMenus.cursor != nullptr; }
struct Cursor { bool menu; int px, py; float sx, sy; };
Cursor MenuCursor() {
    Cursor c{false, 0, 0, 1, 1};
    if (engineMenus.cursor)
        c.menu = engineMenus.cursor(&c.px, &c.py, &c.sx, &c.sy) != 0;
    if (!std::isfinite(c.sx) || !std::isfinite(c.sy) || c.sx <= .01f || c.sy <= .01f)
        return {false, 0, 0, 1, 1};
    return c;
}
#include "input_mouse.inc"
MmlEngineInput source{};
constexpr int maxSlots = 256;
int count;
float values[2][maxSlots];
bool keyboard;
bool sampled, sawKeys, sawActions;

bool ActionsKnown() { return source.actions != nullptr; }
bool VirtualKeys() { return false; }
int SlotCount() { return count; }
} // namespace

static float SlotValue(int slot, bool pressed) {
    return slot >= 0 && slot < count ? values[pressed][slot] : 0.0f;
}

float AimAxisScale() {
    if (MainThread() != GetCurrentThreadId() || !source.sensitivity_x) return 0;
    float s = source.sensitivity_x();
    return std::isfinite(s) && s >= .001f ? s * 5.f : 0;
}
bool EngineInputReady() { return ActionsKnown(); }
bool EngineInputBind(const MmlEngineInput *input) {
    if (!input || (input->size != offsetof(MmlEngineInput, filters) &&
        input->size != offsetof(MmlEngineInput, sensitivity_x) && input->size < sizeof source) ||
        !input->keys || !input->actions || !input->binding || source.size) return false;
    memcpy(&source, input, std::min<size_t>(input->size, sizeof source));
    g_keysOk = (source.filters & MML_ENGINE_INPUT_KEYS) != 0;
    g_actionsOk = (source.filters & MML_ENGINE_INPUT_ACTIONS) != 0;
    g_mouseOk = (source.filters & MML_ENGINE_INPUT_MOUSE) != 0;
    return true;
}

#include "input_tap.inc"
bool InputClick(float x, float y, std::string *err) { return QueueClick(x, y, err); }
bool EngineInputMouse(void *raw) {
    if (!g_mouseOk || !raw) return false;
    int32_t axes[3];
    memcpy(axes, raw, sizeof axes);
    ApplyMouseHolds(axes, static_cast<uint8_t *>(raw) + sizeof axes);
    memcpy(raw, axes, sizeof axes);
    return true;
}

void EngineInputInstall(MmlHost &api) {
    if (source.sensitivity_x) api.aim_axis_scale = AimAxisScale;
    if (g_keysOk) api.key_capture = [](MmlMod *m, int key, int on) -> int {
        return MainThread() == GetCurrentThreadId() && ModAlive(m) && KeyCapture(m, key, on != 0);
    };
    if (!g_actionsOk) return;
    api.action_capture = [](MmlMod *m, int slot, int on) -> int {
        return MainThread() == GetCurrentThreadId() && ModAlive(m) && ActionCapture(m, slot, on != 0);
    };
    if (!api.camera_provider) return;
    api.camera_action_capture = [](MmlMod *m, int slot, int on) -> int {
        return MainThread() == GetCurrentThreadId() && ModAlive(m) && CameraActionCapture(m, slot, on != 0);
    };
    api.camera_action_send = [](MmlMod *m, int slot, float held, float pressed) -> int {
        return MainThread() == GetCurrentThreadId() && ModAlive(m) && CameraActionSend(m, slot, held, pressed);
    };
}

bool EngineInputKeys(unsigned char *raw) {
    if (!raw || !g_keysOk) return false;
    keyboard = sawKeys = true;
    ApplyKeyHolds(raw);
    CaptureKeys(raw);
    return true;
}
bool EngineInputActions(bool filter) {
    if (!EngineInputReady() || (filter && !g_actionsOk)) return false;
    float *held = nullptr, *pressed = nullptr;
    int n = source.actions(&held, &pressed);
    count = held && pressed && n > 0 && n <= maxSlots ? n : 0;
    if (filter && count) ApplyActionHolds([&](int slot, float value, float edge) {
        if (slot < 0 || slot >= count) return;
        held[slot] = value;
        pressed[slot] = edge;
    });
    for (int i = 0; i < count; ++i) {
        values[0][i] = std::isfinite(held[i]) ? held[i] : 0.0f;
        values[1][i] = std::isfinite(pressed[i]) ? pressed[i] : 0.0f;
    }
    if (filter) {
        sawActions = true;
        CaptureActions(count, [&](int slot, float value, float edge) {
            held[slot] = value;
            pressed[slot] = edge;
        });
    }
    return count > 0;
}

void EngineInputSample() {
    if (!EngineInputReady() || sampled) return;
    sampled = true;
    if (!sawKeys) {
        unsigned char keys[256]{};
        keyboard = source.keys(keys) != 0;
        if (!keyboard) memset(keys, 0, sizeof keys);
        KeysRead(keys);
    }
    if (!sawActions) EngineInputActions(false);
}

void InputFrame() {
    EngineInputSample();
    sampled = sawKeys = sawActions = false;
    FireHotkeys();
}

bool InputMethod(const std::string &method, const std::string &params, std::string *reply, bool *ok) {
    if (method.compare(0, 6, "input.")) return false;
    *ok = EngineInputReady();
    if (!*ok) { *reply = "no input bindings in this engine"; return true; }
    if (method != "input.actions" && method != "input.state" && method != "input.capture") {
        try {
            auto p = json::parse(params.empty() || params == "null" ? "{}" : params);
            return HoldMethod(method, std::move(p), reply, ok);
        } catch (const std::exception &) {
            *ok = false;
            *reply = "invalid input arguments";
            return true;
        }
    }
    if (method == "input.capture") {
        *ok = false;
        try {
            auto p = json::parse(params);
            if (!p.is_object()) { *reply = "expected an object"; return true; }
            if ((p.contains("action") && !g_actionsOk) || (p.contains("key") && !g_keysOk)) {
                *reply = "input capture callback unavailable";
                return true;
            }
            *ok = CaptureRequest(p, reply);
        } catch (const std::exception &) { *reply = "invalid input capture"; }
        return true;
    }
    if (method == "input.state") {
        json down = json::array(), hotkeys = json::array();
        for (int i = 1; i < 256; ++i) if (KeyDown(i)) down.push_back(DikName(i));
        for (const Hotkey &h : g_hotkeys) hotkeys.push_back({{"mod", ModIdOf(h.mod)}, {"combo", h.combo}});
        json out = {{"keys_down", down}, {"hotkeys", hotkeys}, {"keyboard", keyboard},
                    {"slots", count}, {"holds", State()}, {"read_only", !g_actionsOk && !g_keysOk && !g_mouseOk},
                    {"actions_hooked", g_actionsOk}, {"keys_hooked", g_keysOk}, {"mouse_hooked", g_mouseOk},
                    {"captures", CapturesJson()}};
        if (MenusMouseKnown()) {
            Cursor c = MenuCursor();
            out["cursor"] = {{"menu_open", c.menu}, {"x", std::round(c.px / c.sx * 10) / 10},
                             {"y", std::round(c.py / c.sy * 10) / 10}};
        }
        *reply = out.dump();
        return true;
    }
    const auto names = SlotNames(count);
    json out = json::array();
    static const char *devices[] = {"none", "key", "mouse", "joystick"};
    for (int s = 0; s < count; ++s) {
        unsigned short device = 0, code = 0;
        bool bound = source.binding(s, &device, &code) != 0;
        out.push_back({{"slot", s}, {"action", names[s].action}, {"binding", names[s].index ? "secondary" : "primary"},
                       {"device", bound && device < 4 ? devices[device] : "?"}, {"code", code},
                       {"bound_to", bound && device == 1 ? DikName(code) : ""},
                       {"held", values[0][s]}, {"pressed", values[1][s]}});
    }
    *reply = out.dump();
    return true;
}
} // namespace host
