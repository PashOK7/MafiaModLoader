// OpenBin's private frame dictionary. Every caller consumes only the
// mapped frame slot (at +0x28) or writes to it immediately. No caller
// keeps its address, enumerates keys or erases. The native map is still
// constructed and destroyed. Its one inlined insertion is observed too.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hf1::loading {
struct BinNames {
    struct Node {
        unsigned offset, hash;
        unsigned short next;
        Node *original;
        unsigned char reserved[16];
        void *frame;
    };
    static_assert(offsetof(Node, frame) == 0x28 && sizeof(Node) == 48);
    struct Result { Node *node; bool inserted; };
    static_assert(offsetof(Result, inserted) == 8);

    // Empty buckets are zero. The first call can come from the initial
    // scene enumeration or from the primary sector in an empty scene.
    static constexpr unsigned capacity = 24576, buckets = 32768;
    unsigned short heads[buckets]{};
    Node nodes[capacity];
    char names[1 << 20];
    const void *map = nullptr;
    unsigned used = 0, bytes = 0, calls = 0, enumerated = 0, checked = 0, wrong = 0;
    bool sealed = false;
    Node *last = nullptr;
    const char *checking = nullptr;

    // C_str's empty representation has a null header. A copied key is
    // a snapshot: later renames must not modify the loader's dictionary.
    static const char *text(const void *header) noexcept {
        return header ? static_cast<const char *>(header) + 8 : "";
    }
    Result slot(const void *table, const char *key) noexcept {
        if (!table || (map && map != table)) return {};
        map = table;
        ++calls;
        if (!key) key = "";
        unsigned hash = 2166136261u;
        const auto *p = reinterpret_cast<const unsigned char *>(key);
        while (*p) hash = (hash ^ *p++) * 16777619u;
        auto &head = heads[hash % buckets];
        for (auto i = head; i; i = nodes[i - 1].next) {
            auto &n = nodes[i - 1];
            if (n.hash == hash && !std::strcmp(names + n.offset, key)) return {&n, false};
        }
        // Once a key goes to the real tree, keep all future misses
        // there. Existing entries continue to use their original slot.
        const auto size = static_cast<size_t>(p - reinterpret_cast<const unsigned char *>(key)) + 1;
        if (sealed || used == capacity || size > sizeof names - bytes) {
            sealed = true;
            return {};
        }
        auto &n = nodes[used++];
        n.hash = hash;
        n.offset = bytes;
        n.next = head;
        n.frame = nullptr;
        n.original = nullptr;
        std::memcpy(names + bytes, key, size);
        bytes += static_cast<unsigned>(size);
        head = static_cast<unsigned short>(used);
        return {&n, true};
    }

    // In verification mode the game still reads/writes the real node.
    // Synchronize its last write only at the next probe, while that
    // node is still alive. Never read a node after OpenBin returns.
    void compare(Result expected, Node *actual, const bool *inserted) noexcept {
        if (last) last->frame = last->original->frame;
        last = nullptr;
        if (!expected.node || !actual) { ++wrong; return; }
        ++checked;
        auto &n = *expected.node;
        if ((inserted && *inserted != expected.inserted) || n.frame != actual->frame ||
            (n.original && n.original != actual)) ++wrong;
        n.original = actual;
        last = &n;
    }
};
} // namespace hf1::loading
