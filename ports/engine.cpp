// The embedding engine owns the frame pump. No retail addresses or loader-lock work.
#include "host.h"
#include "discovery/status.h"
#include "load_report.h"
#include "frame_stats.h"
#include "mml/engine_load.h"
#include "mml/engine_menus.h"
#include "scene.h"
#include "services.h"
#include "transport.h"
#include "animals.h"
#include "bullets.h"
#include "mml/engine_surface.h"
#ifdef _WIN64
#include "hf1.h"
#include "hf1_resolve.h"
#include "hf1_skin.h"
#include "hf1_cursor.h"
#include "../compat32/server.h"
#include "hf1_time.h"
#include <d3d9.h>
#endif
#include "mml/engine.h"
#include "mml/engine_draw.h"
#include "mml/engine_hud.h"
#include "mml/engine_pedestrians.h"
#include "mml/engine_telemetry.h"
#include "mml/engine_input.h"
#include "mml/engine_render.h"
#include "mml/engine_saves.h"
#include "json.hpp"
#include <atomic>
#include <cmath>
#include <limits>
#include <fstream>

namespace host {
MmlEngineMenus engineMenus{};
MmlEngineMenuPages engineMenuPages{};
bool EngineMenusBind(const MmlEngineMenus *m) {
    if (!m || (m->size != offsetof(MmlEngineMenus, cursor) &&
               m->size != offsetof(MmlEngineMenus, pages) && m->size < sizeof *m) ||
        m->window_size != sizeof(MmlEngineMenuWindow) ||
        m->control_size != sizeof(MmlEngineMenuControl) || engineMenus.current || !m->current || !m->describe ||
        !m->control || !m->click || !m->value || !m->entry || !m->freeride_level || !m->profile) return false;
    if (m->size >= sizeof *m && m->pages) {
        const auto &p = *m->pages;
        if (p.size != sizeof p || !p.create || !p.destroy || !p.exchange || !p.allocate ||
            !p.known || !p.populate || !p.open || !p.close || !p.insert || !p.lookup) return false;
        for (auto *search : p.focus) if (!search) return false;
        engineMenuPages = p;
    }
    memcpy(&engineMenus, m, std::min<size_t>(m->size, sizeof engineMenus));
    if (engineMenuPages.create) engineMenus.pages = &engineMenuPages;
    return true;
}
bool EngineSavesBind(const MmlEngineSaves *s);
bool EngineDrawBind(const MmlEngineDraw *draw);
bool EngineInputBind(const MmlEngineInput *input);
void EngineInputSample();
bool EngineInputKeys(unsigned char *);
bool EngineInputMouse(void *);
bool EngineInputActions(bool);
void EngineRenderForget(bool stop);
bool EngineDevice(unsigned op, void *d8, void *d9, int succeeded);
bool EngineRender(unsigned stage, void *scene, void *d8, int world);
namespace {
using json = nlohmann::json;
std::string gameDir, mmlDir, mission;
std::atomic<DWORD> owner{0};
bool active, busy;
bool nativeHf1;
#ifdef _WIN64
bool asiStartup;
#endif
#ifdef _WIN64
hf1::WindowCursor cursor;

// Inspect the primary chain only after a successful attach or reset.
// Never retain a COM reference across reset, or touch exclusive input.
void BindWindow(void *device) {
    IDirect3DSwapChain9 *chain = nullptr;
    if (!device || FAILED(static_cast<IDirect3DDevice9 *>(device)->GetSwapChain(0, &chain))) return;
    D3DPRESENT_PARAMETERS pp{};
    HRESULT hr = chain->GetPresentParameters(&pp);
    chain->Release();
    WCHAR name[16]{};
    if (SUCCEEDED(hr) && pp.hDeviceWindow &&
        GetClassNameW(pp.hDeviceWindow, name, 16) && !lstrcmpiW(name, L"LS3D")) {
        if (!hf1::bindWindowClose(pp.hDeviceWindow)) HLOG("Hf1: unable to protect window close during loading.");
        if (pp.Windowed && !cursor.attach(pp.hDeviceWindow)) HLOG("Hf1: unable to bind the windowed game cursor.");
    }
}
#endif
HANDLE instance;
unsigned features;
int missionState = MML_MISSION_NONE;
uint64_t ticks, callbacks;
double callbackMs, frequency, missionMs;
PortHistory history{};
PortCost viewsCost{}, bridgeCost{};

void Emit(MmlEventType type, double seconds = 0.0) {
    MmlEvent ev{};
    ev.size = sizeof ev;
    ev.type = type;
    ev.dt = static_cast<float>(seconds);
    if (type == MML_EVENT_MISSION_OPEN || type == MML_EVENT_MISSION_LOADED || type == MML_EVENT_MISSION_CLOSE)
        ev.name = mission.c_str();
    Dispatch(ev);
    if (type == MML_EVENT_MISSION_TICK) SidecarTick(ev.dt);
    if (type == MML_EVENT_FRAME) SidecarFrame(ev.dt);
}

bool CloseMission() {
    if (missionState == MML_MISSION_NONE) return false;
    Emit(MML_EVENT_MISSION_CLOSE);
    HappenMissionClosed();
#ifdef _WIN64
    SceneResidencySceneChanged();
    SkinMissionClose();
#endif
    GameCameraMissionClose();
    ScaleMissionClose();
    OrdersMissionClose();
    ScriptMissionClose();
    WorldMissionClose();
    InteractMissionClose();
    ControlMissionClose();
    HudMissionClose();
    LightsMissionClosed();
    SoundMissionClose();
    DroppedItemsReset();
    PropsMissionClose();
    EffectsMissionClosed();
    ShadowsMissionClose();
    VdataMissionClose();
    if (EngineMeshesReady()) MeshesMissionClose();
    StateMissionClose();
    HitsMissionClose();
    AnimsMissionClose();
    engine::clearPoses();
    EngineRenderForget(false);
    FrameCameraMissionClosed();
    missionState = MML_MISSION_NONE;
    mission.clear();
    return true;
}

bool ValidDt(double dt) {
    return std::isfinite(dt) && dt >= 0 && dt <= std::numeric_limits<float>::max();
}

template<class F> int Enter(F fn) noexcept {
    if (owner.load() != GetCurrentThreadId() || !active || busy) return 0;
    struct Guard { Guard() { busy = true; } ~Guard() { busy = false; } } guard;
    try { return fn() ? 1 : 0; }
    catch (...) { HLOG("engine callback failed"); return 0; }
}
// A game call from an SDK method or a bridge command can enter a native
// callback. Keep frame/lifecycle entry closed until the outermost call
// returns. Hit filters handle nested hits independently.
template<class F> int Observe(F fn) noexcept {
    if (owner.load() != GetCurrentThreadId() || !active || !(features & MML_ENGINE_MISSIONS)) return 0;
    static unsigned depth;
    if (depth >= 16) return 0;
    struct Guard {
        bool previous = busy;
        Guard() { busy = true; ++depth; }
        ~Guard() { busy = previous; --depth; }
    } guard;
    try { return fn(); }
    catch (...) { HLOG("engine observation failed"); return 0; }
}
} // namespace

const std::string &GameDir() { return gameDir; }
const std::string &MmlDir() { return mmlDir; }
const char *GameBuild() { return sizeof(void *) == 8 ? "mafia-re-x64" : "mafia-re-x86"; }
DWORD MainThread() { return owner.load(); }
bool EngineLifetimeReady() { return (features & MML_ENGINE_LIFETIMES) != 0; }
int MissionState() { return missionState; }
uint64_t GameMissionMilliseconds() { return static_cast<uint64_t>(missionMs + 0.5); }
const char *MissionName() { return mission.c_str(); }

static bool SidecarBinary(const std::string &filename, bool dll) {
    std::ifstream f(Wide(filename), std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    return f.read(reinterpret_cast<char *>(&dos), sizeof dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
           dos.e_lfanew >= sizeof dos && f.seekg(dos.e_lfanew) &&
           f.read(reinterpret_cast<char *>(&nt), sizeof nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
           nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
           ((nt.FileHeader.Characteristics & IMAGE_FILE_DLL) != 0) == dll;
}

bool EngineCanLoad(const std::string &dir, const std::string &id, const std::string &type,
                   const std::string &entry, const std::string &entry64, bool gfx, std::string *err) {
    const bool files = type == "files";
    if ((!files && type != "native") || (files && (!entry64.empty() || gfx))) {
        *err = "engine port accepts native mods and file-only overlays";
        return false;
    }
    if (gfx && !EngineSupportsEvent(MML_EVENT_RENDER_WORLD)) {
        *err = "graphics mods require the world rendering callbacks";
        return false;
    }
    auto leaf = [](const std::string &s) {
        return !s.empty() && s.front() != '.' && s.back() != '.' && s.size() <= 80 &&
               s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == std::string::npos;
    };
    auto dll = [&](const std::string &s) {
        return leaf(s) && s.size() >= 5 && !_stricmp(s.c_str() + s.size() - 4, ".dll");
    };
    if (!leaf(id) || id == "core" || (!dll(entry) && !(entry.empty() && !entry64.empty()))) {
        *err = "expected a native DLL filename and a non-reserved mod id";
        return false;
    }
    if (!entry64.empty()) {
        auto sep = entry64.find_first_of("\\/");
        const auto filename = sep == std::string::npos ? entry64 : entry64.substr(sep + 1);
        if ((sep != std::string::npos && entry64.substr(0, sep) != "x64") || !dll(filename) ||
            !SidecarBinary(dir + entry64, true) || !SidecarBinary(MmlDir() + "sidecar\\mml-sidecar64.exe", false)) {
            *err = "entry64 requires an AMD64 DLL in the mod or its x64 folder and the x64 sidecar executable";
            return false;
        }
    }
    if (!EngineFilesReady() && (files || PathExists(dir + "files\\"))) {
        *err = "no file bindings in this engine";
        return false;
    }
    // A stale entry after a failed rescan must not opt a removed mod back in.
    if (!PathExists(dir + "mod.json")) { *err = "manifest removed"; return false; }
    return true;
}

bool EngineSupportsEvent(MmlEventType type) {
    switch (type) {
    case MML_EVENT_PRESENT: case MML_EVENT_DEVICE_RESET_BEGIN: case MML_EVENT_DEVICE_RESET_END:
        return (features & MML_ENGINE_DEVICE) != 0;
    case MML_EVENT_RENDER_BEGIN: case MML_EVENT_RENDER_WORLD: case MML_EVENT_RENDER_END:
        return (features & MML_ENGINE_RENDER) != 0;
    case MML_EVENT_VIEW_WORLD: return EngineViewsReady();
    case MML_EVENT_VEHICLE_PHYSICS_STEP: return (features & MML_ENGINE_MISSIONS) && EngineMoveReady();
    case MML_EVENT_CAR_CRASH: case MML_EVENT_VEHICLE_CONTACT:
        return (features & MML_ENGINE_MISSIONS) && EngineContactReady();
    case MML_EVENT_SHOT: case MML_EVENT_EXPLOSION: case MML_EVENT_CAR_EXPLODED:
        return (features & MML_ENGINE_MISSIONS) && engine::effectsReady();
    case MML_EVENT_PEDESTRIAN_HIT: return (features & MML_ENGINE_MISSIONS) && EnginePedestriansReady();
    case MML_EVENT_HUMAN_HIT: case MML_EVENT_HUMAN_CREATED: case MML_EVENT_ACTOR_DESTROYED:
        return (features & MML_ENGINE_MISSIONS) && engine::combatReady();
    case MML_EVENT_BULLET_HIT: return (features & MML_ENGINE_MISSIONS) && EngineBulletsReady();
    case MML_EVENT_DOG_HIT: return (features & MML_ENGINE_MISSIONS) && EngineAnimalsReady();
    case MML_EVENT_TRANSPORT_OCCUPANT_KILL: case MML_EVENT_TRAFFIC_DRIVER_CLONE: case MML_EVENT_TRANSPORT_SHOT:
        return (features & MML_ENGINE_MISSIONS) && EngineTransportReady();
    case MML_EVENT_SCRIPT_DEBUG_TEXT: return EngineScriptDebug();
    case MML_EVENT_HUMAN_DIED: case MML_EVENT_VEHICLE_ENTERED: case MML_EVENT_VEHICLE_LEFT:
    case MML_EVENT_MONEY_CHANGED: return (features & MML_ENGINE_MISSIONS) && EngineWorldReady();
    case MML_EVENT_HUMAN_FELL: return (features & MML_ENGINE_MISSIONS) && engine::world.motion;
    case MML_EVENT_ITEM_GAINED: case MML_EVENT_ITEM_LOST:
        return (features & MML_ENGINE_MISSIONS) && engine::inventoryReady();
    case MML_EVENT_GAME_SAVING: case MML_EVENT_GAME_LOADED:
        return (features & MML_ENGINE_MISSIONS) && EngineSavesReady();
    case MML_EVENT_FILE_CHANGED: return EngineFilesReady();
    case MML_EVENT_CONFIG_CHANGED:
    case MML_EVENT_FRAME: case MML_EVENT_MOD_LOADED: case MML_EVENT_SERVICES_CHANGED: return true;
    case MML_EVENT_MISSION_CLOSE: case MML_EVENT_MISSION_OPEN:
    case MML_EVENT_MISSION_LOADED: case MML_EVENT_MISSION_TICK: return (features & MML_ENGINE_MISSIONS) != 0;
    case MML_EVENT_GAME_PAUSED: case MML_EVENT_GAME_RESUMED: return (features & MML_ENGINE_PAUSE) != 0;
    default: return false;
    }
}

std::string EngineState(uint32_t bytes, const char *last) {
    return json{{"build", GameBuild()}, {"pointer_bytes", sizeof(uintptr_t)}, {"api", MML_API_VERSION},
                {"host_bytes", bytes},
#ifdef _WIN64
                {"asi", asiStartup},
                {"discovery", nativeHf1 ? hf1::bindings()->report : json(nullptr)},
                {"installation", nativeHf1 ? hf1::bindings()->identity : json(nullptr)},
#endif
                {"files", EngineFilesReady()}, {"world", EngineWorldReady()}, {"draw", EngineDrawReady()}, {"input", EngineInputReady()},
                {"device", (features & MML_ENGINE_DEVICE) != 0}, {"render", (features & MML_ENGINE_RENDER) != 0},
                {"sdk_last", last},
                {"adapter", nativeHf1 ? "hf1" : features & MML_ENGINE_PRESENT ? "present" : "callbacks"},
                {"menus", engineMenus.current != nullptr}, {"saves", EngineSavesReady()},
                {"missions", (features & MML_ENGINE_MISSIONS) != 0}, {"pause", (features & MML_ENGINE_PAUSE) != 0},
                {"mission", mission}, {"mission_state", missionState}, {"mission_ticks", ticks},
                {"frames", Frames()}, {"callbacks", callbacks}, {"callback_ms", callbackMs},
                {"game_thread", MainThread()}, {"mem_write", true}, {"hooks", true},
                {"sidecar", SidecarBinary(MmlDir() + "sidecar\\mml-sidecar64.exe", false)}, {"graphics", (features & MML_ENGINE_RENDER) != 0 && RenderDevice(9) != nullptr}}.dump(-1, ' ', false, json::error_handler_t::replace);
}

double ProfNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * 1000 / frequency;
}
void ProfEnter(const MmlMod *mod, const char *) {
    if (mod && GetCurrentThreadId() == MainThread()) ++callbacks;
}
void ProfLeave(const MmlMod *mod, const char *site, double ms) {
    if (GetCurrentThreadId() != MainThread()) return;
    if (mod) {
        callbackMs += ms;
        if (!LoaderOwned(mod)) EngineOwnerCost(mod).sample += ms;
    } else if (site && !strcmp(site, "scene views")) viewsCost.sample += ms;
    else if (site && !strcmp(site, "graphics bridge")) bridgeCost.sample += ms;
}
bool ProfFrameStats(const MmlMod *mod, MmlFrameStats *out) {
    if (!mod || LoaderOwned(mod) || !out || out->size < sizeof(uint32_t) || GetCurrentThreadId() != MainThread())
        return false;
    MmlFrameStats result{};
    mml_stats_read(&history, &EngineOwnerCost(mod), &viewsCost, &bridgeCost, &result);
    result.size = std::min<uint32_t>(out->size, sizeof result);
    memcpy(out, &result, result.size);
    return true;
}
const char *ProfEventSite(int type) {
    switch (type) {
#define MML_FUNCTION(member)
#define MML_EVENT(kind) case MML_EVENT_##kind: return #kind;
#include "sdk_members.inc"
#undef MML_EVENT
#undef MML_FUNCTION
    default: return "UNKNOWN";
    }
}

#ifdef _WIN64
// MSVC x64 uses SSE2. Preserve the original MXCSR across each mod call.
uint16_t FpuDouble() { return static_cast<uint16_t>(_mm_getcsr()); }
void FpuRestore(uint16_t word) { _mm_setcsr(word); }
#endif

int StackOf(const CONTEXT *context, uintptr_t *out, int cap) {
    CONTEXT c = *context;
    int count = 0;
    __try {
#ifdef _WIN64
        while (count < cap && c.Rip && c.Rsp) {
            out[count++] = c.Rip;
            DWORD64 base = 0;
            const auto sp = c.Rsp;
            if (auto entry = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
                PVOID handlerData;
                DWORD64 establisher;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, entry, &c, &handlerData, &establisher, nullptr);
            } else {
                c.Rip = *reinterpret_cast<const DWORD64 *>(c.Rsp);
                c.Rsp += sizeof(DWORD64);
            }
            if (c.Rsp <= sp) break;
        }
#else
        if (cap > 0) out[count++] = c.Eip;
        while (count < cap && c.Ebp >= c.Esp && !(c.Ebp & 3)) {
            auto frame = reinterpret_cast<const uintptr_t *>(c.Ebp);
            if (!frame[1]) break;
            out[count++] = frame[1];
            if (frame[0] <= c.Ebp) break;
            c.Ebp = frame[0];
        }
#endif
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}
} // namespace host

using namespace host;

void *__cdecl mml_engine_load_begin(void *scene, unsigned flags) {
    if (!scene || MainThread() != GetCurrentThreadId()) return nullptr;
    if (flags != 1 && flags != 0xffff) return nullptr;
    return new (std::nothrow) load_lookup::Batch(load_lookup::nativeLayout(), scene, flags,
        flags == 1 ? "cache" : "script", LoadReport);
}
void *__cdecl mml_engine_load_find(void *batch, void *scene, const char *name, unsigned flags, MmlLoadFind nativeFind) {
    if (!nativeFind) return nullptr;
    if (!batch) return nativeFind(scene, name, flags);
    return static_cast<load_lookup::Batch *>(batch)->find(scene, name, flags, nativeFind);
}
void __cdecl mml_engine_load_end(void *batch) {
    delete static_cast<load_lookup::Batch *>(batch);
}

int __cdecl mml_engine_bind_menus(const MmlEngineMenus *menus) {
    return !MainThread() && EngineMenusBind(menus);
}

int __cdecl mml_engine_bind_saves(const MmlEngineSaves *s) {
    return !MainThread() && EngineSavesBind(s);
}

int __cdecl mml_engine_save_event(int op, int profile, int slot, const char *alternate) {
    return Observe([&] {
        if (op == MML_SAVE_READING || op == MML_SAVE_STARTING) {
#ifdef _WIN64
            SceneResidencySceneChanged();
            SkinMissionClose();
#endif
            GameCameraMissionClose();
            ScaleMissionClose();
            OrdersMissionClose();
            ScriptMissionClose();
            WorldMissionClose();
            InteractMissionClose();
            ControlMissionClose();
            HudMissionClose();
            LightsMissionClosed();
            SoundMissionClose();
            DroppedItemsReset();
            PropsMissionClose();
            EffectsMissionClosed();
            if (EngineMeshesReady()) MeshesMissionClose();
            AnimsMissionClose();
            engine::clearPoses();
            FrameCameraMissionClosed();
        }
        return EngineSaveEvent(op, profile, slot, alternate);
    });
}

int __cdecl mml_engine_release(void *object) {
    return Observe([&] {
        if (!EngineLifetimeReady() || !object) return 0;
        EngineSoundFrameGone(object);
        EngineHudFrameGone(object);
        EngineInteractFrameGone(object);
        EngineLifetimeEnd(object);
#ifdef _WIN64
        EngineSkinFrameGone(object);
        compat32::released(object);
#endif
        return 1;
    });
}

int __cdecl mml_engine_start(unsigned abi, unsigned requested) {
    if (abi != MML_ENGINE_ABI || requested & ~(MML_ENGINE_MISSIONS | MML_ENGINE_PAUSE | MML_ENGINE_PRESENT | MML_ENGINE_FILES |
                                          MML_ENGINE_RENDER | MML_ENGINE_DEVICE | MML_ENGINE_LIFETIMES) ||
        ((requested & MML_ENGINE_RENDER) && !(requested & MML_ENGINE_DEVICE)) ||
        ((requested & (MML_ENGINE_PAUSE | MML_ENGINE_LIFETIMES)) && !(requested & MML_ENGINE_MISSIONS)) ||
        ((requested & MML_ENGINE_PRESENT) && (requested & ~(MML_ENGINE_PRESENT | MML_ENGINE_DEVICE)))) return 0;
    DWORD vacant = 0;
    if (!owner.compare_exchange_strong(vacant, GetCurrentThreadId())) return 0;
    try {
        auto path = ModulePath(nullptr);
        auto sep = path.rfind('\\');
        if (sep == std::string::npos) { owner = 0; return 0; }
        gameDir = path.substr(0, sep + 1);
        mmlDir = gameDir + "mml\\";
#ifdef _WIN64
        // A portable runtime can live beside a retail installation. Keep
        // the game's root for assets and saves, but isolate all host state.
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&owner), &self)) { owner = 0; return 0; }
        const auto image = ModulePath(self);
        if (image.empty()) { owner = 0; return 0; }
        const auto portable = gameDir + "MML64\\mml\\";
        if (CompareStringOrdinal(Wide(image).c_str(), -1,
                                 Wide(portable + "runtime\\mafia-re-x64\\MmlEngine.dll").c_str(), -1, TRUE) == CSTR_EQUAL)
            mmlDir = portable;
#endif
        MakeDir(mmlDir);
        instance = CreateFileW(Wide(mmlDir + "engine.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                               0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (instance == INVALID_HANDLE_VALUE) { owner = 0; return 0; }
        LARGE_INTEGER freq;
        QueryPerformanceFrequency(&freq);
        frequency = static_cast<double>(freq.QuadPart);
        features = requested;
        CrashFilterStart();
#ifdef _WIN64
        wchar_t asiPid[32]{};
        const auto length = GetEnvironmentVariableW(L"MML_ASI_PID", asiPid, ARRAYSIZE(asiPid));
        asiStartup = length && length < ARRAYSIZE(asiPid) && std::to_wstring(GetCurrentProcessId()) == asiPid &&
                     GetModuleHandleW(L"MafiaModLoader64.asi") != nullptr;
        if (asiStartup) HLOG("ASI startup: MafiaModLoader64.asi selected the private x64 runtime.");
        nativeHf1 = (features & MML_ENGINE_PRESENT) && hf1::connect();
        discovery::status = nullptr;
        if (nativeHf1) {
            discovery::status = hf1::bindings()->identity;
            discovery::status["machine"] = "x64";
            discovery::status.update(hf1::bindings()->report);
        } else if (features & MML_ENGINE_PRESENT) {
            discovery::status = {{"machine", "x64"}, {"compatible", false},
                                 {"error", hf1::rejection().empty() ? "adapter unavailable" : hf1::rejection()}};
        }
        if (nativeHf1) {
            features |= MML_ENGINE_MISSIONS | MML_ENGINE_PAUSE;
            if ((features & MML_ENGINE_DEVICE) && hf1::renderReady()) {
                features |= MML_ENGINE_RENDER;
                EngineSurfaceBind(MML_SURFACE_UI | (hf1::fogReady() ? MML_SURFACE_VERTEX_FOG : 0));
            }
            if (hf1::lifetimesReady()) features |= MML_ENGINE_LIFETIMES;
            if (hf1::fileLayerMatches()) features |= MML_ENGINE_FILES;
        }
#endif
        if (EngineLifetimeReady()) FrameLifeInit();
        if (features & MML_ENGINE_FILES) FilesInit();
#ifdef _WIN64
        if (nativeHf1 && EngineLifetimeReady() && EngineGroupsReady()) SkinStart();
#endif
        HLOG("MML engine ABI %u, %s, %zu-bit, features %u", abi, GameBuild(), sizeof(void *) * 8, features);
        StartInit();
        MenusInit();
        if (EngineMenusReady()) PanelInit();
        ModsInit();
        GfxInit();
        BridgeStart();
        active = true;
#ifdef _WIN64
        if (nativeHf1) hf1::sync();
#endif
        return 1;
    } catch (...) {
        active = false;
        EngineBridgeStop();
        ModsShutdown();
        EngineRenderForget(true);
#ifdef _WIN64
        if (nativeHf1) hf1::uninstall();
#endif
        EngineFilesStop();
        EngineCrashStop();
        EngineConfigStop();
        if (instance && instance != INVALID_HANDLE_VALUE) CloseHandle(instance);
        return 0;
    }
}

int __cdecl mml_engine_frame(double seconds) {
    return Enter([&] {
        if (!ValidDt(seconds)) return false;
        // PresentSession supplies successful Present-to-Present intervals.
        mml_stats_push(&history, seconds);
        EngineOwnerCostsTick();
        mml_cost_tick(&viewsCost);
        mml_cost_tick(&bridgeCost);
#ifdef _WIN64
        if (nativeHf1) {
            hf1::presented();
            cursor.refresh();
        }
#endif
        ItemsFrame();
        if (EnginePropBodiesReady()) PropsFrame();
        if (EngineDrawReady()) DrawFrame();
        EngineInputSample();
        if (EngineMeshesReady() && (missionState == MML_MISSION_RUNNING ||
                                    missionState == MML_MISSION_PAUSED)) MeshesFrame();
        RunPosted();
        BridgeFrame();
        StartFrame();
        if (EngineMenusReady()) { MenusFrame(); PanelFrame(); }
        ConfigFrame();
        SoundFrame();
        if (EngineFilesReady()) FilesFrame();
        InputFrame();
        Emit(MML_EVENT_FRAME, seconds);
        return true;
    });
}
// The continuation owns the native device lock and returns its real HRESULT.
// If the host refuses this invocation, submit the original Present exactly once.
long __cdecl mml_engine_present(void *d8, MmlEnginePresentFn submit, void *ctx) {
    if (!submit) return E_INVALIDARG;
    bool called = false;
    long result = E_FAIL;
    auto native = [&]() -> HRESULT {
        if (!called) {
            called = true;
            result = submit(ctx);
        }
        return result;
    };
    if (!Enter([&] {
        if (!EngineDevice(MML_DEVICE_SHOW, d8, nullptr, 1)) return false;
        result = GfxShow(d8, native);
        return true;
    })) return native();
    return result;
}
int __cdecl mml_engine_device(unsigned operation, void *d8, void *d9, int ok) {
    return Enter([&] {
        if (!EngineDevice(operation, d8, d9, ok)) return false;
#ifdef _WIN64
        if (nativeHf1) {
            if (operation == MML_DEVICE_RESETTING || operation == MML_DEVICE_DETACH) {
                cursor.detach();
            } else if (operation == MML_DEVICE_ATTACH || (operation == MML_DEVICE_RESTORED && ok))
                BindWindow(d9);
        }
#endif
        return true;
    });
}
int __cdecl mml_engine_bind_groups(const MmlEngineGroups *layout) {
    return !MainThread() && EngineBindGroups(layout);
}
int __cdecl mml_engine_group_begin(int kind, void *visual, void *entry) {
    return MainThread() == GetCurrentThreadId() ? EngineGroupBegin(kind, visual, entry) : 0;
}
void __cdecl mml_engine_group_end() {
    if (MainThread() == GetCurrentThreadId()) EngineGroupEnd();
}
void __cdecl mml_engine_skin_copy(void *visual, unsigned char *dest, unsigned stride, int lod) {
    if (MainThread() == GetCurrentThreadId() && EngineGroupsReady() && visual && stride <= 4096)
        MotionSkinCopy(visual, dest, stride, lod);
}
int __cdecl mml_engine_bind_surface(unsigned flags) {
    return !MainThread() && EngineSurfaceBind(flags);
}
int __cdecl mml_engine_vertex_fog(unsigned char *alpha, unsigned stride, unsigned count, int mode) {
    return MainThread() == GetCurrentThreadId() && EngineVertexFog(alpha, stride, count, mode);
}
int __cdecl mml_engine_render(unsigned stage, void *scene, void *d8, int world) {
    return Enter([&] { return EngineRender(stage, scene, d8, world); });
}
int __cdecl mml_engine_keys(unsigned char *state) {
    return Enter([&] { return EngineInputKeys(state); });
}
int __cdecl mml_engine_mouse(void *state) {
    return Enter([&] { return EngineInputMouse(state); });
}
int __cdecl mml_engine_actions() {
    return Enter([] { return EngineInputActions(true); });
}
int __cdecl mml_engine_bind_input(const MmlEngineInput *input) {
    return !MainThread() && EngineInputBind(input);
}
int __cdecl mml_engine_bind_hud(const MmlEngineHud *p) {
    return !MainThread() && EngineHudBind(p);
}
int __cdecl mml_engine_hide_hud() {
    return Enter([] {
        if (!EngineHudReady()) return false;
        HudPrepare();
        return HudGameHidden();
    });
}
const char *__cdecl mml_engine_text(unsigned id) {
    return MainThread() == GetCurrentThreadId() ? EngineHudText(id) : nullptr;
}
int __cdecl mml_engine_bind_draw(const MmlEngineDraw *draw) {
    return !MainThread() && EngineDrawBind(draw);
}
int __cdecl mml_engine_draw() {
    return Enter([] {
        return EngineDrawQueued();
    });
}
int __cdecl mml_engine_effect(const MmlEngineEffect *effect) {
    return Observe([&] { return effect && engine::effectsReady() ? engine::nativeEffect(*effect) : 0; });
}
int __cdecl mml_engine_ped_hit(MmlEngineHit *hit, int after) {
    return Observe([&] { return hit && hit->human && EnginePedestriansReady() ?
        engine::nativeHit(*hit, after != 0, true) : 0; });
}
int __cdecl mml_engine_human_hit(MmlEngineHit *hit, int after) {
    return Observe([&] { return hit && hit->human && engine::combatReady() ? engine::nativeHit(*hit, after != 0) : 0; });
}
int __cdecl mml_engine_move_begin(void *vehicle, float seconds) {
    return Observe([&] { return VehicleSubscribers(MML_EVENT_VEHICLE_PHYSICS_STEP) && EngineMoveBegin(vehicle, seconds); });
}
int __cdecl mml_engine_move_end(void *vehicle, int solved) {
    return Observe([&] { return EngineMoveEnd(vehicle, solved != 0); });
}
int __cdecl mml_engine_contact(void *car, const void *impulse, const void *point, void *other, const void *primitive) {
    return Observe([&] { return EngineContact(car, impulse, point, other, primitive); });
}
int __cdecl mml_engine_vehicle(void *vehicle, float seconds) {
    return Observe([&] { return EngineVehicleStep(vehicle, seconds); });
}
int __cdecl mml_engine_actor(void *actor, int created) {
    return Observe([&] {
        if (!actor || !engine::combatReady()) return 0;
        engine::actorLife(actor, created != 0);
        return 1;
    });
}
int __cdecl mml_engine_open(const char *name) {
    return Enter([&] {
        if (!(features & MML_ENGINE_MISSIONS) || !name || !*name || missionState != MML_MISSION_NONE) return false;
        mission = name;
        missionState = MML_MISSION_LOADING;
        Emit(MML_EVENT_MISSION_OPEN);
        return true;
    });
}
int __cdecl mml_engine_tick(double seconds) {
    return Enter([&] {
        if (!ValidDt(seconds) || seconds > INT_MAX / 1000. || missionState == MML_MISSION_NONE || missionState == MML_MISSION_PAUSED) return false;
        // The Hf1 frame callback runs on Present after the simulation.
        if (nativeHf1) EngineInputSample();
        if (missionState == MML_MISSION_LOADING) {
            missionState = MML_MISSION_RUNNING;
            Emit(MML_EVENT_MISSION_LOADED);
        }
        ++ticks;
        // Carry sub-millisecond fractions across ticks. Pause and loading
        // never advance the game clock or a mod's timers.
        const auto before = GameMissionMilliseconds();
        missionMs += seconds * 1000.;
        const auto elapsed = GameMissionMilliseconds() - before;
        if (elapsed) InteractTick(static_cast<int>(std::min<uint64_t>(INT_MAX, elapsed)));
        if (EngineScriptsReady()) {
            const auto ms = static_cast<int>(std::min<uint64_t>(INT_MAX, elapsed));
#ifdef _WIN64
            if (nativeHf1) hf1::motion::scripts(ms, seconds, ScriptTick);
            else
#endif
            ScriptTick(ms);
        }
        if (EngineOrdersReady()) OrdersTick(static_cast<int>(std::min<uint64_t>(INT_MAX, elapsed)));
        if (elapsed) AnimsTick(static_cast<int>(std::min<uint64_t>(INT_MAX, elapsed)));
        if (EngineWorldReady()) {
            HappenFrame();
            StatsFrame(static_cast<float>(seconds), seconds > 0);
        }
        if (EngineZonesReady()) InteractFrame();
        Emit(MML_EVENT_MISSION_TICK, seconds);
        return true;
    });
}
int __cdecl mml_engine_pause(int paused) {
    return Enter([&] {
        if (!(features & MML_ENGINE_PAUSE) || missionState != (paused ? MML_MISSION_RUNNING : MML_MISSION_PAUSED)) return false;
        missionState = paused ? MML_MISSION_PAUSED : MML_MISSION_RUNNING;
        Emit(paused ? MML_EVENT_GAME_PAUSED : MML_EVENT_GAME_RESUMED);
        return true;
    });
}
int __cdecl mml_engine_close() { return Enter(CloseMission); }
int __cdecl mml_engine_stop() {
    return Enter([] {
#ifdef _WIN64
        cursor.detach();
#endif
        CloseMission();
        EngineBridgeStop();
        ModsShutdown();
        SoundModGone(nullptr);
        EngineRenderForget(true);
#ifdef _WIN64
        if (nativeHf1) hf1::uninstall();
#endif
        EngineFilesStop();
        EngineCrashStop();
        EngineConfigStop();
        active = false;
        HLOG("engine stopped at %llu frames, %llu ticks", Frames(), ticks);
        CloseHandle(instance);
        return true;
    });
}
