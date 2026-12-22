// Exercise the actual pose, copy and lighting decisions without adding test
// entry points to MmlEngine. The only vertex data belong to this fixture.
#include "../../host/skin.cpp"
#include <cstdio>
#include <cstdlib>

namespace host {
bool collecting = false;
bool SceneCollecting() { return collecting; }
bool ModAlive(const MmlMod *) { return true; }
bool EngineLifetimeReady() { return true; }
bool EngineGroupsReady() { return true; }

// Fail immediately if a supposedly CPU-only fixture touches the game or device.
const std::string &MmlDir() { std::abort(); }
FILE *FileOpen(const std::string &, const char *) { std::abort(); }
bool MakeDir(const std::string &) { std::abort(); }
void Log(MmlLogLevel, const char *, const char *, ...) { std::abort(); }
uintptr_t ParseAddress(const std::string &) { std::abort(); }
bool HookAdd(MmlMod *, uintptr_t, void *, void **, std::string *) { std::abort(); }
bool HookRemoveLink(MmlMod *, uintptr_t, void *) { std::abort(); }
const char *ModIdOf(const MmlMod *) { std::abort(); }
int64_t FilesRead(const char *, void *, size_t, int) { std::abort(); }
int ModelFile(void *, std::string *) { std::abort(); }
bool ModelSkin(const char *, const char *, std::vector<ModelSkinLod> *, std::string *, std::string *) { std::abort(); }
bool GeomEnsureHooks(std::string *) { std::abort(); }
bool GeomEnsureDip(std::string *) { std::abort(); }
void MikkTangents(uint32_t, const float *, int, const float *, int, const float *, int, const uint32_t *, uint32_t, float *) { std::abort(); }
void *RenderDevice(int) { std::abort(); }
bool MotionWanted() { std::abort(); }
void MirrorUse(bool) { std::abort(); }
void MirrorConstants(IDirect3DDevice9 *, bool, UINT, const float *, UINT, const uint32_t *) { std::abort(); }

namespace {
unsigned copies, lights;
bool readable;
float vertex[8]{1, 2, 3, 0, 0, 1, 0, 0};
uint8_t *lock(void *, unsigned, unsigned) {
    return readable ? reinterpret_cast<uint8_t *>(vertex) : nullptr;
}
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int exercise() {
    alignas(16) uint8_t mesh[0x300]{}, data[0x60]{}, level[0x60]{}, rec[0x80]{}, buffer[0x80]{};
    F<void *>(mesh, kSmMesh) = data;
    F<void *>(data, kMeshLevels) = level;
    F<void *>(mesh, kSmLods) = rec;
    F<void *>(mesh, kSmBones) = mesh;
    F<void *>(level, kLevelVb) = buffer;
    F<void *>(rec, kLodCache) = buffer;
    F<int>(buffer, 0x1c) = sizeof(vertex);
    F<uint32_t>(mesh, kVisualType) = kSingleMorph;
    F<uint8_t>(mesh, kSmMorph) = 1;
    F<uint32_t>(mesh, kSmStamp) = 3;
    F<uint32_t>(rec, kLodStamp) = 2;
    F<int>(rec, kLodLight) = 8;
    native.lockVertices = lock;
    oVbPos0 = [](void *, uint8_t *, int, int) { ++copies; };
    oLighting = [](void *, int, void *, void *, int, void *, void *, uint32_t, uint32_t, void *) {
        ++lights;
        return 42u;
    };
    g_gpuBridge = g_gpuChecked = true;
    Vis &v = g_vis[mesh];
    v.gpu.push_back(std::make_unique<GpuLod>());
    GpuLod &g = *v.gpu.front();
    g.compatible = true;
    g.own = std::make_shared<Lod>();
    g.own->bones.resize(1);
    g.joints.push_back(nullptr);
    g.L = g.own.get();
    g.verts = 1;

    // A compatible LOD cannot suppress CPU work until a complete pose exists.
    CHECK(!GpuUpdateLod(mesh, v, 0));
    CHECK(!SkinGpuDrawsLod(mesh, 0));
    CHECK(F<uint32_t>(rec, kLodStamp) == 2 && F<int>(rec, kLodLight) == 8);
    hkVbPos0(mesh, nullptr, 0, 0);
    CHECK(copies == 1);
    CHECK(hkLighting(nullptr, 0, nullptr, nullptr, 0, mesh, nullptr, 0, 0, rec) == 42 && lights == 1);

    readable = true;
    CHECK(GpuUpdateLod(mesh, v, 0) && SkinGpuDrawsLod(mesh, 0));
    CHECK(F<uint32_t>(rec, kLodStamp) == 3 && g.rest.size() == 6 && g.rest[0] == 1);
    hkVbPos0(mesh, nullptr, 0, 0);
    CHECK(copies == 1);
    // Even a cached LOD must not skip the stock path without a requester.
    g_gpuBridge = false;
    hkVbPos0(mesh, nullptr, 0, 0);
    CHECK(copies == 2);
    CHECK(hkLighting(nullptr, 0, nullptr, nullptr, 0, mesh, nullptr, 0, 0, rec) == 42 && lights == 2);
    g_gpuBridge = true;
    collecting = true;
    CHECK(!SkinGpuDrawsLod(mesh, 0));
    collecting = false;

    // A previous pose is not valid for a morph whose new vertices failed to lock.
    readable = false;
    F<uint32_t>(mesh, kSmStamp) = 4;
    CHECK(!GpuUpdateLod(mesh, v, 0) && !SkinGpuDrawsLod(mesh, 0));
    CHECK(F<uint32_t>(rec, kLodStamp) == 3);
    hkVbPos0(mesh, nullptr, 0, 0);
    CHECK(copies == 3);
    readable = true;
    F<uint8_t>(mesh, kSmMorph) = 0;
    F<int>(buffer, 0x1c) = 12;
    CHECK(!GpuUpdateLod(mesh, v, 0) && !SkinGpuDrawsLod(mesh, 0));
    F<int>(buffer, 0x1c) = sizeof(vertex);
    vertex[0] = 9;
    CHECK(GpuUpdateLod(mesh, v, 0) && SkinGpuDrawsLod(mesh, 0) && g.rest[0] == 9);
    F<void *>(rec, kLodCache) = nullptr;
    CHECK(!GpuUpdateLod(mesh, v, 0) && !SkinGpuDrawsLod(mesh, 0));
    SkinMissionClose();
    CHECK(g_vis.empty());
    return 0;
}
} // namespace
} // namespace host

int main() { return host::exercise(); }
