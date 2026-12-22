// The save reader binds all GUIDs before replaying each actor's state.
// One live player can receive several saved numbers. During replay the
// native lookup sees only the number written by the most recent record.
#pragma once
#include <cstring>
#include <vector>

namespace hf1 {
// A model made by the save reader has no saved pose yet. Use a single
// claim at GameInit, only while the same live actor still has the fresh
// frame, local transform and name. Never dereference a remembered pointer.
class RestoreCars {
    struct Row {
        void *actor, *frame;
        char name[64];
        unsigned char transform[0x5c];
        bool claimed, confirmed;
    };
    std::vector<Row> rows;
public:
    unsigned claimed = 0, confirmed = 0;
    void remember(void *actor, void *frame, const char *name, const void *local) noexcept {
        if (!actor || !frame || !name || !*name || !local || rows.size() >= 32) return;
        Row row{};
        const auto n = std::strlen(name);
        if (n >= sizeof row.name) return;
        for (auto &item : rows) if (item.actor == actor) { item.actor = nullptr; return; }
        row.actor = actor;
        row.frame = frame;
        std::memcpy(row.name, name, n + 1);
        std::memcpy(row.transform, local, sizeof row.transform);
        try { rows.push_back(row); } catch (...) {}
    }
    bool claim(void *actor, void *frame, const char *name, const void *local) noexcept {
        if (!actor || !frame || !name || !local) return false;
        for (auto &row : rows) if (row.actor == actor && !row.claimed) {
            if (row.frame != frame || std::strcmp(row.name, name) ||
                std::memcmp(row.transform, local, sizeof row.transform)) {
                row.actor = nullptr;
                return false;
            }
            row.claimed = true;
            ++claimed;
            return true;
        }
        return false;
    }
    void record(void *actor, const char *name) noexcept {
        if (!actor || !name) return;
        for (auto &row : rows) if (row.actor == actor && row.claimed && !row.confirmed &&
            !std::strncmp(row.name, name, sizeof row.name)) {
            row.confirmed = true;
            ++confirmed;
        }
    }
    void forget(void *actor) noexcept {
        for (auto &row : rows) if (row.actor == actor) row.actor = nullptr;
    }
};

class RestoreIds {
    struct Binding {
        void *player;
        unsigned id;
        char name[64];
    };
    std::vector<Binding> rows;
    bool complete = true;
public:
    void remember(unsigned id, void *player, const char *name) noexcept {
        if (!complete || !id || id == ~0u) return;
        Binding row{nullptr, id, {}};
        if (player && name && *name && std::memchr(name, 0, sizeof row.name)) {
            row.player = player;
            std::memcpy(row.name, name, std::strlen(name) + 1);
        }
        try { rows.push_back(row); }
        catch (...) { complete = false; }
    }

    template<class Live>
    void *missing(unsigned id, Live live) const noexcept {
        if (!complete) return nullptr;
        const Binding *saved = nullptr;
        for (const auto &row : rows) if (row.id == id) {
            if (saved || !row.player) return nullptr;
            saved = &row;
        }
        if (!saved) return nullptr;
        // Never dereference a remembered pointer. Validate it against the
        // current registry before trusting even the player's number.
        unsigned number = live(saved->player, saved->name);
        if (!number || number == id) return nullptr;
        // The currently assigned ID can also occur on an unrelated
        // non-player record. We never resolve that ID here. Require a
        // second decoded player record for this exact actor and name.
        for (const auto &row : rows)
            if (row.id == number && row.player == saved->player && !std::strcmp(row.name, saved->name))
                return saved->player;
        return nullptr;
    }
};
} // namespace hf1
