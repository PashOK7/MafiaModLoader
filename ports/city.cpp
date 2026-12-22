// Hf1's cache_base_block. Keep the native range test and startup budget
// intact. Requested blocks join the current scene after camera resolution.
#include "city.h"
#include "scene.h"
#include "services.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace host {
namespace {
template<class T> struct Array {
    T *first, *last, *end;
    int count(size_t limit) const {
        auto a = reinterpret_cast<uintptr_t>(first), b = reinterpret_cast<uintptr_t>(last);
        auto c = reinterpret_cast<uintptr_t>(end);
        if ((!a && c) || a > b || b > c || (b-a) % sizeof(T) || (b-a) / sizeof(T) > limit) return -1;
        return static_cast<int>((b-a) / sizeof(T));
    }
};
struct Placement {
    uint16_t block, model, instance, pad;
    float position[3], rotation[4], scale[3];
    unsigned flags;
    bool visible;
    float visualScale[3];
};
struct Block {
    void *root;
    bool active;
    Array<void *> visuals;
    float x, z, radius, sides[16];
    Array<Placement> placements;
};
struct Copy { void *frame; bool active; };
struct ModelSet { void *source; Array<Copy> copies; };
struct Cache {
    Array<Block> blocks;
    Array<ModelSet> models;
    unsigned nextSet;
    bool open;
    unsigned timer;
};
struct Fade { void *visual; float value; };
static_assert(offsetof(Placement, visible) == 0x34 && sizeof(Placement) == 0x44);
static_assert(offsetof(Block, active) == 8 && offsetof(Block, visuals) == 0x10 &&
              offsetof(Block, x) == 0x28 && offsetof(Block, radius) == 0x30 &&
              offsetof(Block, placements) == 0x78 && sizeof(Block) == 0x90);
static_assert(sizeof(Copy) == 16 && sizeof(ModelSet) == 32 && sizeof(Fade) == 16 &&
              offsetof(Cache, models) == 0x18 && offsetof(Cache, open) == 0x34 && offsetof(Cache, timer) == 0x38);

using Toggle = void (*)(Cache *, unsigned);
Cache *city;
void **mission;
void *offSite;
Toggle activate, deactivate;
void (*updateBounds)(void *);
const float *lodQuality;
HMODULE texturesModule;
IDirect3DTexture9 *(__cdecl *retainTexture9)(IUnknown *);
struct Box {
    float lo[3]{}, hi[3]{}, radius{};
    bool applied{};
    bool touches(const Block &b) const {
        return b.x + b.radius >= lo[0] && b.x - b.radius <= hi[0] &&
               b.z + b.radius >= lo[2] && b.z - b.radius <= hi[2];
    }
};
std::unordered_map<MmlMod *, Box> requests;
uint64_t generation = 1;
bool failed = false;

int count() {
    return city && city->open && *mission ? city->blocks.count(4096) : 0;
}
bool needed(const Block &b) {
    for (const auto &[owner, box] : requests) if (box.applied && box.touches(b)) return true;
    return false;
}
void releaseBlock(Cache *cache, unsigned index) {
    // DeactivateBlock has one caller, the cache's outer-radius scan.
    if (cache == city && !requests.empty() && index < 4096 && int(index) < count() &&
        needed(cache->blocks.first[index])) return;
    deactivate(cache, index);
}
void rescan() {
    if (count() > 0) city->timer = 100;
}

bool bringIn(unsigned index) {
    auto *object = static_cast<unsigned char *>(*mission);
    if (!object) return false;
    auto &list = *reinterpret_cast<Array<Fade> *>(object + 0xc0);
    const int before = list.count(1000000);
    if (before < 0) return false;
    activate(city, index);
    if (*mission != object || list.count(1000000) < before) return false;
    // Finish only these new placements. Never shorten a script's outstanding fades.
    while (list.count(1000000) > before) {
        auto *visual = (--list.last)->visual;
        if (!visual) return false;
        auto **vt = *static_cast<void ***>(visual);
        reinterpret_cast<void (*)(void *, float)>(vt[0x108/8])(visual, 1.0f);
        reinterpret_cast<unsigned (*)(void *)>(vt[0])(visual);
    }
    return list.count(1000000) == before && city->blocks.first[index].active;
}

void *modelFrame(unsigned model, unsigned instance) {
    if (!city || !city->open || model >= 65535 || int(model) >= city->models.count(65535)) return nullptr;
    auto &copies = city->models.first[model].copies;
    if (instance >= 65535 || int(instance) >= copies.count(65535)) return nullptr;
    return copies.first[instance].frame;
}
bool roots(const Block &b, std::vector<void *> &frames) {
    if (b.root) frames.push_back(b.root);
    const int n = b.visuals.count(65536);
    if (n > 0) frames.insert(frames.end(), b.visuals.first, b.visuals.last);
    return n >= 0;
}
} // namespace

bool EngineCityBind(void *cache, void **current, void *enable, void *disable,
                    void *bounds, const float *quality) {
    if (city || !cache || !current || !enable || !disable) return false;
    city = static_cast<Cache *>(cache);
    mission = current;
    activate = reinterpret_cast<Toggle>(enable);
    offSite = disable;
    updateBounds = reinterpret_cast<decltype(updateBounds)>(bounds);
    lodQuality = quality;
    texturesModule = GetModuleHandleW(L"MmlD3D8.dll");
    if (texturesModule) retainTexture9 = reinterpret_cast<decltype(retainTexture9)>(
        GetProcAddress(texturesModule, "MmlRetainTexture9"));
    return true;
}
bool EngineCityReady() { return city && EngineViewsReady(); }
bool EngineBoundsReady() { return EngineCityReady() && updateBounds; }
bool EngineTextureIndexReady() {
    return EngineCityReady() && updateBounds && lodQuality && retainTexture9 && EngineGeometryReady() && EngineMeshesReady();
}

IDirect3DTexture9 *EngineRetainTexture(IUnknown *source) {
    if (!source || !retainTexture9) return nullptr;
    // The adapter cast is specific to its own D3D8 objects. A substituted
    // wrapper can still contribute via draw observation.
    MEMORY_BASIC_INFORMATION memory{};
    if (!VirtualQuery(*reinterpret_cast<void **>(source), &memory, sizeof memory) ||
        memory.AllocationBase != texturesModule) return nullptr;
    return retainTexture9(source);
}

float RenderNativeLodQuality() {
    float q = lodQuality ? *lodQuality : 0;
    return std::isfinite(q) && q > 0 ? q : 0;
}

bool ReadNativeVisualBounds(void *visual, float lo[3], float hi[3]) {
    if (!visual || !lo || !hi || !updateBounds) return false;
    auto *frame = static_cast<unsigned char *>(visual);
    return engine::attempt([&] {
        if (!(*reinterpret_cast<unsigned *>(frame + 0x21c) & 0x40000)) updateBounds(frame);
        std::memcpy(lo, frame + 0x1c8, sizeof(float) * 3);
        std::memcpy(hi, frame + 0x1d4, sizeof(float) * 3);
    });
}

bool SceneResidencySet(MmlMod *owner, const float lo[3], const float hi[3]) {
    if (!owner || GetCurrentThreadId() != MainThread() || !city || SceneCollecting()) return false;
    if (!lo && !hi) { SceneResidencyModGone(owner); return true; }
    if (!lo || !hi || !ModAlive(owner)) return false;
    Box b{};
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(lo[i]) || !std::isfinite(hi[i]) || lo[i] > hi[i] || hi[i]-lo[i] > 20000) return false;
        b.lo[i] = lo[i];
        b.hi[i] = hi[i];
    }
    if (!deactivate) {
        std::string error;
        if (!HookAdd(nullptr, reinterpret_cast<uintptr_t>(offSite), reinterpret_cast<void *>(&releaseBlock),
                     reinterpret_cast<void **>(&deactivate), &error)) {
            HWARN("city residency: %s", error.c_str());
            return false;
        }
    }
    auto it = requests.find(owner);
    if (it != requests.end()) {
        auto &old = it->second;
        if (!old.radius && !memcmp(old.lo, lo, sizeof old.lo) && !memcmp(old.hi, hi, sizeof old.hi)) return true;
        rescan();
    }
    requests[owner] = b;
    return true;
}
bool SceneResidencyCameraSet(MmlMod *owner, float radius) {
    if (!owner || GetCurrentThreadId() != MainThread() || !city || SceneCollecting()) return false;
    if (!radius) return SceneResidencySet(owner, nullptr, nullptr);
    if (!std::isfinite(radius) || radius < .1f || radius > 10000) return false;
    const auto it = requests.find(owner);
    if (it != requests.end() && it->second.radius == radius) return true;
    const float lo[] = {-radius, -radius, -radius}, hi[] = {radius, radius, radius};
    if (!SceneResidencySet(owner, lo, hi)) return false;
    requests[owner].radius = radius;
    requests[owner].applied = false;
    return true;
}
void EngineCityPrepare(void *scene) {
    if (requests.empty()) return;
    failed = true;
    engine::attempt([&] {
        MmlViewCamera camera{};
        const bool positioned = FrameCameraState(scene, &camera);
        for (auto &[owner, b] : requests) {
            b.applied = !b.radius || positioned;
            if (b.radius && b.applied) for (int k = 0; k < 3; ++k) {
                b.lo[k] = camera.world[12+k] - b.radius;
                b.hi[k] = camera.world[12+k] + b.radius;
                if (!std::isfinite(b.lo[k]) || !std::isfinite(b.hi[k])) b.applied = false;
            }
        }
        const int n = count();
        if (n < 0 || !*mission) return;
        for (int i = 0; i < n; ++i) {
            const Block &block = city->blocks.first[i];
            if (!block.active && needed(block) && !bringIn(i)) return;
        }
        failed = false;
    });
}
bool SceneResidencyState(MmlMod *owner, MmlSceneResidencyState *out) {
    if (!city || !owner || GetCurrentThreadId() != MainThread() || !out || out->size < sizeof *out) return false;
    MmlSceneResidencyState state{sizeof state};
    state.scene_generation = generation;
    state.owners = unsigned(requests.size());
    const auto request = requests.find(owner);
    const int n = count();
    if (n < 0) return false;
    state.blocks = n;
    for (int i = 0; i < n; ++i) {
        const auto &block = city->blocks.first[i];
        state.active += block.active;
        if (request != requests.end() && request->second.applied && request->second.touches(block)) {
            ++state.required;
            state.available += block.active;
        }
    }
    if (request != requests.end()) {
        const Box &b = request->second;
        state.requested = 1;
        std::copy_n(b.lo, 3, state.lo);
        std::copy_n(b.hi, 3, state.hi);
        state.ready = b.applied && *mission && !failed && state.required == state.available;
    }
    *out = state;
    return true;
}
void SceneResidencyModGone(MmlMod *owner) {
    if (requests.erase(owner)) rescan();
}
void SceneResidencySceneChanged() {
    if (TexturePrefetchWanted()) TexturePrefetchReset();
    if (!requests.empty()) { requests.clear(); rescan(); }
    failed = false;
    ++generation;
}

const void *TextureCityBlocks(std::vector<TextureCityBlock> &blocks) {
    blocks.clear();
    const int n = count();
    if (n <= 0) return nullptr;
    blocks.reserve(n);
    for (int i = 0; i < n; ++i) {
        auto &b = city->blocks.first[i];
        blocks.push_back({b.x, b.z, b.radius, b.active});
    }
    return city->blocks.first;
}
void TextureCityRoots(unsigned index, std::vector<void *> &frames) {
    if (index >= 4096 || int(index) >= count()) return;
    const Block &b = city->blocks.first[index];
    if (!b.active || !roots(b, frames)) return;
    const int n = b.placements.count(65536);
    for (int i = 0; i < n; ++i) {
        auto &p = b.placements.first[i];
        if (!p.visible) continue;
        if (void *f = modelFrame(p.model, p.instance)) frames.push_back(f);
    }
}
bool TextureCitySources(unsigned index, std::vector<void *> &frames, std::vector<TextureCityPlacement> &models) {
    if (index >= 4096 || int(index) >= count()) return false;
    const Block &b = city->blocks.first[index];
    const int n = b.placements.count(65536);
    if (n < 0 || !roots(b, frames)) return false;
    for (int i = 0; i < n; ++i) {
        const auto &p = b.placements.first[i];
        if (!p.visible || p.model == 0xffff) continue;
        TextureCityPlacement copy{p.model};
        std::copy_n(p.position, 3, copy.position);
        std::copy_n(p.rotation, 4, copy.rotation);
        std::copy_n(p.scale, 3, copy.scale);
        std::copy_n(p.visualScale, 3, copy.visual_scale);
        models.push_back(copy);
    }
    return true;
}
void *TextureCityModelTemplate(uint16_t model) { return modelFrame(model, 0); }
} // namespace host
