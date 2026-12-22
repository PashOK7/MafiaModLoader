/* Minimal no-GPU device for exercising the real x64 D3D8 front end.
 * Only the test runner copies this DLL as MmlD3D9.dll inside its temporary lab.
 */
#define CINTERFACE
#include <windows.h>
#include <d3d9.h>

HRESULT test_bridge(REFIID id, void **out, int device);

static IDirect3D9Vtbl factory_methods;
static IDirect3DDevice9Vtbl device_methods;
static IDirect3DSurface9Vtbl surface_methods;
static IDirect3D9 factory = { &factory_methods };
static IDirect3DDevice9 device = { &device_methods };
static IDirect3DSurface9 surface = { &surface_methods };
static IDirect3DStateBlock9Vtbl state_methods;
static IDirect3DStateBlock9 block = { &state_methods };
static unsigned blocks, captures, applied, presents;
__declspec(dllexport) void mml_test_only(void) {}

#define REFS(Type) \
    static ULONG WINAPI add_##Type(Type *self) { (void)self; return 2; } \
    static ULONG WINAPI release_##Type(Type *self) { (void)self; return 1; }
REFS(IDirect3D9)
REFS(IDirect3DDevice9)
REFS(IDirect3DSurface9)

static HRESULT WINAPI query_factory(IDirect3D9 *self, REFIID id, void **out) {
    (void)self;
    return test_bridge(id, out, 0);
}
static HRESULT WINAPI query_device(IDirect3DDevice9 *self, REFIID id, void **out) {
    (void)self;
    return test_bridge(id, out, 1);
}
static UINT WINAPI adapters(IDirect3D9 *self) { (void)self; return 1; }
static UINT WINAPI modes(IDirect3D9 *self, UINT adapter, D3DFORMAT fmt) {
    (void)self; (void)adapter; (void)fmt;
    return 0;
}
static HRESULT WINAPI create(IDirect3D9 *self, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags,
                             D3DPRESENT_PARAMETERS *parameters, IDirect3DDevice9 **out) {
    (void)self; (void)adapter; (void)type; (void)window; (void)flags;
    if (!parameters || !out) return D3DERR_INVALIDCALL;
    *out = &device;
    return D3D_OK;
}
static HRESULT WINAPI backbuffer(IDirect3DDevice9 *self, UINT chain, UINT index, D3DBACKBUFFER_TYPE type,
                                 IDirect3DSurface9 **out) {
    (void)self; (void)chain; (void)index; (void)type;
    *out = &surface;
    return D3D_OK;
}
static HRESULT WINAPI depth(IDirect3DDevice9 *self, IDirect3DSurface9 **out) {
    (void)self;
    *out = NULL;
    return D3DERR_NOTFOUND;
}
static ULONG WINAPI drop_block(IDirect3DStateBlock9 *self) {
    (void)self;
    --blocks;
    return 0;
}
static HRESULT WINAPI capture(IDirect3DStateBlock9 *self) {
    (void)self;
    ++captures;
    return S_OK;
}
static HRESULT WINAPI apply(IDirect3DStateBlock9 *self) {
    (void)self;
    ++applied;
    return S_OK;
}
static HRESULT WINAPI save(IDirect3DDevice9 *self, D3DSTATEBLOCKTYPE type, IDirect3DStateBlock9 **out) {
    (void)self;
    if (type != D3DSBT_ALL || blocks) return E_FAIL;
    ++blocks;
    *out = &block;
    return S_OK;
}
static HRESULT WINAPI caps(IDirect3DDevice9 *self, D3DCAPS9 *out) {
    (void)self;
    out->NumSimultaneousRTs = 1;
    return S_OK;
}
static HRESULT WINAPI target(IDirect3DDevice9 *self, DWORD index, IDirect3DSurface9 **out) {
    return backbuffer(self, 0, index, D3DBACKBUFFER_TYPE_MONO, out);
}
static HRESULT WINAPI set_target(IDirect3DDevice9 *self, DWORD index, IDirect3DSurface9 *s) {
    (void)self;
    return (!index && s == &surface) ? S_OK : E_FAIL;
}
static HRESULT WINAPI set_depth(IDirect3DDevice9 *self, IDirect3DSurface9 *s) {
    (void)self;
    return !s ? S_OK : E_FAIL;
}
static HRESULT WINAPI viewport(IDirect3DDevice9 *self, D3DVIEWPORT9 *out) {
    (void)self;
    out->Width = 640; out->Height = 480;
    return S_OK;
}
static HRESULT WINAPI set_viewport(IDirect3DDevice9 *self, const D3DVIEWPORT9 *v) {
    (void)self;
    return v->Width == 640 && v->Height == 480 ? S_OK : E_FAIL;
}
static HRESULT WINAPI reset(IDirect3DDevice9 *self, D3DPRESENT_PARAMETERS *parameters) {
    (void)self; (void)parameters;
    return blocks ? D3DERR_INVALIDCALL : D3D_OK;
}
static HRESULT WINAPI present(IDirect3DDevice9 *self, const RECT *from, const RECT *to, HWND override,
                              const RGNDATA *dirty) {
    (void)self; (void)from; (void)to; (void)override; (void)dirty;
    if (presents >= 3 && (!captures || applied < captures)) return D3DERR_INVALIDCALL;
    return presents++ == 0 ? D3DERR_DEVICELOST : D3D_OK;
}

#pragma comment(linker, "/EXPORT:Direct3DCreate9,@37")
IDirect3D9 *WINAPI Direct3DCreate9(UINT sdk) {
    if (sdk != D3D_SDK_VERSION) return NULL;
    factory_methods.QueryInterface = query_factory;
    factory_methods.AddRef = add_IDirect3D9;
    factory_methods.Release = release_IDirect3D9;
    factory_methods.GetAdapterCount = adapters;
    factory_methods.GetAdapterModeCount = modes;
    factory_methods.CreateDevice = create;
    device_methods.QueryInterface = query_device;
    device_methods.AddRef = add_IDirect3DDevice9;
    device_methods.Release = release_IDirect3DDevice9;
    device_methods.GetBackBuffer = backbuffer;
    device_methods.GetDepthStencilSurface = depth;
    state_methods.Release = drop_block;
    state_methods.Capture = capture;
    state_methods.Apply = apply;
    device_methods.CreateStateBlock = save;
    device_methods.GetDeviceCaps = caps;
    device_methods.GetRenderTarget = target;
    device_methods.SetRenderTarget = set_target;
    device_methods.SetDepthStencilSurface = set_depth;
    device_methods.GetViewport = viewport;
    device_methods.SetViewport = set_viewport;
    device_methods.Reset = reset;
    device_methods.Present = present;
    surface_methods.AddRef = add_IDirect3DSurface9;
    surface_methods.Release = release_IDirect3DSurface9;
    return &factory;
}
