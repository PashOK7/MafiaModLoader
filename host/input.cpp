// Input from inside the game: actions (what the controls give the game) and keys (what the keyboard gives LS3D).
//
// Actions. The game reads its controls from one object (game_build.h `controls`): a list of binding slots, one per
// action and binding (the controls menu's rows: Forwards primary, Forwards secondary, ...), and two float arrays
// parallel to it, "held" and "pressed this frame", which controlsUpdate fills from the devices once a frame, before
// the mission's tick reads them. After that update the loader writes the values it was asked for: an action is
// pressed whatever its bindings, even one bound to nothing. When an action is let go, its slots are written 0 once
// (an unbound slot is never written by the game, so the value would stay).
//
// Keys, the fallback for whatever does not go through the actions (menus, cheats, text): LS3D reads the keyboard
// once a frame into a 256-byte DirectInput state (`keyboardUpdate`, `keyboardState`); after that read the loader sets
// 0x80 on the keys it was asked to hold, so every reader of the keyboard sees them pressed.
//
// The mouse, for the menus: LS3D reads it once a frame into a DirectInput state (`mouseUpdate`, `mouseState`:
// moves since the read before, the wheel, the buttons); the menus' input tick adds the moves to its cursor in pixels
// and gives the buttons to the control under it. After that read the loader writes what it was asked for: a move to
// a point (the difference to the menus' cursor, so the cursor lands there exactly, and the control under it gets
// the focus as under a real mouse), buttons held, wheel notches. A move is made only while a menu is open (outside
// one the mouse turns the player).
//
// The user's real keyboard and mouse are never touched: everything is injected in the game's own memory.
//
// A button's value is 1. A mouse axis' ("Aim X", "Aim Y": right and down are positive) is what the game makes of the
// mouse: its counts in that update / 400. On foot the player turns by sensitivity * 5 * value radians an update, so
// values are small (0.01: about 1.4 degrees at the lab's sensitivity); "turn" does that sum for an angle.
//
// Bridge methods (game thread): input.actions, input.act {action, ms|frames, value, after_ms|after_frames} or
// {turn: degrees, frames}, input.key {key, ms|frames, after_ms|after_frames}, input.seq {steps: [the same, each with
// "action", "key" or "turn"]} (all of them on one clock, or none when one is wrong), input.release {what:
// "all"|action|key}, input.state; input.mouse {mouse: [x, y] | button: "left"|"right"|"middle" | wheel: notches,
// ms|frames, after_ms|after_frames} (also steps of input.seq); input.text {text, every_ms} (typed as keys: the text
// fields of the menus take characters from LS3D's own translation of the keys it read); text.get {id}, text.find
// {text, from, to}.
#include "host.h"
#include "joyplug.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "json.hpp"
#include "mml/game/game_build.h"
#include "mml/game/game.h"
#include "mml/game/contact_stream.h"

using json = nlohmann::json;

namespace host {
#include "input_bindings.inc"
#include "input_capture.inc"
namespace {

#include "input_holds.inc"

constexpr int kReplaySlots = 256, kReplayTicks = 4096;
struct ReplaySegment {
    int ticks, ms;
    std::array<float, kReplaySlots> held{}, pressed{};
};
struct Replay {
    std::vector<ReplaySegment> segments;
    size_t segment = 0;
    int tick = 0, completed = 0, total = 0, slots = 0;
    bool running = false, offered = false, applied = false;
    uintptr_t held = 0, pressed = 0;
    std::array<float, kReplaySlots> savedHeld{}, savedPressed{};
    const char *error = nullptr;
    HANDLE contactMapping = nullptr;
    game::ContactStream *contactStream = nullptr;
    int steerLeft = -1, steerRight = -1, accelerate = -1, steeringUsed = 0, steeringMissed = 0;
};
Replay g_replay;

void CloseReplayContact() {
    if (!g_replay.contactStream) return;
    UnmapViewOfFile(g_replay.contactStream);
    CloseHandle(g_replay.contactMapping);
    g_replay.contactStream = nullptr;
    g_replay.contactMapping = nullptr;
}

using UpdateFn = void(__fastcall *)(uintptr_t controls, void *edx, int flag);   // thiscall, ret 4
UpdateFn g_update;
using KeyboardFn = int(__stdcall *)(void *igraph);
KeyboardFn g_keyboard, g_mouse;

uint32_t Rd(uintptr_t a) {
    uint32_t v = 0;
    MemRead(a, &v, 4);
    return v;
}

bool ReplayMenuOpen() {
    return game::g_exe && game::Exe().menuTop && Rd(game::Exe().menuTop) != 0;
}

int SlotCount() {
    uintptr_t c = game::Exe().controls;
    uint32_t b = Rd(c + game::Exe().controlsBind), e = Rd(c + game::Exe().controlsBind + 4);
    return b && e > b ? static_cast<int>((e - b) / 12) : 0;
}

void WriteSlot(int slot, float held, float pressed) {
    uintptr_t c = game::Exe().controls;
    if (slot < 0 || slot >= SlotCount()) return;
    MemWrite(Rd(c + game::Exe().controlsHeld) + 4 * slot, &held, 4);
    MemWrite(Rd(c + game::Exe().controlsPressed) + 4 * slot, &pressed, 4);
}

std::vector<float> g_realHeld, g_realPressed;   // the captured slots' values before they were written 0
std::vector<uint8_t> g_sampledCaptures;

void KeepActionSample(int slot, uintptr_t held, uintptr_t pressed) {
    if (g_sampledCaptures[slot]) return;
    g_sampledCaptures[slot] = 1;
    g_realHeld[slot] = g_realPressed[slot] = 0;
    MemRead(held + 4 * slot, &g_realHeld[slot], 4);
    MemRead(pressed + 4 * slot, &g_realPressed[slot], 4);
}

void __fastcall UpdateHook(uintptr_t controls, void *edx, int flag) {
    JoyBeforeControls();   // (a joystick plugged in: the game's opened again before it is read)
    g_update(controls, edx, flag);
    ApplyActionHolds(WriteSlot);
    int n = SlotCount();
    g_sampledCaptures.clear();
    if ((!g_captures.empty() || !g_cameraActions.empty()) && n > 0) {
        g_sampledCaptures.resize(n, 0);
        g_realHeld.resize(n);
        g_realPressed.resize(n);
        uint32_t held = Rd(controls + game::Exe().controlsHeld), pressed = Rd(controls + game::Exe().controlsPressed);
        CaptureActions(n, [&](int slot, float value, float edge) {
            KeepActionSample(slot, held, pressed);
            WriteSlot(slot, value, edge);
        });
    } else g_cameraActions.clear();
}

int __stdcall KeyboardHook(void *igraph) {
    int r = g_keyboard(igraph);
    uint8_t *state = reinterpret_cast<uint8_t *>(ModuleBase("LS3DF.dll") + game::Ls3d().keyboardState);
    ApplyKeyHolds(state);
    CaptureKeys(state);
    return r;
}

// ---- the mouse
// The cursor: 1.2's two ints (menuCursor), 1.0's two floats (m10Cursor); both pixels, moved by the mouse's moves.
bool MenusMouseKnown() {
    return game::g_exe && (game::Exe().menuCursor || game::Exe().m10Cursor) && game::Exe().menuScale && game::Exe().menuTop;
}
struct Cursor { bool menu; int px, py; float sx, sy; };
Cursor MenuCursor() {
    Cursor c{false, 0, 0, 1, 1};
    if (!MenusMouseKnown()) return c;
    c.menu = Rd(game::Exe().menuTop) != 0;
    if (game::Exe().menuCursor) {
        MemRead(game::Exe().menuCursor, &c.px, 4);
        MemRead(game::Exe().menuCursor + 4, &c.py, 4);
    } else {
        float x = 0, y = 0;
        MemRead(game::Exe().m10Cursor, &x, 4);
        MemRead(game::Exe().m10Cursor + 4, &y, 4);
        c.px = static_cast<int>(lroundf(x));
        c.py = static_cast<int>(lroundf(y));
    }
    MemRead(game::Exe().menuScale, &c.sx, 4);
    MemRead(game::Exe().menuScale + 4, &c.sy, 4);
    if (!(c.sx > 0.01f)) c.sx = 1;
    if (!(c.sy > 0.01f)) c.sy = 1;
    return c;
}

#include "input_mouse.inc"

int __stdcall MouseHook(void *igraph) {
    int r = g_mouse(igraph);
    uint8_t *state = reinterpret_cast<uint8_t *>(ModuleBase("LS3DF.dll") + game::Ls3d().mouseState);
    ApplyMouseHolds(reinterpret_cast<int32_t *>(state), state + 12);
    return r;
}

// With no game (the offline tests' stand-in): no keyboard is read, the keys are what `input.key` holds.
bool VirtualKeys() { return !game::g_ls3d || !game::Ls3d().keyboardUpdate; }
bool ActionsKnown() { return game::g_exe && game::Exe().controls; }

const char *TextOrNull(unsigned id) {
    using GetFn = const char *(__fastcall *)(uintptr_t db, void *edx, unsigned id);
    const game::ExeBuild &e = game::Exe();
    __try { return reinterpret_cast<GetFn>(e.textGetOrNull)(e.textDb, nullptr, id); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// The game's strings are in its language's code page (GameCodePage, not the system's: 1251 here); the bridge speaks
// UTF-8.
std::string Utf8(const char *ansi) {
    wchar_t w[512];
    int n = MultiByteToWideChar(GameCodePage(), 0, ansi, -1, w, 512);
    if (n <= 0) return "";
    char out[1536];
    int m = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, sizeof out, nullptr, nullptr);
    return m > 0 ? std::string(out) : std::string();
}

// A string the game keeps somewhere (read without faulting, at most 511 bytes).
std::string GameString(const char *p) {
    char buf[512] = {};
    if (p) MemRead(reinterpret_cast<uintptr_t>(p), buf, sizeof buf - 1);
    return Utf8(buf);
}

std::string Text(unsigned id) { return GameString(TextOrNull(id)); }

const char *KeyNameOf(int slot) {
    using NameFn = const char *(__fastcall *)(uintptr_t controls, void *edx, uintptr_t binding);
    const game::ExeBuild &e = game::Exe();
    uintptr_t b = Rd(e.controls + e.controlsBind) + 12 * slot;
    __try { return reinterpret_cast<NameFn>(e.controlsKeyName)(e.controls, nullptr, b); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool ReplayActions(const json &actions, std::array<float, kReplaySlots> &values, int slots) {
    if (!actions.is_object() || actions.size() > static_cast<size_t>(slots)) return false;
    std::array<bool, kReplaySlots> defined{};
    for (auto it = actions.begin(); it != actions.end(); ++it) {
        std::string name;
        int slot = SlotOf(it.key(), &name);
        if (slot < 0 || slot >= slots || defined[slot] || !it.value().is_number()) return false;
        double value = it.value().get<double>();
        if (!(value >= 0 && value <= 1)) return false;
        values[slot] = static_cast<float>(value);
        defined[slot] = true;
    }
    return true;
}

bool ReplayRequest(const json &p, std::string *reply) {
    if (p.contains("cancel")) {
        if (p.size() != 1 || p["cancel"] != true) {
            *reply = "input.replay: use {cancel: true}";
            return false;
        }
        InputReplayCancel("cancelled");
    } else if (p.contains("segments")) {
        if (g_replay.running || g_replay.applied || GameTimeScale(nullptr, nullptr) != 0) {
            *reply = "input.replay: pause with state.time scale 0 before starting";
            return false;
        }
        if (!g_actionsOk || !g_holds.empty()) {
            *reply = "input.replay: the native action hook and released input holds are required";
            return false;
        }
        Replay next;
        next.slots = SlotCount();
        const auto &segments = p["segments"];
        const bool contact = p.contains("contact_steering");
        const bool pedal = p.contains("contact_accelerator");
        if (p.size() != 1 + contact + pedal || (contact && p["contact_steering"] != true) ||
            (pedal && (!contact || p["contact_accelerator"] != true)) ||
            next.slots <= 0 || next.slots > kReplaySlots ||
            !segments.is_array() || segments.empty() || segments.size() > 256) {
            *reply = "input.replay: expected 1..256 segments and a known action layout";
            return false;
        }
        for (const auto &row : segments) {
            if (!row.is_object() || !row.contains("ticks") || !row["ticks"].is_number_integer() ||
                !row.contains("ms") || !row["ms"].is_number_integer() ||
                row["ticks"] < 1 || row["ticks"] > kReplayTicks - next.total ||
                row["ms"] < 1 || row["ms"] > 50 ||
                row.size() != 2 + row.contains("held") + row.contains("pressed")) {
                *reply = "input.replay: each segment needs ticks and ms (1..50), with up to 4096 total ticks";
                return false;
            }
            ReplaySegment segment{row["ticks"].get<int>(), row["ms"].get<int>()};
            if ((row.contains("held") && !ReplayActions(row["held"], segment.held, next.slots)) ||
                (row.contains("pressed") && !ReplayActions(row["pressed"], segment.pressed, next.slots))) {
                *reply = "input.replay: held and pressed map distinct action names to values in [0, 1]";
                return false;
            }
            next.total += segment.ticks;
            next.segments.push_back(std::move(segment));
        }
        if (contact) {
            std::string action;
            next.steerLeft = SlotOf("Steer Left", &action);
            next.steerRight = SlotOf("Steer Right", &action);
            if (pedal) {
                next.accelerate = SlotOf("Accelerate", &action);
                if (next.accelerate < 0 || next.accelerate + 1 >= next.slots) {
                    *reply = "input.replay: contact_accelerator requires the native accelerator action";
                    return false;
                }
            }
            char name[64];
            snprintf(name, sizeof name, "Local\\MmlContact-%lu", GetCurrentProcessId());
            next.contactMapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
            if (next.contactMapping)
                next.contactStream = static_cast<game::ContactStream *>(MapViewOfFile(
                    next.contactMapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(game::ContactStream)));
            if (!next.contactStream || next.contactStream->version != game::kContactStreamVersion ||
                !next.contactStream->active || next.steerLeft < 0 || next.steerRight < 0 ||
                next.steerLeft + 1 >= next.slots || next.steerRight + 1 >= next.slots) {
                if (next.contactStream) UnmapViewOfFile(next.contactStream);
                if (next.contactMapping) CloseHandle(next.contactMapping);
                *reply = "input.replay: contact_steering requires the player's active contact stream";
                return false;
            }
        }
        next.running = true;
        g_replay = std::move(next);
    } else if (!p.empty()) {
        *reply = "input.replay: request status, segments, or cancel";
        return false;
    }
    const char *state = g_replay.running ? "running" : g_replay.error ? "aborted" :
                        g_replay.total ? "completed" : "idle";
    *reply = json{{"state", state}, {"ticks", g_replay.completed}, {"total", g_replay.total},
                  {"paused", g_replay.running && ReplayMenuOpen()},
                  {"steering_used", g_replay.steeringUsed}, {"steering_missed", g_replay.steeringMissed},
                  {"error", g_replay.error ? json(g_replay.error) : json()}}.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}

json Actions() {
    int n = SlotCount();
    uintptr_t c = game::Exe().controls;
    uint32_t bind = Rd(c + game::Exe().controlsBind), held = Rd(c + game::Exe().controlsHeld), pressed = Rd(c + game::Exe().controlsPressed);
    std::vector<SlotInfo> names = SlotNames(n);
    json out = json::array();
    static const char *kDevice[] = {"none", "key", "mouse", "joystick"};
    for (int s = 0; s < n; s++) {
        uint16_t dev = 0, code = 0;
        MemRead(bind + 12 * s + 4, &dev, 2);
        MemRead(bind + 12 * s + 6, &code, 2);
        float h = 0, p = 0;
        MemRead(held + 4 * s, &h, 4);
        MemRead(pressed + 4 * s, &p, 4);
        std::string bound = dev == 1 ? DikName(code) : dev ? GameString(KeyNameOf(s)) : "";
        out.push_back({{"slot", s}, {"action", names[s].action}, {"binding", names[s].index ? "secondary" : "primary"},
                       {"device", dev < 4 ? kDevice[dev] : "?"}, {"code", code}, {"bound_to", bound},
                       {"held", h}, {"pressed", p}});
    }
    return out;
}

} // namespace

void InputInit() {
    if (!game::g_exe || !game::g_ls3d) return;
    const game::ExeBuild &e = game::Exe();
    std::string err;
    if (e.controlsUpdate) {
        g_actionsOk = HookAdd(nullptr, e.controlsUpdate, reinterpret_cast<void *>(&UpdateHook), reinterpret_cast<void **>(&g_update), &err);
        if (!g_actionsOk) HWARN("input: cannot hook the controls' update: %s", err.c_str());
    }
    if (game::Ls3d().keyboardUpdate) {
        uintptr_t at = ModuleBase("LS3DF.dll") + game::Ls3d().keyboardUpdate;
        g_keysOk = HookAdd(nullptr, at, reinterpret_cast<void *>(&KeyboardHook), reinterpret_cast<void **>(&g_keyboard), &err);
        if (!g_keysOk) HWARN("input: cannot hook the keyboard's read: %s", err.c_str());
    }
    if (game::Ls3d().mouseUpdate && game::Ls3d().mouseState) {
        uintptr_t at = ModuleBase("LS3DF.dll") + game::Ls3d().mouseUpdate;
        g_mouseOk = HookAdd(nullptr, at, reinterpret_cast<void *>(&MouseHook), reinterpret_cast<void **>(&g_mouse), &err);
        if (!g_mouseOk) HWARN("input: cannot hook the mouse's read: %s", err.c_str());
    }
}

// ---- keys and actions for mods (mml.h)
void InputReplayCancel(const char *reason) {
    if (!g_replay.running) return;
    g_replay.running = g_replay.offered = false;
    g_replay.error = reason;
    CloseReplayContact();
}

int InputReplayFrameStep(int step) {
    if (!g_replay.running) return step;
    if (ReplayMenuOpen()) {
        // Esc can open a menu after a step was offered and before the
        // mission tick. Offer the same step again when the menu closes.
        g_replay.offered = false;
        return 0;
    }
    if (g_replay.offered) {
        InputReplayCancel("frame did not reach the mission tick");
        return 0;
    }
    g_replay.offered = true;
    return g_replay.segments[g_replay.segment].ms;
}

bool InputReplayBegin(int step) {
    if (!g_replay.running) return true;
    if (ReplayMenuOpen()) {
        g_replay.offered = false;
        return false;
    }
    const ReplaySegment &segment = g_replay.segments[g_replay.segment];
    if (!g_replay.offered || g_replay.applied || step != segment.ms || SlotCount() != g_replay.slots) {
        InputReplayCancel("unexpected mission tick or action layout");
        return false;
    }
    uintptr_t controls = game::Exe().controls;
    g_replay.held = Rd(controls + game::Exe().controlsHeld);
    g_replay.pressed = Rd(controls + game::Exe().controlsPressed);
    size_t bytes = g_replay.slots * sizeof(float);
    if (!MemRead(g_replay.held, g_replay.savedHeld.data(), bytes) ||
        !MemRead(g_replay.pressed, g_replay.savedPressed.data(), bytes)) {
        InputReplayCancel("could not read native action slots");
        return false;
    }
    const std::array<float, kReplaySlots> released{};
    const auto &pressed = g_replay.tick == 0 ? segment.pressed : released;
    const auto *held = &segment.held;
    std::array<float, kReplaySlots> adjusted;
    if (auto *contact = g_replay.contactStream) {
        contact->pending_applied = 0;
        long revision = InterlockedCompareExchange(&contact->input_sequence, 0, 0);
        int32_t wanted = contact->for_state;
        float steering = contact->steering;
        float accelerator = contact->accelerator;
        const uintptr_t mission = Rd(game::Exe().missionPtr);
        const uintptr_t player = Rd(Rd(mission + game::kMissionGame) + game::kGamePlayer);
        if (contact->active && revision > 0 && !(revision & 1) &&
            revision == InterlockedCompareExchange(&contact->input_sequence, 0, 0) &&
            wanted == contact->state_sequence && steering >= -1 && steering <= 1 &&
            (g_replay.accelerate < 0 || (accelerator >= 0 && accelerator <= 1)) &&
            contact->state.car == Rd(player + game::kHumanVehicle)) {
            adjusted = segment.held;
            adjusted[g_replay.steerLeft] = std::max(0.0f, -steering);
            adjusted[g_replay.steerRight] = std::max(0.0f, steering);
            adjusted[g_replay.steerLeft + 1] = adjusted[g_replay.steerRight + 1] = 0.0f;
            if (g_replay.accelerate >= 0) {
                adjusted[g_replay.accelerate] = accelerator;
                adjusted[g_replay.accelerate + 1] = 0.0f;
            }
            held = &adjusted;
            contact->pending_applied = 1;
            ++g_replay.steeringUsed;
        } else {
            ++g_replay.steeringMissed;
        }
        contact->pending_steering = (*held)[g_replay.steerRight] - (*held)[g_replay.steerLeft];
        if (g_replay.accelerate >= 0) contact->pending_accelerator = (*held)[g_replay.accelerate];
    }
    g_replay.applied = true;
    if (!MemWrite(g_replay.held, held->data(), bytes) ||
        !MemWrite(g_replay.pressed, pressed.data(), bytes)) {
        InputReplayCancel("could not write native action slots");
        InputReplayEnd();
        return false;
    }
    return true;
}

void InputReplayEnd() {
    if (!g_replay.applied) return;
    g_replay.applied = g_replay.offered = false;
    uintptr_t controls = game::Exe().controls;
    size_t bytes = g_replay.slots * sizeof(float);
    bool restoredHeld = Rd(controls + game::Exe().controlsHeld) == g_replay.held &&
                        MemWrite(g_replay.held, g_replay.savedHeld.data(), bytes);
    bool restoredPressed = Rd(controls + game::Exe().controlsPressed) == g_replay.pressed &&
                           MemWrite(g_replay.pressed, g_replay.savedPressed.data(), bytes);
    if (!restoredHeld || !restoredPressed) InputReplayCancel("native action layout changed during tick");
    if (!g_replay.running) return;
    ++g_replay.completed;
    if (++g_replay.tick == g_replay.segments[g_replay.segment].ticks) {
        g_replay.tick = 0;
        if (++g_replay.segment == g_replay.segments.size()) {
            g_replay.running = false;
            CloseReplayContact();
        }
    }
}

void InputFrame() {
    if (VirtualKeys()) {
        uint8_t state[256] = {};
        ApplyKeyHolds(state);
        KeysRead(state);
    }
    FireHotkeys();
}

bool InputClick(float x, float y, std::string *err) { return QueueClick(x, y, err); }

#include "input_tap.inc"

// One slot's value as the game got it (a captured slot: what the player gave, before the game was handed 0).
static float SlotValue(int slot, bool pressed) {
    if (slot < static_cast<int>(g_sampledCaptures.size()) && g_sampledCaptures[slot])
        return pressed ? g_realPressed[slot] : g_realHeld[slot];
    float v = 0.0f;
    MemRead(Rd(game::Exe().controls + (pressed ? game::Exe().controlsPressed : game::Exe().controlsHeld)) + 4 * slot, &v, 4);
    return v;
}

float AimAxisScale() {
    float sensitivity = 0;
    if (!game::g_exe || !game::Exe().mouseSensitivity ||
        !MemRead(game::Exe().mouseSensitivity, &sensitivity, sizeof sensitivity) ||
        !std::isfinite(sensitivity) || sensitivity < 0.001f) return 0;
    return 5.0f * sensitivity;
}

bool InputMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (JoyMethod(method, paramsJson, reply, ok)) return true;
    if (method.compare(0, 6, "input.") && method.compare(0, 5, "text.")) return false;
    *ok = false;
    json p;
    try { p = json::parse(paramsJson.empty() || paramsJson == "null" ? "{}" : paramsJson); } catch (...) {}
    if (!p.is_object()) p = json::object();
    // (keys need no game: with none, the keyboard is what input.key holds, and mods see it the same way)
    // (the actions need the controls' object; keys, the mouse and the sequences are checked step by step: a build
    // whose actions are not known may still know its keyboard)
    if ((method == "input.actions" || method == "input.act") && !ActionsKnown()) { *reply = "input: the game's actions are not known for this build"; return true; }
    if (method.compare(0, 5, "text.") == 0 && !(game::g_exe && game::Exe().textGetOrNull && game::Exe().textDb)) {
        *reply = "text: the text database is not known for this build";
        return true;
    }
    if (method == "text.get") {
        if (!p.contains("id")) { *reply = "id: a text id"; return true; }
        unsigned id = p["id"].get<unsigned>();
        *reply = json{{"id", id}, {"text", TextOrNull(id) ? json(Text(id)) : json()}}.dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (method == "text.find") {
        std::string want = p.value("text", "");
        unsigned from = p.value("from", 0u), to = p.value("to", 20000u);
        if (want.empty() || to < from || to - from > 200000) { *reply = "text: what to find; from, to: an id range (<= 200000)"; return true; }
        json hits = json::array();
        for (unsigned id = from; id <= to && hits.size() < 50; id++) {
            if (!TextOrNull(id)) continue;
            std::string t = Text(id);
            std::string a = t, b = want;
            for (char &ch : a) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            for (char &ch : b) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            if (a.find(b) != std::string::npos) hits.push_back({{"id", id}, {"text", t}});
        }
        *reply = hits.dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (method == "input.actions") {
        *reply = Actions().dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (method == "input.state") {
        json down = json::array(), hotkeys = json::array();
        for (int i = 0; i < 256; i++) if (g_keyNow[i]) down.push_back(DikName(i));
        for (const Hotkey &h : g_hotkeys) hotkeys.push_back({{"mod", ModIdOf(h.mod)}, {"combo", h.combo}});
        json out = {{"actions_hooked", g_actionsOk}, {"keys_hooked", g_keysOk}, {"mouse_hooked", g_mouseOk}, {"holds", State()},
                    {"keys_down", down}, {"hotkeys", hotkeys}, {"captures", CapturesJson()}};
        Cursor c = MenuCursor();
        if (MenusMouseKnown())
            out["cursor"] = {{"menu_open", c.menu}, {"x", std::round(c.px / c.sx * 10) / 10}, {"y", std::round(c.py / c.sy * 10) / 10}};
        *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (HoldMethod(method, p, reply, ok)) {
        return true;
    } else if (method == "input.replay") {
        *ok = ReplayRequest(p, reply);
        return true;
    } else if (method == "input.capture") {   // keys and actions kept from the game for the bridge (agents' tests)
        *ok = CaptureRequest(p, reply);
        return true;
    } else {
        *reply = "unknown method '" + method + "' (input.actions, input.act, input.key, input.mouse, input.text, input.seq, input.release, input.capture, input.state, text.get, text.find)";
        return true;
    }
    *ok = true;
    return true;
}

} // namespace host
