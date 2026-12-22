// The x64 renderer keeps vertex and index buffers in multisets. The
// sort key changes on allocation. Preserve iterator order exactly,
// even when it no longer agrees with a sort by free space.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hf1::loading {
struct FreeBlock {
    void *owner;
    uint32_t index, size;
};
struct FreeNode {
    FreeNode *left, *parent, *right;
    uint8_t color, sentinel, padding[6];
    FreeBlock *block;
};
struct VertexBuffer {
    unsigned char prefix[0xc];
    uint32_t fvf;
    unsigned char format[8];
    uint32_t usage;
    unsigned char storage[0xc];
    FreeNode *free;
    unsigned char occupied[0x24];
    uint32_t available;
};
struct IndexBuffer {
    static constexpr uint32_t fvf = 0;
    unsigned char prefix[0xc];
    uint32_t usage;
    unsigned char storage[0x10];
    FreeNode *free;
    unsigned char occupied[0x24];
    uint32_t available;
};
template<typename Buffer>
struct BufferNode {
    BufferNode *left, *parent, *right;
    uint8_t color, sentinel, padding[6];
    Buffer *buffer;
};
template<typename Buffer>
struct BufferManager {
    unsigned char prefix[0x18];
    BufferNode<Buffer> *head;
    size_t size;
};
using VertexNode = BufferNode<VertexBuffer>;
using IndexNode = BufferNode<IndexBuffer>;
using VertexManager = BufferManager<VertexBuffer>;
using IndexManager = BufferManager<IndexBuffer>;
static_assert(offsetof(IndexBuffer, usage) == 0xc && offsetof(IndexBuffer, free) == 0x20 &&
              offsetof(IndexBuffer, available) == 0x4c && offsetof(IndexNode, buffer) == 0x20 &&
              offsetof(IndexManager, head) == 0x18 && offsetof(IndexManager, size) == 0x20);
static_assert(offsetof(FreeBlock, size) == 0xc && offsetof(FreeNode, block) == 0x20 &&
              offsetof(FreeNode, sentinel) == 0x19 && offsetof(VertexBuffer, free) == 0x28 &&
              offsetof(VertexBuffer, fvf) == 12 && offsetof(VertexBuffer, usage) == 0x18 &&
              offsetof(VertexBuffer, available) == 0x54 && offsetof(VertexNode, sentinel) == 0x19 &&
              offsetof(VertexNode, buffer) == 0x20 && offsetof(VertexManager, head) == 0x18 &&
              offsetof(VertexManager, size) == 0x20);

template<typename Buffer>
class BufferSearch {
    using Iterator = BufferNode<Buffer>;
    using Manager = BufferManager<Buffer>;
    struct Choice { Iterator *node; Buffer *buffer; };
    struct Group {
        uint32_t fvf = 0, usage = 0;
        std::vector<Choice> order;
    };
    std::array<Group, 24> groups;
    size_t used = 0, size = 0;
    Iterator *head = nullptr;
    uint64_t generation = 0;
    bool disabled = false;

    Group *group(uint32_t fvf, uint32_t usage) noexcept {
        for (size_t i = 0; i < used; ++i)
            if (groups[i].fvf == fvf && groups[i].usage == usage) return &groups[i];
        return nullptr;
    }
    template<typename Node>
    static Node *next(Node *node) noexcept {
        if (!node->right->sentinel) {
            node = node->right;
            while (!node->left->sentinel) node = node->left;
        } else {
            auto *p = node->parent;
            while (!p->sentinel && node == p->right) { node = p; p = p->parent; }
            node = p;
        }
        return node;
    }
    // The *inner* multiset removes each changed block before reinsertion.
    // Its rightmost entry is the largest contiguous range. A buffer with
    // enough free entries in total can still fail m_Alloc. Avoid sending
    // such a failure back through the manager's full iterator walk.
    static bool fits(const Buffer *b, uint32_t count, bool walk) noexcept {
        if (b->available < count) return false;
        auto *h = b->free;
        if (!h || !h->sentinel || !h->right || h->right == h || !h->right->block) return true;
        if (!walk) return h->right->block->size >= count;
        for (auto *n = h->left; n != h; n = next(n))
            if (n->block->size >= count) return true;
        return false;
    }
    bool build(const Manager *m, uint64_t epoch) {
        ++rebuilds;
        used = 0;
        auto *node = m->head->left;
        for (size_t i = 0; i < m->size; ++i) {
            if (!node || node->sentinel || !node->buffer) return false;
            auto *b = node->buffer;
            auto *g = group(b->fvf, b->usage);
            if (!g) {
                if (used == groups.size()) return false;
                g = &groups[used++];
                g->fvf = b->fvf;
                g->usage = b->usage;
                g->order.clear();
            }
            g->order.push_back({node, b});
            node = next(node);
        }
        if (node != m->head) return false;
        head = m->head;
        size = m->size;
        generation = epoch;
        return true;
    }
public:
    unsigned requests = 0, hits = 0, rebuilds = 0, longest = 0, checked = 0, wrong = 0;
    // A null return delegates the entire scan. The sentinel means there
    // are no candidates. The game still handles fragmented allocations.
    Iterator *first(const Manager *m, uint32_t fvf, uint32_t usage, uint32_t count,
                    uint64_t epoch, bool verify) noexcept {
        if (disabled || !m || !m->head || !m->head->sentinel || !m->size || m->size > 65536) return nullptr;
        ++requests;
        if (longest < m->size) longest = static_cast<unsigned>(m->size);
        if (m->head != head || m->size != size || generation != epoch) {
            try { disabled = !build(m, epoch); } catch (...) { disabled = true; }
            if (disabled) return nullptr;
        }
        Iterator *answer = head;
        if (auto *g = group(fvf, usage)) {
            for (const auto &c : g->order) {
                if (fits(c.buffer, count, false)) {
                    answer = c.node;
                    ++hits;
                    break;
                }
            }
        }
        if (verify) {
            auto *n = head->left;
            while (n != head) {
                auto *b = n->buffer;
                if (b->fvf == fvf && b->usage == usage && fits(b, count, true)) break;
                n = next(n);
            }
            ++checked;
            if (n != answer) { disabled = true; ++wrong; }
            return nullptr;
        }
        return answer;
    }
};
using VertexIndex = BufferSearch<VertexBuffer>;
using IndexSearch = BufferSearch<IndexBuffer>;
} // namespace hf1::loading
