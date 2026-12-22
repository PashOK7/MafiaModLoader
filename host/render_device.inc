// Shared Direct3D 8/9 camera, projection and state handling. Include in namespace host.
namespace {
// Direct3D 8 by its vtable (no headers): the slots used here.
enum { kDev8GetTransform = 38, kDev8GetViewport = 41 };
template <class F> F Slot(void *obj, int i) { return reinterpret_cast<F>((*reinterpret_cast<void ***>(obj))[i]); }

// Its Direct3D 9 interface (a wrapper's), looked up once a device.
void *g_dev9For;
IDirect3DDevice9 *g_dev9;
IDirect3DDevice9 *Device9(void *dev8) {
    if (!dev8) return nullptr;
    if (dev8 == g_dev9For) return g_dev9;
    g_dev9For = dev8;
    g_dev9 = nullptr;
    IDirect3DDevice9 *d9 = nullptr;
    auto qi = Slot<HRESULT(__stdcall *)(void *, REFIID, void **)>(dev8, 0);
    if (SUCCEEDED(qi(dev8, __uuidof(IDirect3DDevice9), reinterpret_cast<void **>(&d9))) && d9) {
        d9->Release();   // (the wrapper's device holds it)
        g_dev9 = d9;
    }
    return g_dev9;
}

// The game's Direct3D 9 state kept around mods' drawing.
IDirect3DStateBlock9 *g_block;
IDirect3DDevice9 *g_blockFor;
DWORD g_targetCount;
struct Kept {
    IDirect3DDevice9 *device = nullptr;
    IDirect3DStateBlock9 *block = nullptr;
    IDirect3DSurface9 *targets[D3D_MAX_SIMULTANEOUS_RENDERTARGETS]{};
    IDirect3DSurface9 *ds = nullptr;
    DWORD targetCount = 0;
    D3DVIEWPORT9 viewport{};
    bool haveViewport = false;
};
Kept Keep(IDirect3DDevice9 *d) {
    Kept k;
    if (!d) return k;
    if (g_blockFor != d) {
        if (g_block && g_blockFor) g_block->Release();   // (a device made anew: the old block went with the old one)
        g_block = nullptr;
        g_blockFor = d;
        if (FAILED(d->CreateStateBlock(D3DSBT_ALL, &g_block))) g_block = nullptr;
        D3DCAPS9 caps{};
        g_targetCount = SUCCEEDED(d->GetDeviceCaps(&caps))
            ? std::clamp<DWORD>(caps.NumSimultaneousRTs, 1, D3D_MAX_SIMULTANEOUS_RENDERTARGETS) : 1;
    }
    k.device = d;
    k.block = g_block && SUCCEEDED(g_block->Capture()) ? g_block : nullptr;
    k.targetCount = g_targetCount;
    for (DWORD i = 0; i < k.targetCount; ++i) d->GetRenderTarget(i, &k.targets[i]);
    d->GetDepthStencilSurface(&k.ds);
    k.haveViewport = SUCCEEDED(d->GetViewport(&k.viewport));
    return k;
}
void RestoreDrawing(void *state) {
    const auto &k = *static_cast<const Kept *>(state);
    auto *d = k.device;
    if (!d) return;
    for (DWORD i = 0; i < k.targetCount; ++i)
        if (k.targets[i] || i != 0) d->SetRenderTarget(i, k.targets[i]);
    d->SetDepthStencilSurface(k.ds);
    if (k.block) k.block->Apply();
    // SetRenderTarget can reset the viewport to the backing surface's full size.
    if (k.haveViewport) d->SetViewport(&k.viewport);
}
void ReleaseDrawing(Kept &k) {
    for (auto *target : k.targets) if (target) target->Release();
    if (k.ds) k.ds->Release();
}

bool Camera(void *dev8, MmlRenderCamera *c) {
    if (!dev8) return false;
    D3DMATRIX v{}, p{};
    D3DVIEWPORT9 vp{};   // (D3DVIEWPORT8: the same layout)
    if (auto *d9 = Device9(dev8)) {
        if (FAILED(d9->GetTransform(D3DTS_VIEW, &v)) || FAILED(d9->GetTransform(D3DTS_PROJECTION, &p)) ||
            FAILED(d9->GetViewport(&vp))) return false;
    } else {
        auto getT = Slot<HRESULT(__stdcall *)(void *, D3DTRANSFORMSTATETYPE, D3DMATRIX *)>(dev8, kDev8GetTransform);
        auto getV = Slot<HRESULT(__stdcall *)(void *, D3DVIEWPORT9 *)>(dev8, kDev8GetViewport);
        if (FAILED(getT(dev8, D3DTS_VIEW, &v)) || FAILED(getT(dev8, D3DTS_PROJECTION, &p)) ||
            FAILED(getV(dev8, &vp))) return false;
    }
    uint32_t size = c->size;
    *c = MmlRenderCamera{};
    c->size = size;
    memcpy(c->view, &v, sizeof c->view);
    memcpy(c->proj, &p, sizeof c->proj);
    c->right = {v._11, v._21, v._31};
    c->up = {v._12, v._22, v._32};
    c->fwd = {v._13, v._23, v._33};
    // the view's translation is -eye in the camera's axes: eye = -(t.x right + t.y up + t.z fwd)
    c->eye = {-(v._41 * c->right.x + v._42 * c->up.x + v._43 * c->fwd.x),
              -(v._41 * c->right.y + v._42 * c->up.y + v._43 * c->fwd.y),
              -(v._41 * c->right.z + v._42 * c->up.z + v._43 * c->fwd.z)};
    if (p._11 != 0) c->fov_x = 2.0f * std::atan(1.0f / p._11);
    if (p._22 != 0) c->fov_y = 2.0f * std::atan(1.0f / p._22);
    if (p._33 != 0) c->near_z = -p._43 / p._33;
    if (p._33 != 1) c->far_z = p._43 / (1.0f - p._33);
    c->width = static_cast<int>(vp.Width);
    c->height = static_cast<int>(vp.Height);
    return true;
}
DWORD SafeCamera(void *dev8, MmlRenderCamera *c, bool *ok) {
    __try { *ok = Camera(dev8, c); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { *ok = false; return GetExceptionCode(); }
}

// The camera the last frame of the mission's world was drawn with (taken at its stage 1): camera_project, camera_ray.
MmlRenderCamera g_frameCamera{sizeof(MmlRenderCamera)};
bool g_haveFrameCamera;
} // namespace

int RenderProject(const float w[3], float out[3]) {
    if (!g_haveFrameCamera) return 0;
    const MmlRenderCamera &c = g_frameCamera;
    float d[3] = {w[0] - c.eye.x, w[1] - c.eye.y, w[2] - c.eye.z};
    float z = d[0] * c.fwd.x + d[1] * c.fwd.y + d[2] * c.fwd.z;
    if (!(z > c.near_z * 0.5f)) return 0;   // behind the camera
    float x = d[0] * c.right.x + d[1] * c.right.y + d[2] * c.right.z, y = d[0] * c.up.x + d[1] * c.up.y + d[2] * c.up.z;
    // NDC from the projection (row vectors): x' = x _11 + z _31, w' = z
    float nx = (x * c.proj[0] + z * c.proj[8]) / z, ny = (y * c.proj[5] + z * c.proj[9]) / z;
    out[0] = (nx + 1) * 400.0f;
    out[1] = (1 - ny) * 300.0f;
    out[2] = z;
    return 1;
}

bool RenderFrameCamera(MmlRenderCamera *out) {
    if (!g_haveFrameCamera) return false;
    *out = g_frameCamera;
    return true;
}

int RenderRay(float x, float y, float origin[3], float dir[3]) {
    if (!g_haveFrameCamera) return 0;
    const MmlRenderCamera &c = g_frameCamera;
    float nx = x / 400.0f - 1, ny = 1 - y / 300.0f;
    float vx = (nx - c.proj[8]) / c.proj[0], vy = (ny - c.proj[9]) / c.proj[5];
    float d[3] = {c.right.x * vx + c.up.x * vy + c.fwd.x, c.right.y * vx + c.up.y * vy + c.fwd.y, c.right.z * vx + c.up.z * vy + c.fwd.z};
    float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(l > 0)) return 0;
    origin[0] = c.eye.x; origin[1] = c.eye.y; origin[2] = c.eye.z;
    dir[0] = d[0] / l; dir[1] = d[1] / l; dir[2] = d[2] / l;
    return 1;
}
