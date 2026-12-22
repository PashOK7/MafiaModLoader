// Shared ownership of key and action captures. Each adapter samples the
// game's input before applying changes to the current native device read.
namespace {
bool g_actionsOk, g_keysOk;
// ---- what mods keep from the game (mml.h key_capture, action_capture): a key's bit cleared in LS3D's keyboard
// state after mods have read it, an action's slots written 0 after the update (and after the agents' holds) with
// what the player did kept for mods. Each is held by the mods that asked (counted), let go at their unload.
struct Capture { MmlMod *mod; bool key; int code; bool camera = false; };
std::vector<Capture> g_captures;
struct CameraAction { MmlMod *owner; int first, count; float held, pressed; ULONGLONG until; };
std::vector<CameraAction> g_cameraActions;

bool GeneralCapture(int first, int count) {
    return std::any_of(g_captures.begin(), g_captures.end(), [first, count](const Capture &c) {
        return !c.key && !c.camera && c.code >= first && c.code < first + count;
    });
}

void CaptureKeys(uint8_t *state) {
    bool grabbing = g_grab == kGrabWaiting;
    KeysRead(state);
    if (grabbing) memset(state, 0, 256);   // (the frame that took it too)
    if (g_grabSwallow) {
        if (state[g_grabSwallow] & 0x80 || g_keyNow[g_grabSwallow]) state[g_grabSwallow] &= 0x7F;
        if (!g_keyNow[g_grabSwallow]) g_grabSwallow = 0;
    }
    for (const Capture &c : g_captures)
        if (c.key) state[c.code & 0xFF] &= 0x7F;   // (the game reads it up; mods saw it in KeysRead)
}

template<typename Write> void CaptureActions(int n, Write write) {
    if ((!g_captures.empty() || !g_cameraActions.empty()) && n > 0) {
        for (const Capture &c : g_captures) {
            if (c.key || c.code < 0 || c.code >= n ||
                (c.camera && !CameraProviderActive(c.mod))) continue;
            write(c.code, 0.0f, 0.0f);
        }
        if (!g_cameraActions.empty() && MissionState() == MML_MISSION_RUNNING) {
            const auto now = GetTickCount64();
            for (const CameraAction &a : g_cameraActions) {
                if (now >= a.until || a.first + a.count > n || !CameraProviderActive(a.owner)) continue;
                if (GeneralCapture(a.first, a.count)) continue;
                for (int i = 0; i < a.count; ++i) {
                    const int slot = a.first + i;
                    write(slot, i == 0 ? a.held : 0.0f, i == 0 ? a.pressed : 0.0f);
                }
            }
        }
    }
    g_cameraActions.clear();
}
} // namespace

int CameraActionSend(MmlMod *mod, int slot, float held, float pressed) {
    if (GetCurrentThreadId() != MainThread() || !g_actionsOk || !CameraProviderActive(mod) ||
        MissionState() != MML_MISSION_RUNNING || slot < 0 || slot >= SlotCount() ||
        !(held >= -1.0f && held <= 1.0f) || !(pressed >= 0.0f && pressed <= 1.0f)) return 0;
    int first, count;
    SlotGroup(slot, &first, &count);
    if (GeneralCapture(first, count)) return 0;
    const CameraAction sample{mod, first, count, held, pressed, GetTickCount64() + 100};
    auto it = std::find_if(g_cameraActions.begin(), g_cameraActions.end(), [&](const CameraAction &a) {
        return a.owner == mod && a.first == first;
    });
    if (it == g_cameraActions.end()) g_cameraActions.push_back(sample);
    else *it = sample;
    return 1;
}

void CameraActionsClear(MmlMod *mod) {
    std::erase_if(g_cameraActions, [mod](const CameraAction &a) { return !mod || a.owner == mod; });
}

bool KeyCapture(MmlMod *mod, int key, bool on) {
    if (key <= 0 || key > 255 || VirtualKeys()) return false;
    auto it = std::find_if(g_captures.begin(), g_captures.end(), [&](const Capture &c) { return c.mod == mod && c.key && c.code == key; });
    if (on && it == g_captures.end()) g_captures.push_back({mod, true, key});
    if (!on && it != g_captures.end()) g_captures.erase(it);
    return true;
}
// The action a slot belongs to: every binding of it (its primary and secondary slots) kept or let go together. The
// game takes the two as one action: on foot either at 0.25 or more; driving (Accelerate, Brake, Clutch, the
// steering) the primary while it is not 0, ramped by the car, else the secondary once it has moved 0.5 from where it
// was, not ramped (a joystick's axis) (knowledge/notes/game.md, "The controls").
bool ActionCapture(MmlMod *mod, int slot, bool on, bool camera) {
    if (!ActionsKnown() || slot < 0 || slot >= SlotCount()) return false;
    int first = slot, count = 1;
    SlotGroup(slot, &first, &count);
    for (int k = first; k < first + count && k < SlotCount(); k++) {
        auto it = std::find_if(g_captures.begin(), g_captures.end(), [&](const Capture &c) {
            return c.mod == mod && !c.key && c.code == k && c.camera == camera;
        });
        if (on && it == g_captures.end()) g_captures.push_back({mod, false, k, camera});
        if (!on && it != g_captures.end()) g_captures.erase(it);
    }
    return true;
}
void CameraCapturesRemove(MmlMod *mod) {
    CameraActionsClear(mod);
    g_captures.erase(std::remove_if(g_captures.begin(), g_captures.end(), [&](const Capture &c) {
        return c.mod == mod && c.camera;
    }), g_captures.end());
}
void CapturesRemove(MmlMod *mod) {
    CameraActionsClear(mod);
    g_captures.erase(std::remove_if(g_captures.begin(), g_captures.end(), [&](const Capture &c) { return c.mod == mod; }), g_captures.end());
}
json CapturesJson() {
    json out = json::array();
    for (const Capture &c : g_captures) {
        json entry = {{"by", c.mod == kLoaderOwner ? "loader" : c.mod ? ModIdOf(c.mod) : "bridge"}, {c.key ? "key" : "slot", c.code}};
        if (c.camera) entry["camera_active"] = CameraProviderActive(c.mod);
        out.push_back(std::move(entry));
    }
    return out;
}

static bool CaptureRequest(const json &p, std::string *reply) {
    bool on = p.value("on", true);
    if (p.contains("key")) {
        int k = KeyCode(p["key"]);
        if (k <= 0 || !KeyCapture(nullptr, k, on)) { *reply = "input.capture: key: a key's name or code (with a build whose keyboard is known)"; return false; }
    } else if (p.contains("action")) {
        std::string name;
        int slot = ActionsKnown() ? SlotOf(p["action"], &name) : -1;
        if (slot < 0 || !ActionCapture(nullptr, slot, on)) { *reply = "input.capture: action: one of input.actions' (with a build whose actions are known)"; return false; }
    } else if (p.value("all", false) && !on) {
        CapturesRemove(nullptr);
    } else {
        *reply = "input.capture: key, action, or {\"all\": true, \"on\": false}";
        return false;
    }
    *reply = json{{"captures", CapturesJson()}}.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}
