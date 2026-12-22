// Internal game input only. Read and write callbacks are supplied by each
// engine. Timing, validation, key edges and sequence semantics are shared.
struct Hold {
    bool key = false;          // a key (DIK code in `slot`) or an action slot
    int mouse = 0;             // or the mouse: kMove (to mx, my), kButton (`slot` 0 left, 1 right, 2 middle), kWheel (value)
    float mx = 0, my = 0;      // the menus' 800x600 units
    int slot = 0;
    float value = 1.0f;
    float turn = 0;            // degrees, when it was asked for as a turn (the value an update is worked out of it)
    int afterFrames = 0;      // the delay before it starts: updates, or milliseconds from `asked`
    DWORD afterMs = 0;
    int frames = 0;            // how long: updates left, or milliseconds from `began` (when ms is not 0)
    DWORD ms = 0;
    DWORD asked = 0, began = 0;   // GetTickCount
    bool started = false;
    bool edgeSent = false;     // "pressed this frame" given once
    std::string name;
};
enum { kMove = 1, kButton = 2, kWheel = 3 };
std::vector<Hold> g_holds;
std::vector<int> g_clearSlots;   // action slots to write 0 once (let go)
bool g_mouseOk;
bool MenusMouseKnown();

// One update of a hold: false while it still waits for its start.
bool Begun(Hold &h) {
    if (h.started) return true;
    if (h.afterMs ? GetTickCount() - h.asked < h.afterMs : h.afterFrames-- > 0) return false;
    h.started = true;
    h.began = GetTickCount();
    return true;
}

bool Expired(const Hold &h) { return h.ms ? GetTickCount() - h.began >= h.ms : h.frames <= 0; }

template<typename Write> void ApplyActionHolds(Write write) {
    for (int s : g_clearSlots) write(s, 0.0f, 0.0f);
    g_clearSlots.clear();
    for (size_t i = 0; i < g_holds.size();) {
        Hold &h = g_holds[i];
        if (h.key || h.mouse || !Begun(h)) { i++; continue; }
        if (Expired(h)) {
            g_clearSlots.push_back(h.slot);
            g_holds.erase(g_holds.begin() + i);
            continue;
        }
        write(h.slot, h.value, h.edgeSent ? 0.0f : 1.0f);
        h.edgeSent = true;
        h.frames--;
        i++;
    }
}

// The keys held for agents, set in a keyboard state.
void ApplyKeyHolds(uint8_t *state) {
    for (size_t i = 0; i < g_holds.size();) {
        Hold &h = g_holds[i];
        if (!h.key || !Begun(h)) { i++; continue; }
        if (Expired(h)) { g_holds.erase(g_holds.begin() + i); continue; }
        state[h.slot & 0xFF] |= 0x80;
        h.frames--;
        i++;
    }
}

// A character as a key of the US layout and whether Shift is held for it (0: not on the keyboard).
int CharKey(char ch, bool *shift) {
    static const char *kPlain = "1234567890-=qwertyuiop[]asdfghjkl;'`\\zxcvbnm,./ ";
    static const char *kShifted = "!@#$%^&*()_+QWERTYUIOP{}ASDFGHJKL:\"~|ZXCVBNM<>? ";
    static const uint8_t kDik[] = {0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16,
                                   0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29,
                                   0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x39};
    for (size_t i = 0; kPlain[i]; i++) {
        if (kPlain[i] == ch) { *shift = false; return kDik[i]; }
        if (kShifted[i] == ch && ch != ' ') { *shift = true; return kDik[i]; }
    }
    return 0;
}

// A hold from a request ({action|key, ms|frames, value, after_ms|after_frames}); false and why when it is wrong.
bool MakeHold(const json &p, DWORD now, Hold *h, std::string *err) {
    try {
        if (p.contains("mouse") || p.contains("button") || p.contains("wheel")) {
            if (!g_mouseOk) { *err = "the mouse's read is not hooked (not known for this build)"; return false; }
            if (p.contains("mouse")) {
                const json &m = p["mouse"];
                if (!MenusMouseKnown()) { *err = "mouse: the menus' cursor is not known for this build"; return false; }
                if (m.is_array() && m.size() == 2 && m[0].is_number() && m[1].is_number()) { h->mx = m[0].get<float>(); h->my = m[1].get<float>(); }
                else if (m.is_object() && m.contains("x") && m.contains("y")) { h->mx = m["x"].get<float>(); h->my = m["y"].get<float>(); }
                else { *err = "mouse: [x, y] in the menus' 800x600 units"; return false; }
                if (!(h->mx >= -100 && h->mx <= 900 && h->my >= -100 && h->my <= 700)) { *err = "mouse: x 0..800, y 0..600"; return false; }
                h->mouse = kMove;
                h->name = "mouse";
                if (!p.contains("ms") && !p.contains("frames")) h->ms = 2000;   // how long it may wait for a menu
            } else if (p.contains("button")) {
                const json &b = p["button"];
                std::string n = b.is_string() ? Plain(b.get<std::string>()) : "";
                h->slot = b.is_number_integer() ? b.get<int>() : n == "left" ? 0 : n == "right" ? 1 : n == "middle" ? 2 : -1;
                if (h->slot < 0 || h->slot > 3) { *err = "button: \"left\", \"right\", \"middle\" (or 0..3)"; return false; }
                h->mouse = kButton;
                h->name = std::string("mouse button ") + (h->slot == 0 ? "left" : h->slot == 1 ? "right" : h->slot == 2 ? "middle" : "4");
            } else {
                h->value = p["wheel"].get<float>();
                if (!(h->value >= -100 && h->value <= 100)) { *err = "wheel: notches, -100..100 (up / away is positive)"; return false; }
                h->mouse = kWheel;
                h->name = "mouse wheel";
            }
        } else if (p.contains("key")) {
            if (!g_keysOk && !VirtualKeys()) { *err = "the keyboard's read is not hooked"; return false; }
            h->key = true;
            if ((h->slot = KeyCode(p["key"])) <= 0) { *err = "key: a name (W, Space, Esc, F1, Up...) or a DIK code"; return false; }
            h->name = p["key"].is_string() ? p["key"].get<std::string>() : DikName(h->slot);
        } else if (p.contains("turn")) {
            // The player on foot, turned by an angle: the "Aim X" axis given, over some updates, the sum the player's
            // code makes that angle of (game_build.h mouseSensitivity). At most 5 degrees an update.
            const float scale = AimAxisScale();
            if (!g_actionsOk || !scale) {
                *err = "turn: the mouse sensitivity is not known (or the controls' update is not hooked)";
                return false;
            }
            float deg = p["turn"].get<float>();
            if (!(deg >= -3600 && deg <= 3600)) { *err = "turn: degrees, -3600..3600 (to the right when positive)"; return false; }
            int frames = p.value("frames", 10), least = static_cast<int>(fabsf(deg) / 5.0f) + 1;
            if (frames < least) frames = least;
            if (frames > 100000) { *err = "frames: 1..100000"; return false; }
            h->slot = SlotOf("Aim X", &h->name);
            if (h->slot < 0) { *err = "Aim X is unavailable"; return false; }
            h->value = deg * 3.14159265f / 180.0f / scale / static_cast<float>(frames);
            h->frames = frames;
            h->turn = deg;
        } else if (p.contains("action")) {
            if (!g_actionsOk) { *err = ActionsKnown() ? "the controls' update is not hooked" : "the game's actions are not known for this build"; return false; }
            if ((h->slot = SlotOf(p["action"], &h->name)) < 0) {
                *err = "action: a name (input.actions lists them: \"Forwards\", \"Fire\", \"Accelerate\"...) or a slot number";
                return false;
            }
            h->value = p.value("value", 1.0f);
            if (!std::isfinite(h->value)) { *err = "action value must be finite"; return false; }
        } else {
            *err = "action, key, turn, mouse, button or wheel: what to do";
            return false;
        }
        if (p.contains("turn") || h->mouse == kWheel || (h->mouse == kMove && h->ms)) {
            // its updates are counted above (a move and the wheel are made once)
        } else if (p.contains("ms")) {
            int ms = p["ms"].get<int>();
            if (ms <= 0 || ms > 600000) { *err = "ms: 1..600000"; return false; }
            h->ms = static_cast<DWORD>(ms);
        } else {
            h->frames = p.value("frames", 1);
            if (h->frames <= 0 || h->frames > 100000) { *err = "frames: 1..100000"; return false; }
        }
        int afterMs = p.value("after_ms", 0), afterFrames = p.value("after_frames", 0);
        if (afterMs < 0 || afterMs > 600000 || afterFrames < 0 || afterFrames > 100000) {
            *err = "after_ms: 0..600000, after_frames: 0..100000";
            return false;
        }
        h->afterMs = static_cast<DWORD>(afterMs);
        h->afterFrames = afterFrames;
        h->asked = now;
    } catch (const json::exception &e) {
        *err = e.what();
        return false;
    }
    return true;
}

json Described(const Hold &h) {
    if (h.mouse == kMove) return json{{"mouse", {h.mx, h.my}}};
    if (h.mouse == kWheel) return json{{"wheel", h.value}};
    if (h.mouse == kButton) return json{{"button", h.name.substr(13)}};
    json j = {{h.key ? "key" : "action", h.name}, {h.key ? "dik" : "slot", h.slot}};
    if (!h.key) j["value"] = h.value;
    if (h.turn != 0) { j["turn"] = h.turn; j["frames"] = h.frames; }
    return j;
}

json State() {
    json out = json::array();
    for (const Hold &h : g_holds)
        out.push_back({{"what", h.name}, {"key", h.key}, {"slot", h.slot}, {"value", h.value}, {"started", h.started},
                       {"frames_left", h.ms ? json() : json(h.frames)},
                       {"ms_left", !h.ms ? json() : json(static_cast<int>(h.started ? h.ms - (GetTickCount() - h.began) : h.ms))}});
    return out;
}

bool HoldMethod(const std::string &method, json p, std::string *reply, bool *ok) {
    std::string err;
    *ok = false;
    if (method == "input.act" || method == "input.key" || method == "input.mouse") {
        bool act = method == "input.act", mouse = method == "input.mouse";
        if (mouse ? !p.contains("mouse") && !p.contains("button") && !p.contains("wheel")
                  : act ? !p.contains("action") && !p.contains("turn") : !p.contains("key")) {
            *reply = mouse ? "mouse: [x, y] (the menus' cursor moved there), button: \"left\" (held), or wheel: notches"
                     : act ? "action: what to hold (or turn: degrees)" : "key: what to hold";
            return true;
        }
        if (act || mouse) p.erase("key");
        if (!act) { p.erase("action"); p.erase("turn"); }
        if (!mouse) { p.erase("mouse"); p.erase("button"); p.erase("wheel"); }
        Hold h;
        if (!MakeHold(p, GetTickCount(), &h, &err)) { *reply = err; return true; }
        g_holds.push_back(h);
        *reply = Described(h).dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (method == "input.text") {
        // each character a key press (held `ms`, one every `every_ms`), Shift around it where the US layout wants it
        std::string text = p.value("text", "");
        int every = p.value("every_ms", 120), ms = p.value("ms", 60);
        if (text.empty() || text.size() > 200 || every < 40 || every > 5000 || ms < 20 || ms >= every) {
            *reply = "text: up to 200 characters; every_ms 40..5000 (default 120), ms (each key held, default 60) below it";
            return true;
        }
        if (!g_keysOk && !VirtualKeys()) { *reply = "the keyboard's read is not hooked"; return true; }
        std::vector<Hold> holds;
        DWORD now = GetTickCount();
        for (size_t i = 0; i < text.size(); i++) {
            bool shift = false;
            int dik = CharKey(text[i], &shift);
            if (!dik) { *reply = std::string("text: '") + text[i] + "' is not a key of the US layout (letters, digits, space, punctuation)"; return true; }
            DWORD at = static_cast<DWORD>(i * every);
            Hold k;
            k.key = true; k.slot = dik; k.ms = static_cast<DWORD>(ms); k.afterMs = at + (shift ? 20 : 0); k.asked = now; k.name = DikName(dik);
            if (shift) {
                Hold s = k;
                s.slot = 0x2A; s.afterMs = at; s.ms = static_cast<DWORD>(ms + 40); s.name = DikName(0x2A);
                holds.push_back(s);
            }
            holds.push_back(k);
        }
        g_holds.insert(g_holds.end(), holds.begin(), holds.end());
        *reply = json{{"keys", holds.size()}, {"ms", text.size() * every}}.dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (method == "input.seq") {
        if (!p.contains("steps") || !p["steps"].is_array() || p["steps"].empty() || p["steps"].size() > 256) {
            *reply = "steps: 1..256 of {action|key|turn, ms|frames, value, after_ms|after_frames}";
            return true;
        }
        std::vector<Hold> holds;
        json out = json::array();
        DWORD now = GetTickCount();
        for (const json &step : p["steps"]) {
            Hold h;
            if (!step.is_object() || !MakeHold(step, now, &h, &err)) {
                *reply = "step " + std::to_string(holds.size()) + ": " + (step.is_object() ? err : std::string("not an object"));
                return true;
            }
            holds.push_back(h);
            out.push_back(Described(h));
        }
        g_holds.insert(g_holds.end(), holds.begin(), holds.end());
        *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    } else if (method == "input.release") {
        std::string what = p.value("what", "all");
        size_t before = g_holds.size();
        for (size_t i = 0; i < g_holds.size();) {
            if (what == "all" || Plain(g_holds[i].name) == Plain(what)) {
                if (!g_holds[i].key && !g_holds[i].mouse && g_holds[i].started) g_clearSlots.push_back(g_holds[i].slot);
                g_holds.erase(g_holds.begin() + i);
            } else i++;
        }
        *reply = json{{"released", before - g_holds.size()}}.dump(-1, ' ', false, json::error_handler_t::replace);
    } else return false;
    *ok = true;
    return true;
}
