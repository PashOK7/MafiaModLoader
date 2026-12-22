#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <memory>

namespace hf1 {
struct OggSites {
    void *worker, *close, *destroy, *fill;
    std::array<void *, 6> imports;
    const void *initial = nullptr;
};
struct AudioHook { void *entry, *replacement, **original; };
using WorkerHooks = std::array<AudioHook, 3>;
bool enableMusic(const OggSites &sites, HMODULE codec);
bool musicReady();
namespace music {
std::shared_ptr<const unsigned char> resident(unsigned handle) noexcept;
bool enabledForLoad() noexcept;
void prepare(const unsigned char *data, unsigned length) noexcept;
void refill(const std::atomic_bool &cancel) noexcept;
void wake() noexcept;
void reset() noexcept;
unsigned count() noexcept;
}
} // namespace hf1

namespace host {
hf1::WorkerHooks EngineOggHooks(const hf1::OggSites &sites);
}
