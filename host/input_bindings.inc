// Shared definitions for the retail and engine input providers. Include once
// inside host. The provider owns the actual device read and per-slot samples.
namespace {
int SlotCount();
bool ActionsKnown();

// ---- the keyboard as mods see it (mml.h key_down, key_pressed, hotkey): the state of the last read, the injected
// keys in it, and its edges against the read before (kept here: one read, one "pressed").
uint8_t g_keyNow[256], g_keyEdge[256];
struct Hotkey {
    MmlMod *mod;
    int key;                    // the DirectInput code of the key that fires it
    bool ctrl, shift, alt;      // exactly these modifiers held (either side)
    MmlHotkeyFn fn;
    void *user;
    std::string combo;
    bool pending;               // went down at the last read: called at the next loader frame
};
std::vector<Hotkey> g_hotkeys;
enum { kDikLCtrl = 0x1D, kDikRCtrl = 0x9D, kDikLShift = 0x2A, kDikRShift = 0x36, kDikLAlt = 0x38, kDikRAlt = 0xB8 };

// A key taken for a setting (panel.cpp's "key" rows): the next key that goes down, with the modifiers held, as a
// combo ("Ctrl+F7"); Esc ends it with nothing. Meanwhile the game gets no key at all (a menu would take Enter or the
// arrows), and the key taken is kept from it until it is let go (the game would see it go down at the next read).
std::string DikName(int dik);
bool VirtualKeys();
enum GrabState { kGrabNone, kGrabWaiting, kGrabDone, kGrabCancelled };
GrabState g_grab = kGrabNone;
std::string g_grabbed;
int g_grabSwallow;   // the key taken, kept from the game while it is held
bool IsModifier(int dik) { return dik == kDikLCtrl || dik == kDikRCtrl || dik == kDikLShift || dik == kDikRShift || dik == kDikLAlt || dik == kDikRAlt; }

// One read of the keyboard (the game's, with the injected keys in it): the state and its edges for mods.
void KeysRead(const uint8_t *state) {
    for (int i = 0; i < 256; i++) {
        uint8_t now = state[i] & 0x80 ? 1 : 0;
        g_keyEdge[i] = now && !g_keyNow[i];
        g_keyNow[i] = now;
    }
    bool ctrl = g_keyNow[kDikLCtrl] || g_keyNow[kDikRCtrl], shift = g_keyNow[kDikLShift] || g_keyNow[kDikRShift],
         alt = g_keyNow[kDikLAlt] || g_keyNow[kDikRAlt];
    if (g_grab == kGrabWaiting) {
        for (int i = 1; i < 256; i++) {
            if (!g_keyEdge[i] || IsModifier(i)) continue;
            if (i == 0x01) { g_grab = kGrabCancelled; g_grabSwallow = i; break; }   // (Esc)
            g_grabbed = std::string(ctrl ? "Ctrl+" : "") + (shift ? "Shift+" : "") + (alt ? "Alt+" : "") + DikName(i);
            g_grab = kGrabDone;
            g_grabSwallow = i;
            break;
        }
        return;   // (no hotkey fires while a key is being taken)
    }
    for (Hotkey &h : g_hotkeys)
        if (g_keyEdge[h.key] && h.ctrl == ctrl && h.shift == shift && h.alt == alt) h.pending = true;
}

// DirectInput key codes by name (the ones agents will want; any other by its number).
struct KeyName { const char *name; int dik; };
const KeyName kKeys[] = {
    {"Esc", 0x01}, {"1", 0x02}, {"2", 0x03}, {"3", 0x04}, {"4", 0x05}, {"5", 0x06}, {"6", 0x07}, {"7", 0x08},
    {"8", 0x09}, {"9", 0x0A}, {"0", 0x0B}, {"Minus", 0x0C}, {"Equals", 0x0D}, {"Backspace", 0x0E}, {"Tab", 0x0F},
    {"Q", 0x10}, {"W", 0x11}, {"E", 0x12}, {"R", 0x13}, {"T", 0x14}, {"Y", 0x15}, {"U", 0x16}, {"I", 0x17},
    {"O", 0x18}, {"P", 0x19}, {"Enter", 0x1C}, {"Ctrl", 0x1D}, {"A", 0x1E}, {"S", 0x1F}, {"D", 0x20}, {"F", 0x21},
    {"G", 0x22}, {"H", 0x23}, {"J", 0x24}, {"K", 0x25}, {"L", 0x26}, {"Shift", 0x2A}, {"Z", 0x2C}, {"X", 0x2D},
    {"C", 0x2E}, {"V", 0x2F}, {"B", 0x30}, {"N", 0x31}, {"M", 0x32}, {"RightShift", 0x36}, {"Alt", 0x38},
    {"Space", 0x39}, {"CapsLock", 0x3A}, {"F1", 0x3B}, {"F2", 0x3C}, {"F3", 0x3D}, {"F4", 0x3E}, {"F5", 0x3F},
    {"F6", 0x40}, {"F7", 0x41}, {"F8", 0x42}, {"F9", 0x43}, {"F10", 0x44}, {"F11", 0x57}, {"F12", 0x58},
    {"NumEnter", 0x9C}, {"RightCtrl", 0x9D}, {"RightAlt", 0xB8}, {"Home", 0xC7}, {"Up", 0xC8}, {"PageUp", 0xC9},
    {"Left", 0xCB}, {"Right", 0xCD}, {"End", 0xCF}, {"Down", 0xD0}, {"PageDown", 0xD1}, {"Insert", 0xD2},
    {"Delete", 0xD3},
    {"LeftBracket", 0x1A}, {"RightBracket", 0x1B}, {"Semicolon", 0x27}, {"Apostrophe", 0x28}, {"Grave", 0x29},
    {"Backslash", 0x2B}, {"Comma", 0x33}, {"Period", 0x34}, {"Slash", 0x35}, {"NumMultiply", 0x37},
    {"Num7", 0x47}, {"Num8", 0x48}, {"Num9", 0x49}, {"NumMinus", 0x4A}, {"Num4", 0x4B}, {"Num5", 0x4C},
    {"Num6", 0x4D}, {"NumPlus", 0x4E}, {"Num1", 0x4F}, {"Num2", 0x50}, {"Num3", 0x51}, {"Num0", 0x52},
    {"NumPeriod", 0x53}, {"NumDivide", 0xB5}, {"Pause", 0xC5},
};

// A key's name from its code (ours: the game's own names come from the keyboard layout and may not be ASCII).
std::string DikName(int dik) {
    for (const KeyName &n : kKeys) if (n.dik == dik) return n.name;
    char b[16];
    snprintf(b, sizeof b, "0x%02X", dik);
    return b;
}

int KeyCode(const json &k) {
    if (k.is_number_integer()) return k.get<int>() & 0xFF;
    if (!k.is_string()) return -1;
    std::string s = k.get<std::string>();
    for (const KeyName &n : kKeys) if (!_stricmp(n.name, s.c_str())) return n.dik;
    char *end;
    long v = strtol(s.c_str(), &end, 0);
    return *end || s.empty() ? -1 : static_cast<int>(v & 0xFF);
}

// The actions, in slot order: the controls menu's rows (two slots: the primary and the secondary binding) and the
// ones with one slot. On foot (0..31): the 1.2 menu's rows (the owner's screenshot, 2026-10-13) and the code that
// reads them (C_player::AI 0x5937B0, its on-foot input 0x58F4B0); the menu's one row "Aiming" is two axes here.
// Driving (33..59): the code that reads them (C_player's driving input 0x5917F0: the pairs it tests, what each
// does) under the menu's texts (330..344). Slot 32 is read by none of them. Names are matched without case, spaces
// or punctuation. Slots past the list are named by number.
struct Action { const char *name; int slots; };
const Action kActions[] = {
    {"Forwards", 2}, {"Backwards", 2}, {"Left", 2}, {"Right", 2}, {"Walk/Run", 2}, {"Action", 2}, {"Fire", 2},
    {"Crouch", 2}, {"Jump", 2}, {"Aim X", 1}, {"Aim Y", 1}, {"Cycle Up", 2}, {"Cycle Down", 2}, {"Inventory", 1},
    {"Hide Weapon", 1}, {"Drop Weapon", 1}, {"Toggle Run/Walk", 1}, {"Reload", 1}, {"Sniper Mode", 1},
    {"Objectives", 1}, {"City Map", 1},
    {"", 1},
    {"Accelerate", 2}, {"Brake", 2}, {"Steer Left", 2}, {"Steer Right", 2}, {"Handbrake", 2}, {"Speed Limiter", 2},
    {"Gear Up", 2}, {"Gear Down", 2}, {"Horn", 2}, {"Look Left", 2}, {"Look Right", 2}, {"Clutch", 2},
    {"Manual/Auto Gearing", 1}, {"Change Camera", 1}, {"Replace Car", 1},
};

struct SlotInfo { std::string action; int index; };   // index: 0 primary, 1 secondary
std::vector<SlotInfo> SlotNames(int n) {
    std::vector<SlotInfo> out(n);
    int s = 0;
    for (const Action &a : kActions)
        for (int k = 0; k < a.slots && s < n; k++, s++) out[s] = {*a.name ? a.name : "slot " + std::to_string(s), k};
    for (; s < n; s++) out[s] = {"slot " + std::to_string(s), 0};
    return out;
}

// A name as it is compared: letters and digits only, lower case ("Walk/Run", "walk run", "WalkRun" are one).
std::string Plain(const std::string &s) {
    std::string out;
    for (unsigned char ch : s) if (isalnum(ch)) out += static_cast<char>(tolower(ch));
    return out;
}

// An action by name (its primary slot) or a slot by number; -1 when unknown.
int SlotOf(const json &a, std::string *name) {
    int n = SlotCount();
    if (a.is_number_integer()) {
        int s = a.get<int>();
        if (s < 0 || s >= n) return -1;
        *name = "slot " + std::to_string(s);
        return s;
    }
    if (!a.is_string()) return -1;
    std::string want = Plain(a.get<std::string>());
    std::vector<SlotInfo> names = SlotNames(n);
    for (int s = 0; s < n; s++)
        if (Plain(names[s].action) == want) { *name = names[s].action; return s; }
    return -1;
}

void FireHotkeys() {
    for (size_t i = 0; i < g_hotkeys.size(); i++) {   // (a hotkey's function may register hotkeys)
        if (!g_hotkeys[i].pending) continue;
        g_hotkeys[i].pending = false;
        Hotkey h = g_hotkeys[i];
        if (ModAlive(h.mod)) ModCall(h.mod, h.fn, h.user, "a hotkey");
    }
}
} // namespace

static float SlotValue(int slot, bool pressed);

int KeyCodeOf(const char *name) {
    if (!name || !*name) return -1;
    for (const KeyName &n : kKeys) if (!_stricmp(n.name, name)) return n.dik;
    char *end;
    long v = strtol(name, &end, 0);
    return *end || v <= 0 || v > 255 ? -1 : static_cast<int>(v);
}
void KeyGrabStart() { g_grab = VirtualKeys() ? kGrabNone : kGrabWaiting; g_grabbed.clear(); }
void KeyGrabStop() { if (g_grab == kGrabWaiting) g_grab = kGrabNone; }
int KeyGrabResult(std::string *combo) {   // 0 waiting (or none), 1 a key taken, -1 Esc
    if (g_grab == kGrabDone) { *combo = g_grabbed; g_grab = kGrabNone; return 1; }
    if (g_grab == kGrabCancelled) { g_grab = kGrabNone; return -1; }
    return 0;
}
bool KeyGrabbing() { return g_grab == kGrabWaiting; }
bool KeyDown(int key) { return key > 0 && key < 256 && g_keyNow[key]; }
bool KeyPressed(int key) { return key > 0 && key < 256 && g_keyEdge[key]; }

int ActionSlotOf(const char *name) {
    if (!name || !ActionsKnown()) return -1;
    std::string found;
    return SlotOf(json(std::string(name)), &found);
}

// The slots of the action a slot belongs to: its primary and, for an action with two rows in the controls menu, its
// secondary (kActions' order); a slot past the list is alone.
static void SlotGroup(int slot, int *first, int *count) {
    *first = slot;
    *count = 1;
    int s = 0;
    for (const Action &a : kActions) {
        if (slot >= s && slot < s + a.slots) { *first = s; *count = a.slots; return; }
        s += a.slots;
    }
}

// An action's value, whichever of its slots is asked: every binding of it (the primary and the secondary row), the
// one pushed furthest, as the game takes the two as one action (on foot either at 0.25 or more; driving the primary,
// else the secondary). Asked by a mod's action_held / action_pressed: one slot alone read only the primary binding,
// so a player on the secondary keys (the arrows) was not seen (found 2026-10-18: devtools' flying).
float ActionValue(int slot, bool pressed) {
    if (!ActionsKnown() || slot < 0 || slot >= SlotCount()) return 0.0f;
    int first = 0, count = 1;
    SlotGroup(slot, &first, &count);
    float best = 0.0f;
    for (int k = first; k < first + count && k < SlotCount(); k++) {
        float v = SlotValue(k, pressed);
        if (std::fabs(v) > std::fabs(best)) best = v;
    }
    return best;
}

// "F5", "Ctrl+F5", "Ctrl+Shift+R": modifiers, then the key (a modifier alone is a key too).
bool HotkeyAdd(MmlMod *mod, const char *combo, MmlHotkeyFn fn, void *user) {
    if (!ModAlive(mod) || !combo || !fn) return false;
    Hotkey h{mod, -1, false, false, false, fn, user, combo, false};
    std::string text = combo;
    for (size_t at = 0; at <= text.size();) {
        size_t plus = text.find('+', at);
        if (plus == std::string::npos) plus = text.size();
        std::string part = text.substr(at, plus - at);
        part.erase(0, part.find_first_not_of(" \t"));
        part.erase(part.find_last_not_of(" \t") + 1);
        bool last = plus == text.size();
        at = plus + 1;
        if (part.empty()) return false;
        if (!last) {
            if (!_stricmp(part.c_str(), "Ctrl") || !_stricmp(part.c_str(), "Control")) h.ctrl = true;
            else if (!_stricmp(part.c_str(), "Shift")) h.shift = true;
            else if (!_stricmp(part.c_str(), "Alt")) h.alt = true;
            else return false;
            continue;
        }
        if ((h.key = KeyCodeOf(part.c_str())) <= 0) return false;
    }
    if (h.key == kDikLCtrl || h.key == kDikRCtrl) h.ctrl = true;
    if (h.key == kDikLShift || h.key == kDikRShift) h.shift = true;
    if (h.key == kDikLAlt || h.key == kDikRAlt) h.alt = true;
    for (Hotkey &old : g_hotkeys)
        if (old.mod == mod && old.fn == fn && old.user == user) {   // bound again
            h.pending = old.pending && old.key == h.key && old.ctrl == h.ctrl && old.shift == h.shift && old.alt == h.alt;
            old = h;
            return true;
        }
    g_hotkeys.push_back(h);
    return true;
}

void HotkeysRemove(MmlMod *mod) {
    for (size_t i = 0; i < g_hotkeys.size();)
        if (g_hotkeys[i].mod == mod) g_hotkeys.erase(g_hotkeys.begin() + i);
        else i++;
}
