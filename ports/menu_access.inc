// Native equivalents of the retail menu queries used by start.cpp.
// The active window is borrowed again after every command, including a
// command which closed a parent and all of its children.
template<class F> bool TryMenu(F &&fn) {
    __try { return fn(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::string MenuString(const char *text, int max = 1023) {
    if (!text) return {};
    char ansi[1024]{};
    if (!TryMenu([&] {
        for (int i = 0; i < max && text[i]; ++i) ansi[i] = text[i];
        return true;
    })) return {};
    wchar_t wide[1024]{};
    return MultiByteToWideChar(GameCodePage(), 0, ansi, -1, wide, 1024) ? Utf8Of(wide) : std::string{};
}
std::string MenuPtr(const void *p) {
    char buf[32]{};
    snprintf(buf, sizeof buf, "0x%p", p);
    return buf;
}
uintptr_t TopMenu() {
    void *p = nullptr;
    if (g_menuOk) TryMenu([&] { p = engineMenus.current(); return true; });
    return reinterpret_cast<uintptr_t>(p);
}
MmlEngineMenuWindow WindowInfo(uintptr_t menu) {
    MmlEngineMenuWindow w{};
    if (menu && TryMenu([&] { return engineMenus.describe(reinterpret_cast<void *>(menu), &w) && w.count <= 4096; }))
        return w;
    return {};
}
uintptr_t UnderMenu(uintptr_t menu) { return reinterpret_cast<uintptr_t>(WindowInfo(menu).parent); }
const char *NativeKind(const std::string &name) {
    if (name == "profileselect") return "profile";
    if (name == "mainmenu" || name == "mainmenurac") return "main";
    if (name == "freeride") return "freeride";
    return "";
}
bool SafeCommand(uintptr_t menu, int command) {
    auto info = WindowInfo(menu);
    if (!info.command || info.closing || TopMenu() != menu) return false;
    return TryMenu([&] {
        engineMenus.click(reinterpret_cast<void *>(menu), static_cast<unsigned>(command));
        return true;
    });
}
bool ControlAt(uintptr_t menu, unsigned i, MmlEngineMenuControl &ctl) {
    return TryMenu([&] { return engineMenus.control(reinterpret_cast<void *>(menu), i, &ctl) && ctl.object; });
}
bool NativeValue(MmlEngineMenuControl &ctl, const float *set, float &out) {
    unsigned type;
    if (engineMenus.pages) return TryMenu([&] {
        return NativePageValue(reinterpret_cast<uintptr_t>(ctl.object), set, &out);
    });
    switch (ctl.tag) {
    case 0x736C6964: case 0x70626172: type = MML_MENU_FLOAT; break; // slid, pbar
    case 0x6368636B: case 0x62736C62: type = MML_MENU_BOOL; break; // chck, bslb
    case 0x6974656E: case 0x6564696E: case 0x736C6469: type = MML_MENU_INT; break;
    default: return false;
    }
    float v = set ? *set : 0;
    if (!std::isfinite(v)) return false;
    if (type == MML_MENU_FLOAT) v = std::clamp(v, 0.f, 1.f);
    if (type == MML_MENU_INT) {
        v = std::round(v);
        if (v < -2147483648.f || v >= 2147483648.f) return false;
    }
    return TryMenu([&] { out = engineMenus.value(ctl.object, type, set ? &v : nullptr); return std::isfinite(out); });
}
bool QueryValue(uintptr_t menu, int id, const float *set, float &out) {
    auto info = WindowInfo(menu);
    for (unsigned i = 0; i < info.count; ++i) {
        MmlEngineMenuControl ctl{};
        if (ControlAt(menu, i, ctl) && ctl.id == static_cast<unsigned>(id))
            return NativeValue(ctl, set, out);
    }
    return false;
}
bool SafeGetValue(uintptr_t menu, int id, float *value) { return QueryValue(menu, id, nullptr, *value); }
bool SafeSetValue(uintptr_t menu, int id, float value) {
    float out;
    return QueryValue(menu, id, &value, out);
}
unsigned RideLevel() { return engineMenus.freeride_level(); }
unsigned RideTrack(uintptr_t menu) { return WindowInfo(menu).track; }

std::string TagName(unsigned tag) {
    char name[5] = {char(tag >> 24), char(tag >> 16), char(tag >> 8), char(tag), 0};
    return name;
}

json NativeDescription(uintptr_t menu) {
    auto w = WindowInfo(menu);
    auto name = MenuString(w.name, 128);
    json controls = json::array();
    std::vector<MmlEngineMenuControl> list;
    std::unordered_map<void *, size_t> byPtr;
    for (unsigned i = 0; i < w.count; ++i) {
        MmlEngineMenuControl ctl{};
        if (ControlAt(menu, i, ctl)) {
            byPtr[ctl.object] = list.size();
            list.push_back(ctl);
        }
    }
    auto unit = [](float v, float scale) { return std::round(v / (scale > .01f ? scale : 1.f) * 10.f) / 10.f; };
    for (auto &ctl : list) {
        char flags[16]{};
        snprintf(flags, sizeof flags, "0x%08X", ctl.flags);
        float width = unit(ctl.width, w.scale_x), height = unit(ctl.height, w.scale_y);
        json row = {{"id", ctl.id}, {"flags", flags}, {"kind", TagName(ctl.tag)},
                    {"control", MenuPtr(ctl.object)}, {"text_id", ctl.text_id}, {"text", MenuString(ctl.text)},
                    {"x", unit(ctl.rel_x, w.scale_x)}, {"y", unit(ctl.rel_y, w.scale_y)}, {"w", width}, {"h", height},
                    {"screen", {unit(ctl.x, w.scale_x), unit(ctl.y, w.scale_y), width, height}},
                    {"parent", nullptr}, {"focused", ctl.object == w.active || (ctl.flags & 0x80000000u) != 0}};
        float v = 0;
        if (NativeValue(ctl, nullptr, v)) row["value"] = v;
        if (auto *owner = NativeItemOwner(menu, ctl.id)) row["item_of"] = owner;
        if (byPtr.count(ctl.parent)) row["parent"] = list[byPtr.at(ctl.parent)].id;
        controls.push_back(std::move(row));
    }
    json result = {{"menu", MenuPtr(reinterpret_cast<void *>(menu))}, {"name", name}, {"kind", NativeKind(name)},
            {"vtable", MenuPtr(w.vtable)}, {"command_handler", DescribeAddress(reinterpret_cast<uintptr_t>(w.command))},
            {"controls", std::move(controls)}};
    if (auto *owner = NativePageOwner(menu)) result["page_of"] = owner;
    return result;
}

bool NativeClick(uintptr_t menu, const json &p, std::string *reply) {
    if (!p.is_object() || !p.contains("id") || !p["id"].is_number_integer() ||
        p["id"] < 0 || p["id"] > UINT32_MAX || (p.contains("menu") && !p["menu"].is_string())) {
        *reply = "id: a control number, menu: optional active window name";
        return false;
    }
    const auto w = WindowInfo(menu);
    if (w.closing || (p.contains("menu") && p["menu"] != MenuString(w.name, 128))) {
        *reply = "the requested window is not the active menu";
        return false;
    }
    for (unsigned i = 0; i < w.count; ++i) {
        MmlEngineMenuControl ctl{};
        if (!ControlAt(menu, i, ctl) || ctl.id != p["id"]) continue;
        // The game tests visibility, enabled state and activatability.
        // Leave focus, hit testing and the click itself to its own Tick.
        if ((ctl.flags & 0x8030u) != 0x8030u || ctl.width <= 0 || ctl.height <= 0) continue;
        float x = (ctl.x + ctl.width * .5f) / w.scale_x;
        float y = (ctl.y + ctl.height * .5f) / w.scale_y;
        if (!(x >= 0 && x <= 800 && y >= 0 && y <= 600)) continue;
        if (!InputClick(x, y, reply)) return false;
        *reply = json{{"id", ctl.id}, {"at", {std::round(x * 10) / 10, std::round(y * 10) / 10}}}.dump();
        return true;
    }
    *reply = "no visible, enabled control of this id on the active menu";
    return false;
}

template<class T> std::vector<T> NativeEntries(bool saves) {
    std::vector<T> out;
    for (unsigned i = 0; i < 1000; ++i) {
        unsigned number = 0;
        const char *name = nullptr;
        if (!TryMenu([&] { return engineMenus.entry(saves, i, &number, &name); })) break;
        out.push_back({static_cast<int>(number), MenuString(name, saves ? 511 : 52)});
    }
    return out;
}
std::vector<Profile> Profiles() { return NativeEntries<Profile>(false); }
std::vector<Save> Saves() {
    auto entries = NativeEntries<Save>(true);
    if (entries.empty() || !entries.front().name.empty()) return entries;
    // In a load dialog the game orders clickable rows newest first.
    auto rows = NativeDescription(TopMenu());
    for (auto &r : rows["controls"]) {
        unsigned i = r.value("id", 0u) - 100u;
        if (i < entries.size()) entries[entries.size() - i - 1].name = r.value("text", "");
    }
    return entries;
}
