// Hf1's private world-source adapter. Only game-thread RENDER_WORLD can
// enter this scope, after native sorting/drawing and before the UI.
#pragma once
#include <cstdint>

namespace hf1::sources {
struct Binding {
    uint8_t *helper{};
    void **scene{};
    void *vbUnlock{}, *vbManager{}, *ibUnlock{}, *ibManager{};
    void *properties[19]{};
};
extern Binding bound;

struct Transaction {
    uint8_t *helper;
    uint8_t prefix[0x28];
    int used, opaque, transparent;
    uint32_t cached[19];
    void *device8;
    unsigned long token = 0;
    uint16_t mxcsr;
    bool ready = false, poolWritesPending = false;
    Transaction(void *device9, uint8_t *helper);
    Transaction(const Transaction &) = delete;
    Transaction &operator=(const Transaction &) = delete;
    ~Transaction();
    void ResetQueue();
    bool Finish();
};

void publish();
bool canCollect();
bool ready() noexcept;
void begin() noexcept;
void end() noexcept;
void draw(unsigned kind, void *visual, void *entry);
} // namespace hf1::sources
