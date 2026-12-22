// A frame's release told (mml.h frame_watch; docs/MODDING.md "A frame's release").
//
// LS3D's frames and meshes are counted references (the count at +4 in both builds). Virtual Release has a shared
// function, but native destruction can inline its decrement/delete and bypass that entry. The base frame
// destructor is also hooked, before unlinking and freeing its fields. A mod
// that keeps a frame (a model, its bones: a ragdoll's) asks to be told before it goes: both are hooked once a mod
// watches anything, and a Release that finds the count at 1 (the last reference: its memory goes in it) calls the
// watchers of that frame first, on the thread that releases it (the game's), behind each mod's fault guard; the watch
// ends there, so Release followed by destruction still notifies only once. Told before the free,
// a mod forgets the frame while it is still valid.
//
// Bridge methods (game thread): frame.watch {frame, clear} (the release recorded as the event FRAME_RELEASED),
// frames.watched.
#include "host.h"
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#include "json.hpp"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/services.h"
#else
#include "mml/game/game_build.h"
#endif

using json = nlohmann::json;

namespace host {
namespace {

constexpr int kRefCount = sizeof(void *);

struct Watch { MmlMod *mod; MmlFrameGoneFn fn; void *user; };   // mod null, fn null: the bridge's (an event)
CRITICAL_SECTION g_lock;
bool g_lockMade;
std::unordered_map<void *, std::vector<Watch>> g_watch;
volatile LONG g_count;      // frames watched (read without the lock: the hooks' fast way out)
#ifndef MML_ENGINE_PORT
bool g_hooked;
#endif
std::string g_why = "not needed yet (nothing watched)";
unsigned g_told, g_faults;

#ifndef MML_ENGINE_PORT
using ReleaseFn = unsigned long(__stdcall *)(void *self);
ReleaseFn oFrameRelease, oMeshRelease;
using DestroyFn = void(__thiscall *)(void *self);
DestroyFn oFrameDestroy;
#endif

struct Lock {
    Lock() { EnterCriticalSection(&g_lock); }
    ~Lock() { LeaveCriticalSection(&g_lock); }
};

struct GoneCall { const Watch *w; void *frame; };
void CallGone(void *p) {
    auto *c = static_cast<GoneCall *>(p);
    c->w->fn(c->frame, c->w->user);
}

std::string Hex(const void *p) {
#ifdef MML_ENGINE_PORT
    return engine::hex(const_cast<void *>(p));
#else
    char b[16];
    snprintf(b, sizeof b, "0x%08X", static_cast<unsigned>(reinterpret_cast<uintptr_t>(p)));
    return b;
#endif
}

// the last reference going: the frame's watchers told (and forgotten) before LS3D frees it
void Going(void *self, bool destroying = false) {
    if (!g_count || !self) return;
    if (!destroying && *reinterpret_cast<volatile LONG *>(static_cast<uint8_t *>(self) + kRefCount) != 1) return;
    std::vector<Watch> ws;
    {
        Lock l;
        auto it = g_watch.find(self);
        if (it == g_watch.end()) return;
        ws = std::move(it->second);
        g_watch.erase(it);
        InterlockedExchange(&g_count, static_cast<LONG>(g_watch.size()));
    }
    for (const Watch &w : ws) {
        g_told++;
        if (!w.fn) {
            EventsRecord("FRAME_RELEASED", json({{"frame", Hex(self)}}).dump(-1, ' ', false, json::error_handler_t::replace));
            continue;
        }
        if (LoaderOwned(w.mod)) {
            w.fn(self, w.user);
            continue;
        }
        if (!ModAlive(w.mod)) continue;
        GoneCall c{&w, self};
        if (!ModCall(w.mod, CallGone, &c, "its frame watch")) g_faults++;
    }
}

#ifdef MML_ENGINE_PORT
bool Ensure(std::string *err) {
    if (EngineLifetimeReady()) return true;
    *err = "engine does not report frame and mesh lifetimes";
    return false;
}
#else
unsigned long __stdcall hkFrameRelease(void *self) {
    Going(self);
    return oFrameRelease(self);
}
unsigned long __stdcall hkMeshRelease(void *self) {
    Going(self);
    return oMeshRelease(self);
}
void __fastcall hkFrameDestroy(void *self, void *) {
    Going(self, true);
    oFrameDestroy(self);
}

bool Ensure(std::string *err) {
    if (g_hooked) return true;
    uintptr_t ls3d = ModuleBase("LS3DF.dll");
    if (!game::g_ls3d || !ls3d || !game::Ls3d().frameRelease || !game::Ls3d().meshRelease || !game::Ls3d().frameDestroy) {
        *err = g_why = "the frames' Release is not known for this build";
        return false;
    }
    std::string e;
    bool a = HookAdd(nullptr, ls3d + game::Ls3d().frameRelease, reinterpret_cast<void *>(&hkFrameRelease),
                     reinterpret_cast<void **>(&oFrameRelease), &e);
    bool b = a && HookAdd(nullptr, ls3d + game::Ls3d().meshRelease, reinterpret_cast<void *>(&hkMeshRelease),
                          reinterpret_cast<void **>(&oMeshRelease), &e);
    bool c = b && HookAdd(nullptr, ls3d + game::Ls3d().frameDestroy, reinterpret_cast<void *>(&hkFrameDestroy),
                          reinterpret_cast<void **>(&oFrameDestroy), &e);
    if (!c) {
        if (b) HookRemoveLink(nullptr, ls3d + game::Ls3d().meshRelease, reinterpret_cast<void *>(&hkMeshRelease));
        if (a) HookRemoveLink(nullptr, ls3d + game::Ls3d().frameRelease, reinterpret_cast<void *>(&hkFrameRelease));
        *err = g_why = "the frames' release/destruction not hooked: " + e;
        return false;
    }
    g_hooked = true;
    g_why = "hooked";
    return true;
}

#endif
bool Readable(const void *p) {
    MEMORY_BASIC_INFORMATION mi{};
    return p && VirtualQuery(p, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
}

} // namespace

#ifdef MML_ENGINE_PORT
void EngineLifetimeEnd(void *object) { Going(object, true); }
#endif
void FrameLifeInit() {
#ifdef MML_ENGINE_PORT
    if (EngineLifetimeReady()) g_why = "native callbacks";
#endif
    if (!g_lockMade) { InitializeCriticalSection(&g_lock); g_lockMade = true; }
}

int FrameWatch(MmlMod *mod, void *frame, MmlFrameGoneFn fn, void *user, bool bridge, std::string *err) {
    if (!g_lockMade) FrameLifeInit();
    if (!frame) { *err = "no frame"; return 0; }
    if (!fn && !bridge) {   // the mod's watch on this frame taken away
        Lock l;
        auto it = g_watch.find(frame);
        if (it != g_watch.end()) {
            auto &v = it->second;
            v.erase(std::remove_if(v.begin(), v.end(), [&](const Watch &w) { return w.mod == mod && w.fn; }), v.end());
            if (v.empty()) g_watch.erase(it);
        }
        InterlockedExchange(&g_count, static_cast<LONG>(g_watch.size()));
        return 1;
    }
    // The scene walker registers freshly enumerated, native LS3D objects.
    // Avoid two VirtualQuery calls per node on the first city walk.
    if (mod != kLoaderOwner && (!Readable(frame) || !Readable(static_cast<uint8_t *>(frame) + kRefCount))) {
        *err = "not a readable object";
        return 0;
    }
    if (!Ensure(err)) return 0;
    Lock l;
    auto &v = g_watch[frame];
    v.erase(std::remove_if(v.begin(), v.end(), [&](const Watch &w) { return bridge ? !w.fn : (w.mod == mod && w.fn); }), v.end());
    if (bridge) v.push_back({nullptr, nullptr, nullptr});
    else v.push_back({mod, fn, user});
    InterlockedExchange(&g_count, static_cast<LONG>(g_watch.size()));
    return 1;
}

void FrameLifeModGone(MmlMod *mod) {
    if (!g_lockMade) return;
    Lock l;
    for (auto it = g_watch.begin(); it != g_watch.end();) {
        auto &v = it->second;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const Watch &w) { return w.mod == mod && w.fn; }), v.end());
        it = v.empty() ? g_watch.erase(it) : std::next(it);
    }
    InterlockedExchange(&g_count, static_cast<LONG>(g_watch.size()));
}

bool FrameLifeMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "frame.watch" && method != "frames.watched") return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    try {
        if (method == "frames.watched") {
            json list = json::array();
            const auto limit = p.value("limit", UINT_MAX);
            const bool bridge = p.value("bridge", false);
            size_t total = 0;
            {
                Lock l;
                for (const auto &e : g_watch) {
                    if (bridge && std::none_of(e.second.begin(), e.second.end(), [](const Watch &w) { return !w.fn; })) continue;
                    if (++total > limit) continue;
                    json who = json::array();
                    for (const Watch &w : e.second) who.push_back(w.fn ? ModIdOf(w.mod) : "bridge");
                    list.push_back({{"frame", Hex(e.first)}, {"by", who}});
                }
            }
            *reply = dump({{"frames", list}, {"total", total}, {"release", g_why}, {"told", g_told}, {"faults", g_faults}});
            *ok = true;
            return true;
        }
        std::string f = p.value("frame", "");
        char *end = nullptr;
        auto raw = strtoull(f.c_str(), &end, 16);
        void *frame = reinterpret_cast<void *>(static_cast<uintptr_t>(raw));
        if (f.empty() || (end && *end) || raw > UINTPTR_MAX || !frame) { *reply = "frame.watch: frame: an address (\"0x...\")"; return true; }
        if (p.value("clear", false)) {
            Lock l;
            auto it = g_watch.find(frame);
            if (it != g_watch.end()) {
                auto &v = it->second;
                v.erase(std::remove_if(v.begin(), v.end(), [&](const Watch &w) { return !w.fn; }), v.end());
                if (v.empty()) g_watch.erase(it);
            }
            InterlockedExchange(&g_count, static_cast<LONG>(g_watch.size()));
            *reply = dump({{"frame", Hex(frame)}, {"watched", false}});
            *ok = true;
            return true;
        }
        std::string err;
        LONG refs = 0;
        if (raw > UINTPTR_MAX - kRefCount - sizeof(refs) || !Readable(frame) ||
            !Readable(static_cast<uint8_t *>(frame) + kRefCount) ||
            !MemRead(static_cast<uintptr_t>(raw) + kRefCount, &refs, sizeof(refs))) {
            *reply = "frame.watch: not a readable object";
            return true;
        }
        if (!FrameWatch(nullptr, frame, nullptr, nullptr, true, &err)) { *reply = "frame.watch: " + err; return true; }
        *reply = dump({{"frame", Hex(frame)}, {"watched", true}, {"refs", refs}});
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host
