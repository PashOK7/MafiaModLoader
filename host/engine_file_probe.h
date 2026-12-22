// Private Hf1 load-time observer for the reader's ordinary read-only open.
// The host resolves mod overrides before consulting this callback.
#pragma once
#if defined(MML_ENGINE_PORT) && defined(_WIN64)
#include <windows.h>
namespace host {
inline thread_local HANDLE (*engineOpenRead)(LPCSTR) noexcept = nullptr;
}
#endif
