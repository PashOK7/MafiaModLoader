#include "hf1_sources.h"
#include "host.h"
#include "city.h"
#include "services.h"
#include "d3dmirror.h"
#include <d3d9.h>
#include <cstring>

namespace hf1::sources {
namespace {
template<typename T> T &at(void *p, size_t offset) {
    return *reinterpret_cast<T *>(static_cast<uint8_t *>(p) + offset);
}
using CreateBlock = HRESULT (*)(void *, DWORD, DWORD *);
using BlockOp = HRESULT (*)(void *, DWORD);
using Unlock = void (*)(void *);

// Apply through D3D8 so the texture and vertex binding caches in the
// front end agree with the state restored on the same D3D9 device.
bool restoreDevice(void *device8, DWORD token) {
    auto **vt = *static_cast<void ***>(device8);
    const auto apply = reinterpret_cast<BlockOp>(vt[54])(device8, token);
    const auto destroy = reinterpret_cast<BlockOp>(vt[56])(device8, token);
    return SUCCEEDED(apply) && SUCCEEDED(destroy);
}
bool publishSafe() {
    __try { publish(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
} // namespace

bool canCollect() {
    return ready() && host::EngineGeometryReady() && host::EngineMeshesReady() &&
           host::EngineBoundsReady() && host::EngineFogReady();
}

void publish() {
    reinterpret_cast<Unlock>(bound.vbUnlock)(bound.vbManager);
    reinterpret_cast<Unlock>(bound.ibUnlock)(bound.ibManager);
}

Transaction::Transaction(void *device9, uint8_t *h)
    : helper(h), device8(host::RenderDevice(8)), mxcsr(host::FpuDouble()) {
    auto *d = static_cast<IDirect3DDevice9 *>(device9);
    if (!device8 || !host::MirrorOf(d)) return;
    used = at<int>(h, 0x34);
    if (used < 0 || used > 200000 || used > at<int>(h, 0x30)) return;
    opaque = at<int>(h, 0x50);
    transparent = at<int>(h, 0x54);
    std::memcpy(prefix, helper, sizeof prefix);
    for (unsigned i = 0; i < 19; ++i) cached[i] = at<uint32_t>(bound.properties[i], 0);
    auto **vt = *static_cast<void ***>(device8);
    if (FAILED(reinterpret_cast<CreateBlock>(vt[57])(device8, D3DSBT_ALL, &token))) return;
    if (FAILED(d->SetRenderState(D3DRS_FOGENABLE, FALSE))) {
        restoreDevice(device8, token);
        return;
    }
    // Hf1 inlines the fog property check in both object renderers.
    at<uint32_t>(bound.properties[2], 0) = 0;
    begin();
    host::VbRenameBeginSourceWrites(d);
    ready = true;
}

void Transaction::ResetQueue() {
    at<int>(helper, 0x34) = used;
    at<int>(helper, 0x50) = opaque;
    at<int>(helper, 0x54) = transparent;
}

bool Transaction::Finish() {
    if (!ready) return true;
    ready = false;
    const bool published = !poolWritesPending || publishSafe();
    host::VbRenameFinishSourceWrites();
    end();
    ResetQueue();
    // The engine may grow its own array while appending groups. Keep
    // the new allocation and capacity, and restore only the live range.
    std::memcpy(helper, prefix, sizeof prefix);
    const bool restored = restoreDevice(device8, token);
    for (unsigned i = 0; i < 19; ++i) at<uint32_t>(bound.properties[i], 0) = cached[i];
    host::MirrorFrame();
    host::FpuRestore(mxcsr);
    return published && restored;
}
Transaction::~Transaction() { Finish(); }
} // namespace hf1::sources
