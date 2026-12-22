// The meshes the game draws (mml.h scene_focus, scene_pieces, actor_meshes; docs/MODDING.md "The meshes the game
// draws"), read from LS3D's own vertex and index buffers: every visual the game has loaded, its triangles as it holds
// them, without files or names to match.
//
// The scene: its frames walked a little each frame (the city's 27 000 take 5 to 10 ms at once: that made the game
// hitch in mafia-ragdoll), the last complete walk kept; every 0.25 s the visuals of a plain or lightmapped object
// (`OBJ_`, `LMAP` at the visual's +0x1D4) whose bounding sphere (+0x19C, its radius +0x1A8) touches a box a mod or
// the bridge asked for, shown (each frame above it on), not a part of an actor near it, are the pieces. A mesh is
// read once (the meshes are shared by the instances of a model) within a time budget a scan (3 ms; 200 ms at the
// first scan of a mission), the rest at the next scans. Its vertices are in its frame's space as a rule, but some
// (the terrain, large lightmapped pieces) hold the world's or their parent's: the space that puts the mesh where the
// engine's own bounding sphere says the visual is wins (mafia-ragdoll's scenery.cpp, the reference of this file).
//
// LS3D's mesh (both builds): the visual +0x1E0 its mesh; mesh +0x08 the LODs' count, +0x0C LOD 0; LOD +0x08 the
// vertices, +0x0C the vertex buffer (game_build.h vbFvf, vbStride, vbD3d: its FVF, stride, IDirect3DVertexBuffer8),
// +0x14 its first vertex, +0x18 the face groups' count, +0x1C the first face group; a face group +0x04 its material
// (+0x08 the .4ds flags), +0x08 its faces, +0x0C the next, +0x14 IDirect3DIndexBuffer8, +0x18 its first index. The
// buffers are locked read-only through their Direct3D 8 vtables (Lock 11, Unlock 12, GetDesc 13): a wrapper's
// (dxwrapper's) objects answer them as Direct3D 8's.
//
// A box is ready (scene_ready) once a scan that left nothing for later (no mesh deferred by its budget), over a
// complete walk of the scene, had a focus of the mod's holding it, and its focus holds it still (the pieces that
// touch a focus are kept): a body put there finds every visual of it among the pieces (mafia-ragdoll's scenery
// Covers: a body dropped before the street was there fell through it).
//
// Bridge methods: scene.focus, scene.pieces, actor.meshes.
#include "host.h"
#include <windows.h>
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "json.hpp"
#include "mesh_layout.h"

using json = nlohmann::json;

namespace host {
#ifdef MML_ENGINE_PORT
bool EngineMeshesReady() {
    const auto &w = engine::world;
    return EngineLifetimeReady() && EngineZonesReady() && w.geometry && w.geometry->size >= sizeof *w.geometry &&
           w.geometry->boundRadius == w.geometry->boundCentre + sizeof(float) * 3 && w.frames &&
           w.frames->size >= sizeof *w.frames && w.frames->access && w.frames->children;
}
#endif
namespace {

constexpr uint32_t kTypeObject = 0x5F4A424F /*OBJ_*/, kTypeLightmapped = 0x50414D4C /*LMAP*/;
// I3D_object::m_RenderFGroup (1.0: ls3d+37940, 1.2: ls3d+39280) selects identity for this bit.
constexpr uint8_t kObjectWorldVertices = 0x40;
constexpr uint64_t kScanEveryMs = 250;
constexpr unsigned kKeepScans = 120;   // a mesh no piece used for 30 s goes

double NowMs() {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
}

// ---- a mesh read from its buffers
struct MeshData {
    std::vector<float> pos, nrm;
    std::vector<uint32_t> idx, mat;
    bool ok = false;
    std::string err;
    uint32_t nv = 0, first = 0;   // what the LOD said when it was read (another mesh at a reused address differs)
    unsigned used = 0;
};
std::unordered_map<const void *, MeshData> g_meshes;
#ifdef MML_ENGINE_PORT
// Drop the address on release, retain the borrowed arrays until the next frame.
std::vector<MeshData> g_retired;
void MeshGone(void *p, void *) {
    auto entry = g_meshes.extract(p);
    if (!entry.empty()) g_retired.emplace_back(std::move(entry.mapped()));
}
#endif

template <class T> T At(const void *p, int off) { return *reinterpret_cast<const T *>(static_cast<const uint8_t *>(p) + off); }
#ifdef MML_ENGINE_PORT
void *Parent(void *f) { return engine::world.parent(f); }
const float *VisualWorld(void *f) { return engine::world.matrix(f); }
unsigned FrameKind(void *f) {
    MmlEngineFrame view{};
    return engine::world.frames->access(f, &view) ? view.type : 0;
}
unsigned FrameBits(void *f) {
    MmlEngineFrame view{};
    return engine::world.frames->access(f, &view) && view.flags ? *view.flags : 0;
}
int __stdcall Child(void *frame, void *ctx) {
    if (frame) static_cast<std::vector<void *> *>(ctx)->push_back(frame);
    return 1; // one level, the host owns the incremental depth-first walk
}
void Children(void *frame, std::vector<void *> *out) { engine::world.frames->children(frame, Child, out); }
#else
void *Parent(void *f) { return At<void *>(f, game::kFrameParent); }
const float *VisualWorld(void *f) { return game::WorldMatrix(f); }
unsigned FrameKind(void *f) { return At<unsigned>(f, game::kFrameType); }
unsigned FrameBits(void *f) { return At<unsigned>(f, game::kFrameFlags); }
void Children(void *frame, std::vector<void *> *out) { game::EnumFrames(frame, out); }
#endif
void *Vt(void *obj, int slot) { return (*reinterpret_cast<void ***>(obj))[slot]; }

using LockFn = HRESULT(__stdcall *)(void *self, UINT offset, UINT size, BYTE **data, DWORD flags);
using UnlockFn = HRESULT(__stdcall *)(void *self);
using VbDescFn = HRESULT(__stdcall *)(void *self, D3DVERTEXBUFFER_DESC *d);
using IbDescFn = HRESULT(__stdcall *)(void *self, D3DINDEXBUFFER_DESC *d);

bool ReadVb(void *vb, uint32_t offset, uint32_t size, std::vector<uint8_t> *out) {
    D3DVERTEXBUFFER_DESC d{};
    if (FAILED(reinterpret_cast<VbDescFn>(Vt(vb, 13))(vb, &d)) || static_cast<uint64_t>(offset) + size > d.Size) return false;
    BYTE *p = nullptr;
    if (FAILED(reinterpret_cast<LockFn>(Vt(vb, 11))(vb, offset, size, &p, D3DLOCK_READONLY)) || !p) return false;
    out->assign(p, p + size);
    reinterpret_cast<UnlockFn>(Vt(vb, 12))(vb);
    return true;
}
bool ReadIb(void *ib, uint32_t first, uint32_t count, std::vector<uint32_t> *out) {
    D3DINDEXBUFFER_DESC d{};
    if (FAILED(reinterpret_cast<IbDescFn>(Vt(ib, 13))(ib, &d))) return false;
    if (d.Format != D3DFMT_INDEX16 && d.Format != D3DFMT_INDEX32) return false;
    uint32_t isz = d.Format == D3DFMT_INDEX32 ? 4 : 2;
    if ((static_cast<uint64_t>(first) + count) * isz > d.Size) return false;
    BYTE *p = nullptr;
    if (FAILED(reinterpret_cast<LockFn>(Vt(ib, 11))(ib, first * isz, count * isz, &p, D3DLOCK_READONLY)) || !p) return false;
    out->resize(count);
    for (uint32_t i = 0; i < count; i++)
        (*out)[i] = isz == 4 ? reinterpret_cast<const uint32_t *>(p)[i] : reinterpret_cast<const uint16_t *>(p)[i];
    reinterpret_cast<UnlockFn>(Vt(ib, 12))(ib);
    return true;
}

bool ReadMesh(const void *mesh, MeshData *out) {
    if (!At<uint32_t>(mesh, MeshLayout().meshLods)) { out->err = "no LOD"; return false; }
    const void *lod = At<const void *>(mesh, MeshLayout().meshLod0);
    if (!lod) { out->err = "no LOD 0"; return false; }
    uint32_t nv = At<uint32_t>(lod, MeshLayout().lodVerts), first = At<uint32_t>(lod, MeshLayout().lodFirstVert);
    void *vbw = At<void *>(lod, MeshLayout().lodVb);
    if (!vbw || !nv) { out->err = "no vertices"; return false; }
    const auto &l = MeshLayout();
    uint32_t fvf = At<uint32_t>(vbw, l.vbFvf), stride = At<uint32_t>(vbw, l.vbStride);
    if ((fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZ || stride < 12) { out->err = "a vertex format of its own"; return false; }
    bool normals = (fvf & D3DFVF_NORMAL) != 0 && stride >= 24;   // (XYZ then NORMAL: the normal at +12)
    void *vb = At<void *>(vbw, l.vbD3d);
    std::vector<uint8_t> v;
    if (!vb || static_cast<uint64_t>(first) + nv > UINT_MAX / stride || !ReadVb(vb, first * stride, nv * stride, &v)) { out->err = "its vertex buffer could not be read"; return false; }
    out->pos.resize(nv * 3);
    if (normals) out->nrm.resize(nv * 3);
    for (uint32_t i = 0; i < nv; i++) {
        const float *f = reinterpret_cast<const float *>(&v[static_cast<size_t>(i) * stride]);
        memcpy(&out->pos[i * 3], f, 12);
        if (normals) memcpy(&out->nrm[i * 3], f + 3, 12);
    }
    uint32_t ng = At<uint32_t>(lod, MeshLayout().lodGroups);
    const void *fg = At<const void *>(lod, MeshLayout().lodFirstGroup);
    std::vector<uint32_t> ind;
    for (uint32_t g = 0; g < ng && fg; g++, fg = At<const void *>(fg, MeshLayout().groupNext)) {
        void *ib = At<void *>(fg, MeshLayout().groupD3dIb);
        uint32_t faces = At<uint32_t>(fg, MeshLayout().groupFaces), start = At<uint32_t>(fg, MeshLayout().groupFirstIndex);
        if (!ib || !faces) continue;
        if (faces > UINT_MAX / 3 || !ReadIb(ib, start, faces * 3, &ind)) { out->err = "an index buffer could not be read"; return false; }
        const void *m = At<const void *>(fg, MeshLayout().groupMat);
        uint32_t flags = m ? At<uint32_t>(m, MeshLayout().materialFlags) : 0;
        for (uint32_t t = 0; t < faces; t++) {
            const uint32_t *x = &ind[t * 3];
            if (x[0] >= nv || x[1] >= nv || x[2] >= nv) { out->err = "an index past its vertices"; return false; }
            out->idx.insert(out->idx.end(), x, x + 3);
            out->mat.push_back(flags);
        }
    }
    if (out->idx.empty()) { out->err = "no faces"; return false; }
    return true;
}

bool SafeReadMesh(const void *mesh, MeshData *out) {
    __try { return ReadMesh(mesh, out); } __except (EXCEPTION_EXECUTE_HANDLER) { out->err = "reading it faulted"; return false; }
}

unsigned g_scans;

const MeshData *MeshFor(const void *mesh) {
    const void *lod = At<uint32_t>(mesh, MeshLayout().meshLods) ? At<const void *>(mesh, MeshLayout().meshLod0) : nullptr;
    uint32_t nv = lod ? At<uint32_t>(lod, MeshLayout().lodVerts) : 0, first = lod ? At<uint32_t>(lod, MeshLayout().lodFirstVert) : 0;
    auto it = g_meshes.find(mesh);
    if (it != g_meshes.end() && it->second.nv == nv && it->second.first == first) { it->second.used = g_scans; return &it->second; }
#ifdef MML_ENGINE_PORT
    // Identical counts and base indices do not identify a reallocated mesh.
    if (it == g_meshes.end()) {
        std::string err;
        if (!FrameWatch(kLoaderOwner, const_cast<void *>(mesh), MeshGone, nullptr, false, &err)) {
            static const MeshData unavailable{};
            return &unavailable;
        }
    }
#endif
#ifdef MML_ENGINE_PORT
    if (it != g_meshes.end()) g_retired.emplace_back(std::move(it->second));
#endif
    MeshData &d = g_meshes[mesh];
    d = MeshData{};
    d.nv = nv;
    d.first = first;
    d.used = g_scans;
    d.ok = SafeReadMesh(mesh, &d);
    return &d;
}

// ---- where a mesh's vertices are: its frame's space (0), the world's (1), its parent's (2)
void Identity(float *m) { memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1; }
bool SpaceOf(void *visual, const MeshData &md, int *space, float out[16]) {
    const float *bc = reinterpret_cast<const float *>(static_cast<const uint8_t *>(visual) + MeshLayout().boundCentre);
    float br = At<float>(visual, MeshLayout().boundRadius);
    if (!(br >= 0)) return false;
    float best = 1e30f;
    *space = -1;
    for (int cand = 0; cand < 3; cand++) {
        float m[16];
        if (cand == 0) memcpy(m, VisualWorld(visual), 64);
        else if (cand == 1) Identity(m);
        else {
            void *parent = Parent(visual);
            if (!parent) break;
            memcpy(m, VisualWorld(parent), 64);
        }
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i + 2 < md.pos.size(); i += 3) {
            const float *p = &md.pos[i];
            for (int k = 0; k < 3; k++) {
                float x = p[0] * m[k] + p[1] * m[4 + k] + p[2] * m[8 + k] + m[12 + k];
                lo[k] = std::min(lo[k], x);
                hi[k] = std::max(hi[k], x);
            }
        }
        float cc[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
        float off = std::sqrt((cc[0] - bc[0]) * (cc[0] - bc[0]) + (cc[1] - bc[1]) * (cc[1] - bc[1]) + (cc[2] - bc[2]) * (cc[2] - bc[2]));
        float half = std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2])) / 2;
        if (off <= br + 0.25f && half <= br * 1.05f + 0.25f && off < best - 0.01f) {
            best = off;
            *space = cand;
            memcpy(out, m, 64);
        }
    }
    return *space >= 0;
}
void MatrixOf(void *visual, int space, float out[16]) {
    if (space == 1) { Identity(out); return; }
    void *f = space == 2 ? Parent(visual) : visual;
    memcpy(out, VisualWorld(f), 64);
}

// ---- the scene's frames, walked a little each frame
struct FrameRef { void *frame; uint64_t lifetime; };
std::vector<FrameRef> g_walked, g_next, g_stack;
std::unordered_map<void *, uint64_t> g_frameLives;
uint64_t g_nextLifetime;
bool g_watchFailed;
bool g_walking;
unsigned g_walks;
double g_walkMs, g_lastWalkMs;

void FrameGone(void *frame, void *);
FrameRef TrackFrame(void *frame) {
    auto found = g_frameLives.find(frame);
    if (found != g_frameLives.end()) return {frame, found->second};
    std::string err;
    if (!FrameWatch(kLoaderOwner, frame, FrameGone, nullptr, false, &err)) {
        g_watchFailed = true;
        return {frame, 0};
    }
    const uint64_t lifetime = ++g_nextLifetime;
    g_frameLives.emplace(frame, lifetime);
    return {frame, lifetime};
}
bool LiveFrame(const FrameRef &ref) {
    auto found = g_frameLives.find(ref.frame);
    return found != g_frameLives.end() && found->second == ref.lifetime;
}

void *SceneRoot() {
#ifdef MML_ENGINE_PORT
    void *top = ActorFrame(engine::player());
#else
    void *pl = game::Player();
    void *top = pl ? At<void *>(pl, game::kActorFrame) : nullptr;
#endif
    while (top && Parent(top)) top = Parent(top);
    return top;
}
std::vector<void *> g_kids;
void WalkSteps(double until, bool *finished) {
    while (!g_stack.empty()) {
        if (NowMs() > until) { *finished = false; return; }
        for (int i = 0; i < 64 && !g_stack.empty(); i++) {
            const FrameRef ref = g_stack.back();
            g_stack.pop_back();
            if (!LiveFrame(ref)) continue;
            void *f = ref.frame;
            g_next.push_back(ref);
            g_kids.clear();
            Children(f, &g_kids);
            for (size_t k = g_kids.size(); k-- > 0;) g_stack.push_back(TrackFrame(g_kids[k]));
        }
    }
    *finished = true;
}
bool WalkStep(double until, bool *finished) {
    __try { WalkSteps(until, finished); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void Walk(double budgetMs) {
    double t0 = NowMs();
    if (!g_walking) {
        void *root = SceneRoot();
        if (!root) return;
        g_watchFailed = false;
        g_next.clear();
        g_stack.clear();
        std::vector<void *> kids;
        Children(root, &kids);
        for (size_t k = kids.size(); k-- > 0;) g_stack.push_back(TrackFrame(kids[k]));
        g_walking = true;
        g_walkMs = 0;
    }
    bool finished = false;
    if (!WalkStep(t0 + budgetMs, &finished)) { g_walking = false; return; }   // (a frame went under the walk)
    g_walkMs += NowMs() - t0;
    if (!finished) return;
    g_walked.swap(g_next);
    g_walking = false;
    g_walks++;
    g_lastWalkMs = g_walkMs;
}

// ---- the pieces
struct Focus { V3 lo, hi; };
std::map<MmlMod *, Focus> g_focus;   // (null: the bridge's)
std::map<MmlMod *, Focus> g_ready;   // each mod's focus at the last scan that left nothing for later
struct Piece {
    const void *mesh = nullptr;
    int space = 0;
    float world[16];
    uint32_t version = 1;
    double movedAt = -1e9;
    unsigned seen = 0;
    uintptr_t vtable = 0;
};
std::unordered_map<void *, Piece> g_pieces;
std::unordered_map<void *, Piece> g_actorLitPieces;
// A failed placement is a result too. Retry it when the inputs to SpaceOf change.
struct PlacementInput {
    const void *mesh = nullptr, *parent = nullptr;
    uint32_t nv = 0, first = 0;
    float bounds[4] = {}, world[16] = {}, parentWorld[16] = {};
    bool operator==(const PlacementInput &other) const {
        return mesh == other.mesh && parent == other.parent && nv == other.nv && first == other.first &&
            std::memcmp(bounds, other.bounds, sizeof bounds) == 0 &&
            std::memcmp(world, other.world, sizeof world) == 0 &&
            std::memcmp(parentWorld, other.parentWorld, sizeof parentWorld) == 0;
    }
};
struct RejectedPlacement { PlacementInput input; unsigned seen; };
std::unordered_map<void *, RejectedPlacement> g_rejectedPlacement;
std::vector<void *> g_newPieces;
size_t g_newPieceStart;

PlacementInput PlacementOf(void *visual, const void *mesh) {
    PlacementInput input;
    input.mesh = mesh;
    const auto *lod = At<uint32_t>(mesh, MeshLayout().meshLods) ? At<const void *>(mesh, MeshLayout().meshLod0) : nullptr;
    if (lod) {
        input.nv = At<uint32_t>(lod, MeshLayout().lodVerts);
        input.first = At<uint32_t>(lod, MeshLayout().lodFirstVert);
    }
    std::memcpy(input.bounds, static_cast<const uint8_t *>(visual) + MeshLayout().boundCentre, sizeof input.bounds);
    std::memcpy(input.world, VisualWorld(visual), sizeof input.world);
    input.parent = Parent(visual);
    if (input.parent) std::memcpy(input.parentWorld, VisualWorld(const_cast<void *>(input.parent)), sizeof input.parentWorld);
    return input;
}
uint64_t g_nextScan;
bool g_first = true;
unsigned g_deferred, g_unreadable, g_misplaced, g_hidden, g_ofActors;
std::string g_lastErr;
double g_scanMs;
std::map<uint32_t, unsigned> g_types;   // the visuals in the boxes by their kind (the scan's diagnostics)

void ForgetPose(void *visual);
void FrameGone(void *frame, void *) {
    ForgetPose(frame);
    g_frameLives.erase(frame);
    // A reused address gets another lifetime when next discovered. Cached native transforms belong
    // to the destroyed object, even when its replacement has the same mesh and vtable.
    if (g_pieces.erase(frame)) g_ready.clear();
    g_actorLitPieces.erase(frame);
    g_rejectedPlacement.erase(frame);
}

bool Touches(const float *c, float r, const Focus &f) {
    for (int k = 0; k < 3; k++) {
        float lo = (&f.lo.x)[k] - 2, hi = (&f.hi.x)[k] + 2;
        if (c[k] + r < lo || c[k] - r > hi) return false;
    }
    return true;
}

void Scan() {
    const double t0 = NowMs(), budget = g_first ? 200.0 : 3.0;
    g_scans++;
    g_deferred = g_unreadable = g_misplaced = g_hidden = g_ofActors = 0;
    // the actors near the boxes: their models' frames are not the scene's
    std::unordered_set<void *> roots;
    for (auto &kv : g_focus) {
        V3 mid = (kv.second.lo + kv.second.hi) * 0.5f;
        float at[3] = {mid.x, mid.y, mid.z};
        void *nearby[256];
        int n = WorldNear(at, Len(kv.second.hi - mid) + 10.0f, 0, nearby, 256);
        for (int i = 0; i < n && i < 256; i++) if (void *m = ActorFrame(nearby[i])) roots.insert(m);
    }
    g_types.clear();
    g_newPieces.clear();
    for (const FrameRef &ref : g_walked) {
        if (!LiveFrame(ref)) continue;
        void *f = ref.frame;
        if (FrameKind(f) != 1) continue;
        uint32_t type = At<uint32_t>(f, MeshLayout().visualType);
        const float *bc = reinterpret_cast<const float *>(static_cast<const uint8_t *>(f) + MeshLayout().boundCentre);
        float br = At<float>(f, MeshLayout().boundRadius);
        bool in = false;
        for (auto &kv : g_focus) in = in || Touches(bc, br, kv.second);
        if (!in || !(br >= 0)) continue;
        g_types[type]++;
        if (type != kTypeObject && type != kTypeLightmapped) continue;
        bool hidden = false, actor = false;
        for (void *a = f; a; a = Parent(a)) {
            if (!(FrameBits(a) & 1u)) hidden = true;
            if (roots.count(a)) actor = true;
        }
        if (hidden) { g_hidden++; continue; }
        if (actor) { g_ofActors++; continue; }
        const void *mesh = At<const void *>(f, MeshLayout().visualMesh);
        if (!mesh) continue;
        auto known = g_pieces.find(f);
        bool fresh = known == g_pieces.end() || known->second.mesh != mesh;
        if (fresh) {
            auto rejected = g_rejectedPlacement.find(f);
            if (rejected != g_rejectedPlacement.end()) {
                if (rejected->second.input == PlacementOf(f, mesh)) {
                    rejected->second.seen = g_scans;
                    g_misplaced++;
                    continue;
                }
                g_rejectedPlacement.erase(rejected);
            }
            g_newPieces.push_back(f);
            continue;
        }
        const MeshData *md = MeshFor(mesh);
        if (!md->ok) { g_unreadable++; g_lastErr = md->err; continue; }
        Piece &p = known->second;
        float m[16];
        MatrixOf(f, p.space, m);
        bool moved = false;
        for (int i = 0; i < 16 && !moved; i++) moved = std::fabs(m[i] - p.world[i]) > (i >= 12 ? 1e-3f : 1e-4f);
        if (moved) { memcpy(p.world, m, 64); p.version++; p.movedAt = NowMs(); }
        p.seen = g_scans;
    }
    // Walking and updating the known pieces can consume the whole frame budget. Give imports
    // their own budget and advance the cursor even when the current imports cannot be placed.
    const double importStart = NowMs();
    const size_t count = g_newPieces.size();
    if (count) g_newPieceStart %= count;
    size_t processed = 0;
    for (; processed < count; ++processed) {
        if (processed && NowMs() - importStart > budget) break;
        void *f = g_newPieces[(g_newPieceStart + processed) % count];
        const void *mesh = At<const void *>(f, MeshLayout().visualMesh);
        const MeshData *md = MeshFor(mesh);
        if (!md->ok) { g_unreadable++; g_lastErr = md->err; continue; }
        int space;
        float world[16];
        if (!SpaceOf(f, *md, &space, world)) {
            g_rejectedPlacement[f] = {PlacementOf(f, mesh), g_scans};
            g_misplaced++;
            continue;
        }
        Piece &piece = g_pieces[f];
        piece.mesh = mesh;
        piece.space = space;
        std::memcpy(piece.world, world, sizeof world);
        piece.version++;
        piece.vtable = At<uintptr_t>(f, 0);
        piece.seen = g_scans;
    }
    if (count) g_newPieceStart = (g_newPieceStart + processed) % count;
    g_deferred = static_cast<unsigned>(count - processed);
    for (auto it = g_rejectedPlacement.begin(); it != g_rejectedPlacement.end();)
        it = it->second.seen == g_scans ? std::next(it) : g_rejectedPlacement.erase(it);
    for (auto it = g_pieces.begin(); it != g_pieces.end();) it = it->second.seen == g_scans ? std::next(it) : g_pieces.erase(it);
    if (g_scans % 40 == 0)
        for (auto it = g_meshes.begin(); it != g_meshes.end();) it = it->second.used + kKeepScans >= g_scans ? std::next(it) : g_meshes.erase(it);
    if (!g_deferred && g_walks) g_ready = g_focus;   // (everything of the walked scene in the boxes is a piece)
    if (g_first) HLOG("scene meshes: %zu pieces at the first scan (%u hidden, %u of actors, %u unreadable, %u out of place)", g_pieces.size(),
                      g_hidden, g_ofActors, g_unreadable, g_misplaced);
    g_first = false;
    g_scanMs = NowMs() - t0;
}
bool SafeScan() {
    __try { Scan(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void Fill(void *visual, const Piece &p, const MeshData &md, MmlMeshPiece *o) {
    o->visual = visual;
    memcpy(o->world, p.world, 64);
    o->pos = md.pos.data();
    o->normal = md.nrm.empty() ? nullptr : md.nrm.data();
    o->vertices = static_cast<int>(md.pos.size() / 3);
    o->index = md.idx.data();
    o->material = md.mat.data();
    o->triangles = static_cast<int>(md.idx.size() / 3);
    o->version = p.version;
    o->moving = NowMs() - p.movedAt < 1000.0 ? 1 : 0;
}

// Topology belongs to the mesh. The pose belongs to the visual, including
// when two different people share exactly the same mesh and animation.
struct PosedMesh {
    std::vector<float> positions, normals;
    Piece piece;
    uint64_t borrowed = 0;
};
std::unordered_map<void *, PosedMesh> g_poses;
std::vector<PosedMesh> g_heldPoses;
uint64_t g_poseFrame = 1;

void ForgetPose(void *visual) {
    auto entry = g_poses.extract(visual);
    if (!entry.empty() && entry.mapped().borrowed == g_poseFrame)
        g_heldPoses.emplace_back(std::move(entry.mapped()));
}
struct PositionNormal { float pos[3], normal[3]; };
static_assert(sizeof(PositionNormal) == 24);
using VertexPosFn = const PositionNormal *(__stdcall *)(void *, int);

bool Posed(void *visual, const void *mesh, const MeshData &md, MmlMeshPiece *out) {
#ifdef MML_ENGINE_PORT
    if (!EngineGroupsReady() || !EngineGroups().vertexPos) return false;
    const unsigned slot = EngineGroups().vertexPos / sizeof(void *);
#else
    if (SkinGpuDrawsLod(visual, 0)) return false;
    const unsigned slot = game::SingleMeshPositionSlot();
#endif
    // LS3D moves dirty joints, includes the trailing rigid vertices and
    // keeps the lock in its own buffer manager. A proxy uses its source.
    void *source = visual;
    for (unsigned i = 0; At<uint32_t>(source, MeshLayout().objectFlags) & 0x10000u; ++i) {
        if (i == 8) return false;
#ifdef MML_ENGINE_PORT
        source = At<void *>(source, EngineGroups().visualData);
#else
        source = At<void *>(source, 8);
#endif
        if (!source || At<void *>(source, MeshLayout().visualMesh) != mesh) return false;
    }
    const auto *v = reinterpret_cast<VertexPosFn>(Vt(source, slot))(source, 0);
    if (!v) return false;
    if (!out) return true;
    if (!TrackFrame(visual).lifetime) return false;
    auto &pose = g_poses[visual];
    const unsigned count = md.nv;
    bool different = pose.piece.mesh != mesh || pose.positions.size() != size_t(count) * 3;
    for (unsigned i = 0; !different && i < count; ++i)
        different = memcmp(v[i].pos, &pose.positions[3*i], 12) || memcmp(v[i].normal, &pose.normals[3*i], 12);
    if (different) {
        if (pose.borrowed == g_poseFrame) {
            // A second query in the same frame can follow a script pose change.
            // Keep the first caller's two arrays alive, too.
            auto &held = g_heldPoses.emplace_back();
            held.positions.swap(pose.positions);
            held.normals.swap(pose.normals);
        }
        pose.positions.resize(size_t(count)*3);
        pose.normals.resize(size_t(count)*3);
        for (unsigned i = 0; i < count; ++i) {
            memcpy(&pose.positions[3*i], v[i].pos, 12);
            memcpy(&pose.normals[3*i], v[i].normal, 12);
        }
    }
    float world[16];
    MatrixOf(visual, (At<uint8_t>(visual, MeshLayout().objectFlags) & kObjectWorldVertices) ? 1 : 0, world);
    if (different || memcmp(world, pose.piece.world, sizeof world)) {
        pose.piece.mesh = mesh;
        memcpy(pose.piece.world, world, sizeof world);
        ++pose.piece.version;
        pose.piece.movedAt = NowMs();
    }
    pose.borrowed = g_poseFrame;
    Fill(visual, pose.piece, md, out);
    out->pos = pose.positions.data();
    out->normal = pose.normals.data();
    return true;
}

template <class F> bool Guarded(F &f) {
    __try { f(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::string NameOf(void *frame) {
    std::string name;
    auto g = [&] { const char *s = MeshVisualName(frame); if (s) name.assign(s, strnlen(s, 64)); };
    Guarded(g);
    return name;
}

} // namespace

bool SceneFocus(MmlMod *mod, const float *lo, const float *hi) {
    if (!lo || !hi) { g_focus.erase(mod); g_ready.erase(mod); return true; }
    Focus f{{std::min(lo[0], hi[0]), std::min(lo[1], hi[1]), std::min(lo[2], hi[2])}, {std::max(lo[0], hi[0]), std::max(lo[1], hi[1]), std::max(lo[2], hi[2])}};
    // a scan at once only for a box that reaches somewhere the last one did not (by 5 m: a new place, not a box moving
    // with the player, which the scans every 0.25 s follow): a mod giving its box
    // every tick (a box round a moving player) kept the scans from waiting their 0.25 s
    auto old = g_focus.find(mod);
    bool grew = old == g_focus.end();
    for (int k = 0; k < 3 && !grew; k++)
        grew = (&f.lo.x)[k] < (&old->second.lo.x)[k] - 5.0f || (&f.hi.x)[k] > (&old->second.hi.x)[k] + 5.0f;
    g_focus[mod] = f;
    if (grew) g_nextScan = 0;
    return true;
}

int ScenePieces(MmlMod *mod, MmlMeshPiece *out, int max) {
    auto fo = g_focus.find(mod);
    if (fo == g_focus.end()) return 0;
    int n = 0;
    for (auto &kv : g_pieces) {
        const float *bc = nullptr;
        float br = 0;
        auto g = [&] { bc = reinterpret_cast<const float *>(static_cast<const uint8_t *>(kv.first) + MeshLayout().boundCentre); br = At<float>(kv.first, MeshLayout().boundRadius); };
        if (!Guarded(g)) continue;
        if (!Touches(bc, br, fo->second)) continue;
        auto md = g_meshes.find(kv.second.mesh);
        if (md == g_meshes.end() || !md->second.ok) continue;
        if (out && n < max) Fill(kv.first, kv.second, md->second, &out[n]);
        n++;
    }
    return n;
}

int FrameMeshes(void *model, MmlMeshPiece *out, int max, uint32_t flags) {
    if (!model || max < 0 || (flags & ~(MML_ACTOR_MESH_HIDDEN_ROOT | MML_ACTOR_MESH_SKINNED))) return -1;
    std::vector<void *> frames;
    // (its own frames that are shown: not into another model, a person sitting in a car, nor below a hidden frame)
    auto w = [&] {
        std::vector<void *> stack{model}, kids;
        while (!stack.empty() && frames.size() < 4096) {
            void *f = stack.back();
            stack.pop_back();
            if (!(FrameBits(f) & 1u) &&
                !(f == model && (flags & MML_ACTOR_MESH_HIDDEN_ROOT))) continue;
            if (f != model && FrameKind(f) == 9) continue;
            frames.push_back(f);
            kids.clear();
            Children(f, &kids);
            stack.insert(stack.end(), kids.begin(), kids.end());
        }
    };
    if (!Guarded(w)) return -1;
    int n = 0;
    for (void *f : frames) {
        bool got = false;
        auto g = [&] {
            if (FrameKind(f) != 1) return;
            uint32_t type = At<uint32_t>(f, MeshLayout().visualType);
            const bool skin = (flags & MML_ACTOR_MESH_SKINNED) && (type == 0x4D474E53 || type == 0x524D4D53);
            if (!skin && type != kTypeObject && type != kTypeLightmapped) return;
            const void *mesh = At<const void *>(f, MeshLayout().visualMesh);
            if (!mesh) return;
            const MeshData *md = MeshFor(mesh);
            if (!md->ok) return;
            if (skin) {
                got = Posed(f, mesh, *md, out && n < max ? &out[n] : nullptr);
                return;
            }
            Piece object;
            Piece &p = type == kTypeObject ? object : g_actorLitPieces[f];
            if (type == kTypeObject) {
                // A moving object's bounds can still be at the origin before its first draw.
                // Pose its vertices with the same transform the engine selects when drawing it.
                p.space = (At<uint8_t>(f, MeshLayout().objectFlags) & kObjectWorldVertices) ? 1 : 0;
            } else if (p.mesh != mesh || p.vtable != At<uintptr_t>(f, 0)) {
                float m[16];
                if (!SpaceOf(f, *md, &p.space, m)) p.space = 0;
                p.mesh = mesh;
                p.vtable = At<uintptr_t>(f, 0);
            }
            MatrixOf(f, p.space, p.world);
            if (out && n < max) Fill(f, p, *md, &out[n]);
            got = true;
        };
        if (Guarded(g) && got) n++;
    }
    return n;
}

int ActorMeshes(void *actor, MmlMeshPiece *out, int max, uint32_t flags) {
    return FrameMeshes(ActorFrame(actor), out, max, flags);
}

#if !defined(MML_ENGINE_PORT) || defined(_WIN64)
unsigned MeshStaticTextures(void *visual, IUnknown **out, unsigned capacity) {
    // Both object renderers select an I3D_mesh_level from the same mesh array.
    // IGraph::SetTexture takes the ITexture's D3D8 interface. A managed
    // slot may be reassigned to another texture, so never index its image.
#ifdef MML_ENGINE_PORT
    constexpr int kDiffuse = 0x10, kEnvironment = 0x18, kD3DTexture = 0x10, kTexturePool = 0x70;
#else
    constexpr int kDiffuse = 0x0C, kEnvironment = 0x10, kD3DTexture = 0x08, kTexturePool = 0x48;
#endif
    constexpr uint32_t kAnimated = 0x04000000;
    unsigned count = 0;
    __try {
        if (FrameKind(visual) != 1) return 0;
        const auto type = At<uint32_t>(visual, MeshLayout().visualType);
        if (type != kTypeObject && type != kTypeLightmapped) return 0;
        const auto *mesh = At<const void *>(visual, MeshLayout().visualMesh);
        const unsigned levels = mesh ? std::min(At<uint32_t>(mesh, MeshLayout().meshLods), 10u) : 0;
        for (unsigned index = 0; index < levels && count < capacity; ++index) {
            const auto *lod = At<const void *>(mesh, MeshLayout().meshLod0 + static_cast<unsigned>(sizeof(void *)) * index);
            if (!lod) continue;
            const auto *group = At<const void *>(lod, MeshLayout().lodFirstGroup);
            const auto groups = std::min(At<uint32_t>(lod, MeshLayout().lodGroups), 64u);
            for (unsigned i = 0; group && i < groups && count < capacity; ++i, group = At<const void *>(group, MeshLayout().groupNext)) {
                const auto *material = At<const void *>(group, MeshLayout().groupMat);
                if (!material || At<uint32_t>(material, MeshLayout().materialFlags) & kAnimated) continue;
                // LMAP's second stage can sample the diffuse material. Its lightmap
                // atlas is generated by the renderer and is outside static material ownership.
                const int slots[] = {kDiffuse, kEnvironment};
                const unsigned slotCount = type == kTypeLightmapped ? 1 : 2;
                for (unsigned slot = 0; slot < slotCount && count < capacity; ++slot) {
                    const auto *texture = At<const void *>(material, slots[slot]);
                    if (!texture || At<const void *>(texture, kTexturePool)) continue;
                    auto *native = At<IUnknown *>(texture, kD3DTexture);
                    if (native && std::find(out, out + count, native) == out + count) out[count++] = native;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return count;
}

bool MeshStaticTextureLocal(void *visual) {
    __try {
        const auto type = At<uint32_t>(visual, MeshLayout().visualType);
        return type == kTypeLightmapped ||
            (type == kTypeObject && !(At<uint8_t>(visual, MeshLayout().objectFlags) & kObjectWorldVertices));
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool MeshStaticTextureRange(void *visual, TextureVisualRange *out) {
#ifdef MML_ENGINE_PORT
    constexpr int kObjectLodScale = 0x134, kLevelDistanceSquared = 0x50;
#else
    constexpr int kObjectLodScale = 0x114, kLevelDistanceSquared = 0x38;
#endif
    TextureVisualRange range{};
    __try {
        if (FrameKind(visual) != 1) return false;
        const auto type = At<uint32_t>(visual, MeshLayout().visualType);
        if (type != kTypeObject && type != kTypeLightmapped) return false;
        if (!ReadNativeVisualBounds(visual, range.lo, range.hi)) return false;
        const auto *mesh = At<const void *>(visual, MeshLayout().visualMesh);
        const auto count = mesh ? At<uint32_t>(mesh, MeshLayout().meshLods) : 0;
        if (count > 0 && count <= 10) {
            const auto *last = At<const void *>(mesh, MeshLayout().meshLod0 + static_cast<unsigned>(sizeof(void *)) * (count - 1));
            float distanceSquared = last ? At<float>(last, kLevelDistanceSquared) : 0;
            const float scale = At<float>(visual, kObjectLodScale);
            if (std::isfinite(distanceSquared) && distanceSquared > 0 && std::isfinite(scale) && scale > 0) {
                // Earlier LODs are tested first. A replacement model can have non-monotone cutoffs.
                for (unsigned index = 0; index + 1 < count; ++index) {
                    const auto *level = At<const void *>(mesh, MeshLayout().meshLod0 + static_cast<unsigned>(sizeof(void *)) * index);
                    if (level) distanceSquared = std::max(distanceSquared, At<float>(level, kLevelDistanceSquared));
                }
                range.lod_distance = std::sqrt(distanceSquared) * scale;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    bool hasExtent = false;
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(range.lo[axis]) || !std::isfinite(range.hi[axis]) || range.lo[axis] > range.hi[axis]) return false;
        hasExtent |= range.lo[axis] < range.hi[axis];
    }
    if (!hasExtent) return false;
    *out = range;
    return true;
}

#endif
void MeshesTopologyChanged() {
    g_nextScan = 0;
}

void MeshesFrame() {
    ++g_poseFrame;
    g_heldPoses.clear();
#ifdef MML_ENGINE_PORT
    g_retired.clear();
#endif
    if (g_focus.empty()) return;
    // Only the scans read a walk: the next walk starts when a scan is due, and that scan waits for it (a city's
    // 25 000 frames are 2 ms of walking over a few frames, once a scan instead of without pause: 0.6 ms a frame).
    // A focus that grew is scanned at once, from the walk before.
    uint64_t now = GetTickCount64();
    bool due = now >= g_nextScan, urgent = g_nextScan == 0;
    if (g_walking || g_walked.empty() || due) Walk(0.75);
    if (g_watchFailed) {
        g_walked.clear();
        g_pieces.clear();
        g_ready.clear();
        return;
    }
    if (g_walked.empty() || !due || (g_walking && !urgent)) return;
    g_nextScan = now + kScanEveryMs;
    if (!SafeScan()) {
        // A frame went away during the walk. No focus can rely on this discarded scan.
        g_pieces.clear();
        g_ready.clear();
        g_rejectedPlacement.clear();
    }
}

void MeshesMissionClose() {
    FrameLifeModGone(kLoaderOwner);
    g_frameLives.clear();
    g_walked.clear();
    g_next.clear();
    g_stack.clear();
    g_walking = false;
    g_pieces.clear();
    g_actorLitPieces.clear();
    g_rejectedPlacement.clear();
    g_newPieces.clear();
    g_newPieceStart = 0;
    g_meshes.clear();
    g_poses.clear();
    g_heldPoses.clear();
#ifdef MML_ENGINE_PORT
    g_retired.clear();
#endif
    g_types.clear();
    g_lastErr.clear();
    g_deferred = g_hidden = g_ofActors = g_unreadable = g_misplaced = 0;
    g_ready.clear();
    g_first = true;
    g_nextScan = 0;
    g_watchFailed = false;
}

bool SceneReady(MmlMod *mod, const float *lo, const float *hi) {
    auto in = [&](const std::map<MmlMod *, Focus> &m) {
        auto it = m.find(mod);
        if (it == m.end()) return false;
        for (int k = 0; k < 3; k++)
            if (std::min(lo[k], hi[k]) < (&it->second.lo.x)[k] || std::max(lo[k], hi[k]) > (&it->second.hi.x)[k]) return false;
        return true;
    };
    return lo && hi && in(g_ready) && in(g_focus);
}

void MeshesModGone(MmlMod *mod) { g_focus.erase(mod); g_ready.erase(mod); }

bool MeshesMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "scene.focus" && method != "scene.pieces" && method != "actor.meshes") return false;
    *ok = false;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (!p.is_object()) p = json::object();
    auto dump = [](const json &j) { return j.dump(-1, ' ', false, json::error_handler_t::replace); };
    auto r3 = [](const float *v) { return json::array({std::round(v[0] * 1000) / 1000, std::round(v[1] * 1000) / 1000, std::round(v[2] * 1000) / 1000}); };
    std::string err;
    try {
        if (method == "scene.focus") {
            if (p.value("off", false)) { SceneFocus(nullptr, nullptr, nullptr); *reply = dump({{"focus", nullptr}}); return *ok = true; }
            float lo[3], hi[3];
            if (p.contains("lo") && p.contains("hi")) {
                for (int i = 0; i < 3; i++) { lo[i] = p["lo"][i].get<float>(); hi[i] = p["hi"][i].get<float>(); }
            } else {
                float at[3];
                if (p.contains("at") && p["at"].is_array()) for (int i = 0; i < 3; i++) at[i] = p["at"][i].get<float>();
                else {
                    void *a = nullptr;
                    float w[16];
                    if (!ParseActor(p.value("at", "player"), &a, &err) || !FrameWorld(ActorFrame(a), w)) { *reply = "scene.focus: at: " + (err.empty() ? std::string("no place") : err); return true; }
                    for (int i = 0; i < 3; i++) at[i] = w[12 + i];
                }
                float r = p.value("radius", 20.0f);
                for (int i = 0; i < 3; i++) { lo[i] = at[i] - r; hi[i] = at[i] + r; }
            }
            SceneFocus(nullptr, lo, hi);
            *reply = dump({{"focus", {{"lo", r3(lo)}, {"hi", r3(hi)}}}, {"note", "scanned within a second; scene.pieces"}});
        } else if (method == "scene.pieces") {
            int n = ScenePieces(nullptr, nullptr, 0);
            std::vector<MmlMeshPiece> pieces(static_cast<size_t>(n));
            if (n) ScenePieces(nullptr, pieces.data(), n);
            size_t tris = 0;
            json list = json::array();
            int limit = p.value("limit", 20);
            for (const MmlMeshPiece &m : pieces) {
                tris += static_cast<size_t>(m.triangles);
                if (static_cast<int>(list.size()) >= limit) continue;
                std::string name = NameOf(m.visual);
                list.push_back({{"visual", name}, {"triangles", m.triangles}, {"vertices", m.vertices}, {"at", r3(m.world + 12)},
                                {"moving", m.moving != 0}, {"version", m.version}});
            }
            auto focus = g_focus.find(nullptr);
            const bool ready = focus != g_focus.end() && SceneReady(nullptr, &focus->second.lo.x, &focus->second.hi.x);
            json out = {{"pieces", n}, {"triangles", tris}, {"list", list}, {"walks", g_walks}, {"walk_ms", std::round(g_lastWalkMs * 100) / 100},
                        {"walked_frames", g_walked.size()}, {"scans", g_scans}, {"scan_ms", std::round(g_scanMs * 100) / 100},
                        {"left_for_later", g_deferred}, {"hidden", g_hidden}, {"of_actors", g_ofActors}, {"unreadable", g_unreadable},
                        {"out_of_place", g_misplaced}, {"meshes_cached", g_meshes.size()}, {"ready", ready}};
            if (!g_lastErr.empty()) out["last_error"] = g_lastErr;
            json types = json::object();
            for (auto &kv : g_types) {
                char t[5] = {static_cast<char>(kv.first & 0xFF), static_cast<char>(kv.first >> 8 & 0xFF), static_cast<char>(kv.first >> 16 & 0xFF),
                             static_cast<char>(kv.first >> 24 & 0xFF), 0};
                for (char &c : t) if (c && (c < 32 || c > 126)) c = '?';
                types[t] = kv.second;
            }
            out["visuals_in_box"] = types;
            if (!g_focus.count(nullptr)) out["note"] = "no focus of the bridge's: scene.focus first";
            *reply = dump(out);
        } else {
            void *actor = nullptr;
            if (!ParseActor(p.value("actor", "car"), &actor, &err)) { *reply = "actor.meshes: actor: " + err; return true; }
            const uint32_t flags = (p.value("hidden_root", false) ? MML_ACTOR_MESH_HIDDEN_ROOT : 0) |
                                   (p.value("skinned", false) ? MML_ACTOR_MESH_SKINNED : 0);
            int n = ActorMeshes(actor, nullptr, 0, flags);
            if (n < 0) { *reply = "actor.meshes: the actor has no model"; return true; }
            std::vector<MmlMeshPiece> pieces(static_cast<size_t>(n));
            if (n && ActorMeshes(actor, pieces.data(), n, flags) != n) {
                *reply = "actor.meshes: the visual list changed during the query";
                return true;
            }
            json list = json::array();
            size_t tris = 0;
            for (const MmlMeshPiece &m : pieces) {
                tris += static_cast<size_t>(m.triangles);
                std::string name = NameOf(m.visual);
                float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
                for (int i = 0; i < m.vertices; i++) {
                    const float *v = m.pos + i * 3;
                    for (int k = 0; k < 3; k++) {
                        float x = v[0] * m.world[k] + v[1] * m.world[4 + k] + v[2] * m.world[8 + k] + m.world[12 + k];
                        lo[k] = std::min(lo[k], x);
                        hi[k] = std::max(hi[k], x);
                    }
                }
                list.push_back({{"visual", name}, {"triangles", m.triangles}, {"vertices", m.vertices}, {"version", m.version}, {"lo", r3(lo)}, {"hi", r3(hi)}});
            }
            *reply = dump({{"pieces", n}, {"triangles", tris}, {"list", list}});
        }
        *ok = true;
    } catch (const json::exception &e) {
        *reply = e.what();
    }
    return true;
}

} // namespace host
