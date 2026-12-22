// Device 8 fixture with verifiable state tokens and COM lifetime.
#pragma once
#include "mml/engine_render.h"
#include <d3d9.h>
#include <thread>

namespace raster {
inline unsigned created, applied, removed, released, viewport, rt;
inline bool failBlock;
inline HRESULT WINAPI query(void *, REFIID, void **out) { *out = nullptr; return E_NOINTERFACE; }
inline ULONG WINAPI release(void *) { ++released; return 1; }
inline void *surfaceSlots[3] = {nullptr, nullptr, reinterpret_cast<void *>(release)};
inline void **surface = surfaceSlots;
inline HRESULT WINAPI set(void *, void *target, void *z) {
    if (target == &surface && !z) ++rt;
    return S_OK;
}
inline HRESULT WINAPI get(void *, void **out) { *out = &surface; return S_OK; }
inline HRESULT WINAPI depth(void *, void **out) { *out = nullptr; return D3DERR_NOTFOUND; }
inline HRESULT WINAPI transform(void *, D3DTRANSFORMSTATETYPE type, D3DMATRIX *out) {
    *out = D3DMATRIX{};
    if (type == D3DTS_VIEW) {
        out->_11 = out->_22 = out->_33 = out->_44 = 1;
        out->_41 = -10;
        out->_42 = -20;
        out->_43 = -30;
    } else if (type == D3DTS_PROJECTION) {
        out->_11 = 1;
        out->_22 = 2;
        out->_31 = 0.125f;
        out->_32 = -0.25f;
        out->_33 = 1.01f;
        out->_34 = 1;
        out->_43 = -1.01f;
    } else return E_FAIL;
    return S_OK;
}
inline HRESULT WINAPI resetViewport(void *, const D3DVIEWPORT9 *v) {
    if (v->Width == 1920 && v->Height == 1080) ++viewport;
    return S_OK;
}
inline HRESULT WINAPI readViewport(void *, D3DVIEWPORT9 *v) {
    *v = {0, 0, 1920, 1080, 0, 1};
    return S_OK;
}
inline HRESULT WINAPI create(void *, D3DSTATEBLOCKTYPE type, DWORD *out) {
    if (type != D3DSBT_ALL || failBlock) return E_FAIL;
    *out = 0x11223344;
    ++created;
    return S_OK;
}
inline HRESULT WINAPI remove(void *, DWORD token) { if (token == 0x11223344) ++removed; return S_OK; }
inline HRESULT WINAPI apply(void *, DWORD token) { if (token == 0x11223344) ++applied; return S_OK; }
inline unsigned markers, beams;
inline bool placed;
inline HRESULT WINAPI setTransform(void *, D3DTRANSFORMSTATETYPE type, const D3DMATRIX *m) {
    placed = type == D3DTS_WORLD && m->_41 == 4 && m->_42 > 5.19f && m->_42 < 5.21f && m->_43 == 10;
    return S_OK;
}
inline HRESULT WINAPI setTexture(void *, DWORD, void *) { return S_OK; }
inline HRESULT WINAPI setState(void *, D3DRENDERSTATETYPE, DWORD) { return S_OK; }
inline HRESULT WINAPI stageState(void *, DWORD, D3DTEXTURESTAGESTATETYPE, DWORD) { return S_OK; }
inline HRESULT WINAPI vertices(void *, DWORD fvf) { return fvf == (D3DFVF_XYZ | D3DFVF_DIFFUSE) ? S_OK : E_FAIL; }
inline HRESULT WINAPI pixels(void *, DWORD shader) { return shader == 0 ? S_OK : E_FAIL; }
inline HRESULT WINAPI primitives(void *, D3DPRIMITIVETYPE kind, UINT count, const void *verts, UINT stride) {
    if (!placed || kind != D3DPT_TRIANGLELIST || !verts || stride != 16) return E_FAIL;
    if (count == 8) ++markers;
    else if (count == 4) ++beams;
    else return E_FAIL;
    return S_OK;
}
inline void *slots[89]{};
inline void **device = slots;
inline int mainScene, nested;

inline bool show() { return mml_engine_device(MML_DEVICE_SHOW, &device, nullptr, 1) != 0; }
inline bool draw() {
    const auto before = scene::cam;
    const auto updates = scene::updated;
    if (!mml_engine_render(MML_RENDER_BEGIN, &mainScene, &device, 1)) return false;
    auto &c = scene::cam;
    if (scene::updated != updates) {
        if (scene::unrelated || c.serial < 0xb0000000 || c.serial >= 0xc0000000 || c.tail[71] != 9 ||
            c.p[0x64 / 4] <= 0 || c.p[0x1a4 / 4] != c.p[0x64 / 4] || c.p[0x224 / 4 + 5] != c.p[0x64 / 4 + 5]) return false;
        if (scene::held != (c.matrix[12] == -81) ||
            (scene::held && (c.p[0x64 / 4 + 8] != -.5f || c.p[1] != .5f || c.p[2] != 100.f))) return false;
    }
    return
        mml_engine_render(MML_RENDER_BEGIN, &nested, &device, 0) &&
        !mml_engine_render(MML_RENDER_WORLD, &nested, &device, 0) &&
        mml_engine_render(MML_RENDER_END, &nested, &device, 0) &&
        !mml_engine_render(MML_RENDER_END, &nested, &device, 0) &&
        mml_engine_render(MML_RENDER_WORLD, &mainScene, &device, 1) &&
        !mml_engine_render(MML_RENDER_WORLD, &mainScene, &device, 1) &&
        mml_engine_render(MML_RENDER_END, &mainScene, &device, 1) &&
        !mml_engine_sector(&mainScene, c.matrix + 12) && scene::lenses == scene::invalidated &&
        std::memcmp(&before, &c, sizeof c) == 0;
}
inline bool test() {
    slots[0] = reinterpret_cast<void *>(query);
    slots[31] = reinterpret_cast<void *>(set);
    slots[32] = reinterpret_cast<void *>(get);
    slots[33] = reinterpret_cast<void *>(depth);
    slots[37] = reinterpret_cast<void *>(setTransform);
    slots[50] = reinterpret_cast<void *>(setState);
    slots[61] = reinterpret_cast<void *>(setTexture);
    slots[63] = reinterpret_cast<void *>(stageState);
    slots[72] = reinterpret_cast<void *>(primitives);
    slots[76] = reinterpret_cast<void *>(vertices);
    slots[88] = reinterpret_cast<void *>(pixels);
    slots[38] = reinterpret_cast<void *>(transform);
    slots[40] = reinterpret_cast<void *>(resetViewport);
    slots[41] = reinterpret_cast<void *>(readViewport);
    slots[54] = reinterpret_cast<void *>(apply);
    slots[56] = reinterpret_cast<void *>(remove);
    slots[57] = reinterpret_cast<void *>(create);
    bool other = false;
    std::thread([&] { other = mml_engine_device(MML_DEVICE_ATTACH, &device, nullptr, 1) || draw(); }).join();
    int passes = 0;
    auto submit = [](void *p) -> long { ++*static_cast<int *>(p); return D3DERR_DEVICELOST; };
    if (mml_engine_present(&surface, submit, &passes) != D3DERR_DEVICELOST || passes != 1) return false;
    if (other || !mml_engine_device(MML_DEVICE_ATTACH, &device, nullptr, 1) ||
        mml_engine_device(MML_DEVICE_ATTACH, &surface, nullptr, 1) || !draw() ||
        mml_engine_present(&device, submit, &passes) != D3DERR_DEVICELOST || passes != 2) return false;
    failBlock = true;
    if (!show()) return false;
    failBlock = false;
    if (!mml_engine_device(MML_DEVICE_RESETTING, &device, nullptr, 1) || show() ||
        !mml_engine_device(MML_DEVICE_RESTORED, &device, nullptr, 0) || show() || draw() ||
        !mml_engine_device(MML_DEVICE_RESETTING, &device, nullptr, 1) ||
        !mml_engine_device(MML_DEVICE_RESTORED, &device, nullptr, 1) || !draw() || !show()) return false;
    return markers == 2 && beams == 2 && created == 4 && removed == created && released == created && applied >= created &&
           rt == applied && viewport == applied;
}
} // namespace raster
