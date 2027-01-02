// Typed callbacks installed by the verified Hf1 adapter own the outer
// call. The SDK can use their existing continuation, without installing
// a second hook or changing the no-consumer path.
#pragma once
#include <windows.h>
#include <MinHook.h>
#include <type_traits>

#if defined(MML_ENGINE_PORT)
namespace host {
bool ShareEngineEntry(void *site, void *callback, void **continuation);
void ForgetEngineEntries();
}
#endif

namespace hf1 {
template<typename F>
bool queueEntry(void *site, F callback, F *next) {
    auto handler = reinterpret_cast<void *>(callback);
    auto slot = reinterpret_cast<void **>(next);
    if (MH_CreateHook(site, handler, slot) != MH_OK || MH_QueueEnableHook(site) != MH_OK) return false;
#if defined(MML_ENGINE_PORT)
    // The hand-written in-function gates have no C++ parameters. Their
    // displaced instructions and private return paths are not SDK entries.
    if constexpr (std::is_same_v<F, void (*)()>) return true;
    else return host::ShareEngineEntry(site, handler, slot);
#else
    return true;
#endif
}

inline void releaseEntries() {
#if defined(MML_ENGINE_PORT)
    host::ForgetEngineEntries();
#endif
    MH_Uninitialize();
}
} // namespace hf1
