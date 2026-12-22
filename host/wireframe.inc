// Shared by the native ports and retail. Include in namespace host after render_device.inc.
namespace {
// Scene wireframe affects only triangle draws in the main world's geometry phase.
std::vector<MmlMod *> g_wireframeOwners;
void *g_wireframeDevice;
uint64_t g_wireframeDraws;
bool g_wireframeReady;
enum { kWireSetState = 50, kWireGetState = 51 };
using WireStateGet = HRESULT(__stdcall *)(void *, D3DRENDERSTATETYPE, DWORD *);
using WireStateSet = HRESULT(__stdcall *)(void *, D3DRENDERSTATETYPE, DWORD);

struct WireFill {
    void *device = nullptr;
    DWORD old = D3DFILL_SOLID;
    WireFill(void *d, D3DPRIMITIVETYPE type) {
        if (d != g_wireframeDevice || type < D3DPT_TRIANGLELIST || type > D3DPT_TRIANGLEFAN ||
            GetCurrentThreadId() != MainThread()) return;
        if (SUCCEEDED(Slot<WireStateGet>(d, kWireGetState)(d, D3DRS_FILLMODE, &old)) && old != D3DFILL_WIREFRAME &&
            SUCCEEDED(Slot<WireStateSet>(d, kWireSetState)(d, D3DRS_FILLMODE, D3DFILL_WIREFRAME))) {
            device = d;
            ++g_wireframeDraws;
        }
    }
    ~WireFill() {
        if (device) Slot<WireStateSet>(device, kWireSetState)(device, D3DRS_FILLMODE, old);
    }
};

// Keep the D3D8 signatures intact. In both UP methods some arguments
// are native-width pointers, including arguments passed on the stack.
template <int Vt, class... Args> struct WireDraw {
    using Fn = HRESULT(__stdcall *)(void *, D3DPRIMITIVETYPE, Args...);
    static inline Fn next;
    static HRESULT __stdcall Draw(void *device, D3DPRIMITIVETYPE type, Args... args) {
        WireFill fill(device, type);
        return next(device, type, args...);
    }
};
struct WireSite { int slot; void *detour; void **next; uintptr_t address = 0; };
template <int Vt, class... Args> WireSite MakeWireSite() {
    using Hook = WireDraw<Vt, Args...>;
    return {Vt, reinterpret_cast<void *>(&Hook::Draw), reinterpret_cast<void **>(&Hook::next)};
}
WireSite g_wireSites[] = {
    MakeWireSite<70, UINT, UINT>(),
    MakeWireSite<71, UINT, UINT, UINT, UINT>(),
    MakeWireSite<72, UINT, const void *, UINT>(),
    MakeWireSite<73, UINT, UINT, UINT, const void *, D3DFORMAT, const void *, UINT>()
};

void WireframeUnhook() {
    g_wireframeReady = false;
    for (auto &s : g_wireSites) {
        if (s.address) HookRemoveLink(nullptr, s.address, s.detour);
        s.address = 0;
    }
}

void WireframeBegin(void *device) {
    if (!device || g_wireframeOwners.empty()) return;
    if (g_wireframeReady) {
        const bool same = std::all_of(std::begin(g_wireSites), std::end(g_wireSites), [&](const WireSite &s) {
            return s.address == Slot<uintptr_t>(device, s.slot);
        });
        if (!same) WireframeUnhook();
    }
    if (!g_wireframeReady) {
        std::string error;
        for (auto &s : g_wireSites) {
            const auto at = Slot<uintptr_t>(device, s.slot);
            if (!at || !HookAdd(nullptr, at, s.detour, s.next, &error)) {
                WireframeUnhook();
                return;
            }
            s.address = at;
        }
        g_wireframeReady = true;
    }
    g_wireframeDevice = device;
}

void WireframeEnd() {
    g_wireframeDevice = nullptr;
    if (g_wireframeReady && g_wireframeOwners.empty()) WireframeUnhook();
}

[[maybe_unused]] void WireframeDetach() {
    g_wireframeDevice = nullptr;
    if (g_wireframeReady) WireframeUnhook();
}
} // namespace

int SceneWireframe(MmlMod *owner, int enabled) {
    if (GetCurrentThreadId() != MainThread()) return 0;
    if (!enabled) {
        SceneWireframeModGone(owner);
        return 1;
    }
    if (!WireframeSupported()) return 0;
    if (std::find(g_wireframeOwners.begin(), g_wireframeOwners.end(), owner) == g_wireframeOwners.end())
        g_wireframeOwners.push_back(owner);
    return 1;
}

void SceneWireframeModGone(MmlMod *owner) {
    g_wireframeOwners.erase(std::remove(g_wireframeOwners.begin(), g_wireframeOwners.end(), owner), g_wireframeOwners.end());
    if (g_wireframeOwners.empty() && !g_wireframeDevice && g_wireframeReady) WireframeUnhook();
}
