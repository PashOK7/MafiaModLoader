// Load-time iteration over the live LS3DF child links. No index
// survives a call. A callback can remove a child or cancel the walk.
#pragma once
#include <cstdint>
#include <cstring>

namespace hf1::loading {
struct FrameWalk {
    using Callback = int (*)(void *, void *);
    using Enum = int (*)(void *, Callback, void *, unsigned, const char *);
    static constexpr int cancelled = static_cast<int>(0x8000000du);
    static constexpr unsigned typeMask[] = {
        0, 1, 2, 4, 8, 16, 32, 64, 256, 128, 1024, 512, 0, 0, 4096, 8192
    };
    template<class T> static T field(const void *p, size_t offset) noexcept {
        T v;
        std::memcpy(&v, static_cast<const unsigned char *>(p) + offset, sizeof v);
        return v;
    }

    // The native wild mask stops at the first '*' or after the
    // terminator of the shorter string. '?' can match that terminator.
    static bool matches(const char *query, const char *name, unsigned flags) noexcept {
        if (!name) return false;
        const bool exact = (flags & 0x20000) != 0;
        if (!(flags & 0x10000))
            return !(exact ? std::strcmp(query, name) : _stricmp(query, name));
        auto fold = [exact](unsigned char c) {
            return !exact && c >= 'a' && c <= 'z' ? c - 32u : c;
        };
        for (;;) {
            const unsigned char a = *query++, b = *name++;
            if (a == '*') return true;
            if (a != '?' && fold(a) != fold(b)) return false;
            if (!a || !b) return true;
        }
    }

    // ls+1b050 clears the removal sentinel only for a nonempty tree.
    // Read the sibling before calling user code and the child after it.
    // The in-engine recursive method can continue at any single node.
    static int run(void *root, Callback cb, void *data, unsigned flags, const char *name,
                   void *volatile *removed, Enum descend) {
        auto *node = field<void *>(root, 0x148);
        if (!node) return 0;
        *removed = nullptr;
        void *pending[64];
        unsigned count = 0;
        const bool all = (flags & 0xffffu) == 0xffffu;
        for (;;) {
            auto *next = field<void *>(node, 0x158);
            if (count == 64 && next) {
                if (descend(node, cb, data, flags, name) == cancelled) return cancelled;
            } else {
                const auto type = field<unsigned>(node, 0x130);
                int action = 0;
                if ((all || (type < 16 && (flags & typeMask[type]))) &&
                    (!name || matches(name, field<const char *>(node, 0x118), flags))) {
                    action = cb(node, data);
                    if (action == 2) return cancelled;
                }
                if (action != 1 && *removed != node) {
                    if (auto *child = field<void *>(node, 0x148)) {
                        if (next) pending[count++] = next;
                        node = child;
                        continue;
                    }
                }
            }
            if (next) node = next;
            else if (count) node = pending[--count];
            else return 0;
        }
    }
};
} // namespace hf1::loading
