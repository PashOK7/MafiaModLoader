// Use the selected DXVK source's own ABI and the same CRT as the D3D8 DLL.
#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <cstdint>
#include "d3d9/d3d9_bridge.h"

dxvk::Config::Config() = default;
dxvk::Config::~Config() = default;

namespace {
template<typename I> struct Base : I {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
};

struct Factory : Base<IDxvkLegacyD3DInterfaceBridge> {
    dxvk::Config config;
    void SetD3DCompatibility(DxvkD3DCompatibility) const override {}
    const dxvk::Config *GetConfig() const override { return &config; }
};

struct Device : Base<IDxvkLegacyD3DDeviceBridge> {
    HRESULT CopyRects(IDirect3DSurface9 *, const RECT *, UINT, IDirect3DSurface9 *, const POINT *) override {
        return E_NOTIMPL;
    }
    bool IsSupportedSurfaceFormat(D3DFORMAT) override { return false; }
};
}

extern "C" HRESULT test_bridge(REFIID id, void **out, int device) {
    static Device d;
    static Factory f;
    if (device && id == __uuidof(IDxvkLegacyD3DDeviceBridge)) *out = &d;
    else if (!device && id == __uuidof(IDxvkLegacyD3DInterfaceBridge)) *out = &f;
    else return E_NOINTERFACE;
    return S_OK;
}
