#pragma once

#include <windows.h>
#include <d3d9.h>
#include <unknwn.h>

// The native scope pass uses the game's IDirect3DDevice8. These are its
// slots and layouts. Most enum values are shared with D3D9.
namespace d3d8 {

enum DeviceSlot {
    CreateTexture = 20, CopyRects = 28, SetRenderTarget = 31, GetRenderTarget = 32,
    GetDepthStencilSurface = 33, SetViewport = 40, GetViewport = 41, SetRenderState = 50,
    ApplyStateBlock = 54, DeleteStateBlock = 56, CreateStateBlock = 57,
    SetTexture = 61, SetTextureStageState = 63, DrawPrimitiveUP = 72, DrawIndexedPrimitiveUP = 73,
    SetVertexShader = 76, CreatePixelShader = 87, SetPixelShader = 88,
    DeletePixelShader = 90, SetPixelShaderConstant = 91
};
enum TextureSlot { GetSurfaceLevel = 15, LockRect = 16, UnlockRect = 17 };
enum SurfaceSlot { GetDesc = 8 };
enum SamplerState { AddressU = 13, AddressV = 14, MagFilter = 16, MinFilter = 17, MipFilter = 18 };

struct SurfaceDesc {
    D3DFORMAT format;
    D3DRESOURCETYPE type;
    DWORD usage;
    D3DPOOL pool;
    UINT size;
    D3DMULTISAMPLE_TYPE multisample;
    UINT width, height;
};
static_assert(sizeof(SurfaceDesc) == 32);

template <class... Args>
HRESULT Call(void *object, unsigned slot, Args... args) {
    using Fn = HRESULT(STDMETHODCALLTYPE *)(void *, Args...);
    auto vtable = *static_cast<void ***>(object);
    return reinterpret_cast<Fn>(vtable[slot])(object, args...);
}

class StateBlock {
public:
    explicit StateBlock(void *device) : device_(device) {
        result = Call(device_, CreateStateBlock, D3DSBT_ALL, &token_);
    }
    StateBlock(const StateBlock &) = delete;
    StateBlock &operator=(const StateBlock &) = delete;
    ~StateBlock() { Restore(); }

    HRESULT Restore() {
        if (FAILED(result) || !device_) return result;
        const HRESULT applied = Call(device_, ApplyStateBlock, token_);
        const HRESULT deleted = Call(device_, DeleteStateBlock, token_);
        device_ = nullptr;
        return FAILED(applied) ? applied : deleted;
    }

    HRESULT result;

private:
    void *device_;
    DWORD token_ = 0;
};

} // namespace d3d8
