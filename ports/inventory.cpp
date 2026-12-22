// Item records come from the game, including changes made by other loaders.
// Never keep an address into a table or a person's inventory across calls.
#include "scene.h"
#include "services.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace host::engine {
namespace {
#include "item_catalog.inc"

bool supported() {
    auto *inv = world.inventory;
    return inv && inv->size >= offsetof(MmlEngineInventory, allocate) && inv->table && inv->slot && inv->edit;
}
bool owner(void *h) {
    if (!known(h, false)) return false;
    const int t = world.type(h);
    return t == 2 || t == 27;
}
unsigned table(const void *&base) {
    unsigned n = 0;
    if (!ready() || !supported() || !attempt([&] { n = world.inventory->table(&base); }) ||
        !base || n > 1000) return 0;
    return n;
}
struct Record {
    char name[32];
    unsigned flags;
    char model[40];
    unsigned char metadata[20];
    int loaded, reserve;
    unsigned char rest[84];
};
static_assert(sizeof(Record) == 188 && offsetof(Record, loaded) == 0x60);
bool read(const void *base, unsigned index, Record &out) {
    return MemRead(reinterpret_cast<uintptr_t>(base) + index * sizeof(out), &out, sizeof(out));
}
int capacity(int item, int *loaded, int *reserve) {
    const void *base = nullptr;
    Record def{};
    if (item <= 0 || !loaded || !reserve || unsigned(item) >= table(base) || !read(base, item, def)) return 0;
    *loaded = def.loaded;
    *reserve = def.reserve;
    return 1;
}
std::vector<ItemRec> catalog() {
    std::vector<ItemRec> defs;
    const void *base = nullptr;
    unsigned n = table(base);
    for (unsigned i = 0; i < n; ++i) {
        Record def{};
        if (!read(base, i, def)) return {};
        defs.push_back({int(i), Str(reinterpret_cast<uintptr_t>(def.name), sizeof(def.name)),
                        Str(reinterpret_cast<uintptr_t>(def.model), sizeof(def.model)), def.flags,
                        def.loaded, def.reserve});
    }
    return defs;
}
int find(const std::vector<ItemRec> &defs, const std::string &name, std::string &error) {
    return Pick(defs, name, "item", [](const ItemRec &d) { return std::vector<std::string>{d.name}; }, &error);
}
bool ammo(void *h, int n, int loaded, int reserve) {
    bool found = false;
    return ready() && supported() && n >= 0 && n < MML_SLOT_COUNT && attempt([&] {
        MmlEngineSlot v{};
        if (!owner(h) || !world.inventory->slot(h, n, &v) || !v.id || !v.loaded || !v.reserve) return;
        if (loaded >= 0) *v.loaded = loaded;
        if (reserve >= 0) *v.reserve = reserve;
        found = true;
    }) && found;
}
bool change(void *h, int id, int &loaded, int &reserve, bool give) {
    int clip, spare;
    if (!capacity(id, &clip, &spare)) return false;
    if (loaded < 0) loaded = clip;
    if (reserve < 0) reserve = spare;
    bool eligible = false;
    if (!attempt([&] { eligible = owner(h); }) || !eligible) return false;
    if (give && EngineScriptsReady()) {
        // Insert returns false even for a successful partial magazine merge.
        // Match the native mission opcode and retail SDK, including NPC selection.
        std::string reason;
        return WorldGive(h, id, loaded, reserve, &reason);
    }
    bool ok = false;
    return attempt([&] {
        ok = world.inventory->edit(h, id, loaded, reserve, give) != 0;
    }) && ok;
}
} // namespace

bool inventoryReady() { return supported(); }
int items(void *h, MmlItem *out, int max, bool fromRoster) {
    int count = -1;
    if (!ready() || !supported() || !attempt([&] {
        if (fromRoster ? world.type(h) == 3 : !owner(h)) return;
        count = 0;
        for (int n = 0; n < MML_SLOT_COUNT; ++n) {
            MmlEngineSlot v{};
            if (!world.inventory->slot(h, n, &v) || !v.id) continue;
            if (!v.loaded || !v.reserve) { count = -1; return; }
            if (out && count < max) out[count] = MmlItem{n, int(v.id), *v.loaded, *v.reserve};
            ++count;
        }
    })) return -1;
    return count;
}
void installInventory(MmlHost &api) {
    if (!supported()) return;
    api.item_id = [](const char *name) {
        std::string error;
        return name ? find(catalog(), name, error) : -1;
    };
    api.item_ammo_capacity = capacity;
    api.give_item = [](MmlMod *m, void *h, int id, int loaded, int reserve) -> int {
        return valid(m) && change(h, id, loaded, reserve, true);
    };
    api.human_take_item = [](MmlMod *m, void *h, int id) -> int {
        int loaded = 0, reserve = 0;
        return valid(m) && change(h, id, loaded, reserve, false);
    };
    api.human_items = [](MmlMod *m, void *h, MmlItem *v, int max) {
        return valid(m) ? std::max(0, items(h, v, max)) : 0;
    };
    api.item_ammo_set = [](MmlMod *m, void *h, int slot, int loaded, int reserve) -> int {
        return valid(m) && ammo(h, slot, loaded, reserve);
    };
}
bool inventoryMethod(const std::string &method) {
    return method == "human.items" || method == "human.ammo" || method == "human.take" ||
           method == "world.items" || method == "world.give";
}
bool inventoryMethod(const std::string &method, const Json &p, Json &out, std::string &error) {
    auto fail = [&](const char *reason) { error = reason; return false; };
    if (!supported()) return fail("inventory unavailable");
    auto defs = catalog();
    if (defs.empty()) return fail("item table unavailable");
    Json list = Json::array();
    if (method == "world.items") {
        auto q = Lower(p.value("query", ""));
        for (auto &d : defs) {
            if (Lower(d.name).find(q) == std::string::npos) continue;
            char flags[16];
            std::snprintf(flags, sizeof flags, "0x%08X", d.flags);
            list.push_back({{"id", d.id}, {"name", d.name}, {"kind", ItemKind(d.flags)}, {"model", d.model},
                            {"magazine", d.magazine}, {"reserve", d.reserve}, {"flags", flags}});
            auto mod = ItemOwner(d.id);
            if (!mod.empty()) list.back()["mod"] = mod;
        }
        out = {{"count", list.size()}, {"items", list}};
        return true;
    }
    void *h = resolve(p);
    if (method == "world.give" || method == "human.take") {
        const auto &id = p.at(p.contains("item") ? "item" : "weapon");
        int n = find(defs, id.is_number_integer() ? id.dump() : id.get<std::string>(), error);
        if (n < 0) return false;
        int loaded = 0, reserve = 0;
        const bool give = method == "world.give";
        if (give) { loaded = p.value("loaded", -1); reserve = p.value("reserve", -1); }
        if (!change(h, n, loaded, reserve, give)) return fail("inventory change rejected");
        if (give) {
            out = {{"actor", hex(h)}, {"item", n}, {"name", defs[n].name}, {"loaded", loaded}, {"reserve", reserve}};
            return true;
        }
    } else if (method == "human.ammo" &&
               !ammo(h, p.value("slot", 0), p.value("loaded", -1), p.value("reserve", -1))) {
        return fail("invalid person or empty slot");
    }
    MmlItem entries[MML_SLOT_COUNT];
    const int count = items(h, entries, MML_SLOT_COUNT);
    if (count < 0) return fail("invalid person");
    static const char *names[MML_SLOT_COUNT] = {"hand", "belt 1", "belt 2", "belt 3", "belt 4", "belt 5",
                                               "coat", "extra 1", "extra 2", "extra 3", "extra 4", "car"};
    for (int i = 0; i < count; ++i) {
        auto &v = entries[i];
        list.push_back({{"slot", v.slot}, {"where", names[v.slot]}, {"id", v.id},
                        {"name", unsigned(v.id) < defs.size() ? defs[v.id].name : ""},
                        {"loaded", v.loaded}, {"reserve", v.reserve}});
    }
    out = {{"actor", hex(h)}, {"items", list}};
    return true;
}
} // namespace host::engine

namespace host {
std::string WorldItemName(int id) {
    const void *base = nullptr;
    engine::Record def{};
    if (id < 0 || unsigned(id) >= engine::table(base) || !engine::read(base, id, def)) return {};
    return engine::Str(reinterpret_cast<uintptr_t>(def.name), sizeof(def.name));
}
} // namespace host
