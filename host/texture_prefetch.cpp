// Owner-scoped index of managed textures in the native city cache.
#include "host.h"
#include "d3dmirror.h"
#include "gfx_vk.h"
#ifdef MML_ENGINE_PORT
#include "../ports/scene.h"
#include "../ports/city.h"
#else
#include "mml/game/game.h"
#endif
#include <d3d9.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace host {
float RenderCameraEnvelope(const MmlViewCamera &camera) {
    // A sphere contains all far-frustum corners even when looking straight up or down.
    const float tx = std::max(std::abs(camera.tan_left), std::abs(camera.tan_right));
    const float ty = std::max(std::abs(camera.tan_up), std::abs(camera.tan_down));
    return camera.far_z * std::sqrt(1.0f + tx * tx + ty * ty);
}

namespace {
#ifdef MML_ENGINE_PORT
namespace layout {
constexpr uintptr_t kFrameParent = 0x140, kFrameFlags = 0xbc, kFrameLocal = 0x60,
                    kFrameScale = 0xa0, kFrameWorldScale = 0x134;
}
#else
namespace layout = game;
#endif
using Microsoft::WRL::ComPtr;
using Texture = IDirect3DBaseTexture9;
using Clock = std::chrono::steady_clock;
constexpr float kUnbounded = std::numeric_limits<float>::infinity();
enum class AuditImage { Resident, Released, Queued };

// Private interface of the opt-in DXVK diagnostic build.
MIDL_INTERFACE("b70b91fc-1b8c-4980-9da2-b184fcb5205b")
ITextureTrial : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE ReleaseImage() = 0;
    virtual HRESULT STDMETHODCALLTYPE GetImageState(UINT64 *, UINT64 *, BOOL *) = 0;
    virtual HRESULT STDMETHODCALLTYPE ScheduleRelease() = 0;
    virtual HRESULT STDMETHODCALLTYPE PollRelease() = 0;
    virtual void STDMETHODCALLTYPE CancelRelease() = 0;
    virtual UINT64 STDMETHODCALLTYPE GetAuditId() = 0;
};
struct Resource {
    ComPtr<Texture> texture;
    uint64_t bytes;
    unsigned blocks = 0;
    bool ready = false;
    bool drawn = false;
    AuditImage audit_image = AuditImage::Resident;
    uintptr_t audit_identity = 0;
    unsigned native_blocks = 0;
    Clock::time_point last_needed{}, ready_at{}, last_observed{};
    float visibility_gap = kUnbounded;
    bool observed_while_absent = false;
};
struct FrameVisit {
    void *frame, *parent;
};
// I3D_frame::EnumFrames walks the first child and following siblings.
struct FrameLinks {
    void *parent, *child, *previous, *next;
};
static_assert(layout::kFrameParent + offsetof(FrameLinks, child) == (sizeof(void *) == 8 ? 0x148 : 0x124));
static_assert(layout::kFrameParent + offsetof(FrameLinks, next) == (sizeof(void *) == 8 ? 0x158 : 0x12C));
struct TextureRange {
    float lo[3]{kUnbounded, kUnbounded, kUnbounded};
    float hi[3]{-kUnbounded, -kUnbounded, -kUnbounded};
    float lod_distance = 0;
    bool unknown = false;

    void Include(const TextureVisualRange *range) {
        unknown |= !range;
        if (unknown) return;
        for (unsigned axis = 0; axis < 3; ++axis) {
            lo[axis] = std::min(lo[axis], range->lo[axis]);
            hi[axis] = std::max(hi[axis], range->hi[axis]);
        }
        const float cutoff = range->lod_distance > 0 ? range->lod_distance : kUnbounded;
        lod_distance = std::max(lod_distance, cutoff);
    }
};
struct Block {
    TextureCityBlock bounds{};
    std::vector<void *> roots;
    std::unordered_set<Texture *> textures;
    std::unordered_set<Texture *> native_textures;
    std::unordered_map<Texture *, TextureRange> visibility;
    std::unordered_map<void *, std::unordered_set<Texture *>> checked;
    std::vector<FrameVisit> walk;
    bool scanned = false;
};
MmlMod *owner;
MmlTexturePrefetchSettings settings{};
MmlTexturePrefetchState state{};
std::vector<TextureCityBlock> current;
std::vector<Block> blocks;
std::unordered_map<const void *, int> rootBlocks, visualBlocks;
std::unordered_map<Texture *, Resource> resources;
std::vector<ComPtr<Texture>> inFlight;
ComPtr<IDirect3DQuery9> completion;
const void *city;
bool issued;
size_t readyCount;
struct CatalogSource {
    TextureRange bounds;
    bool direct = false;
    bool unknown_placement = false;
    std::vector<TextureVisualRange> placements;
};
struct CatalogBuild {
    struct Model {
        uint16_t type;
        std::vector<std::pair<unsigned, TextureCityPlacement>> placements;
    };
    std::vector<std::vector<void *>> roots;
    std::unordered_set<void *> anchors;
    std::vector<Model> models;
    std::unordered_map<uint16_t, size_t> by_type;
    std::vector<FrameVisit> walk;
    size_t gathered = 0, direct = 0, model = 0;
    size_t placed = 0, unbounded = 0;
};
struct Audit {
    struct Restore {
        uint64_t bytes;
        Clock::time_point ready_at;
    };
    MmlTextureAuditSettings settings{};
    std::deque<MmlTextureAuditEvent> events;
    std::unordered_set<Texture *> unmapped;
    std::unordered_map<uintptr_t, Restore> detached;
    std::unordered_set<uintptr_t> awaiting_sample;
    // Weak identities only. Native ownership of GPU resources is not extended by a dormant placement.
    std::unordered_map<uintptr_t, std::unordered_map<unsigned, CatalogSource>> sources;
    CatalogBuild catalog;
    bool catalog_complete = false;
    bool catalog_failed = false;
    std::array<float, 3> previous_eye{};
    Clock::time_point previous_pose_time{};
    Clock::time_point frame_time{};
    uint64_t dropped = 0;
    bool unknown_overflow = false;
    bool validate_placements = false;
    bool test_unseen_sources = false;
    bool loader_streaming = false;
    size_t validated = 0, placement_mismatches = 0;
    void *last_visual = nullptr;
    TextureVisualRange last_range{};
    bool last_bounded = false;
} audit;

enum class TrialState { Pending, Detached, Restoring };
constexpr uint64_t kTrialUploadBytes = 6 * 1024 * 1024;
constexpr auto kTrialSubmitTime = std::chrono::microseconds(2500);
struct TrialImage {
    ComPtr<Texture> texture;
    ComPtr<ITextureTrial> backend;
    ComPtr<IDirect3DQuery9> ready;
    uintptr_t identity;
    uint64_t id, bytes;
    TrialState state = TrialState::Pending;
};
struct TrialDraw { uint64_t id, bytes; };
std::vector<TrialImage> trialImages;
std::unordered_map<Texture *, TrialDraw> trialDraws;
uint64_t trialBytes;
bool trialEnabled, trialFailed;

bool ObserveVisibility() { return (audit.settings.flags & MML_TEXTURE_AUDIT_CAMERA_RANGE) != 0; }

bool Enabled(const wchar_t *name) {
    wchar_t value[2]{};
    return GetEnvironmentVariableW(name, value, 2) == 1 && value[0] == L'1';
}

bool Finite(V3 point) {
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

V3 Vector(const float *value) { return {value[0], value[1], value[2]}; }

M3 ScaleAxes(M3 basis, V3 scale) {
    return {{basis.r[0] * scale.x, basis.r[1] * scale.y, basis.r[2] * scale.z}};
}

TextureVisualRange TransformBox(const TextureVisualRange &source, const M3 &basis, V3 translation, float lod) {
    TextureVisualRange result{};
    const V3 center = basis.Apply((Vector(source.lo) + Vector(source.hi)) * 0.5f) + translation;
    const V3 half = (Vector(source.hi) - Vector(source.lo)) * 0.5f;
    const auto extent = [&](unsigned axis) {
        const auto col = basis.Col(axis);
        return std::fabs(col.x) * half.x + std::fabs(col.y) * half.y + std::fabs(col.z) * half.z;
    };
    const float position[]{center.x, center.y, center.z};
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float span = extent(axis);
        result.lo[axis] = position[axis] - span;
        result.hi[axis] = position[axis] + span;
    }
    result.lod_distance = lod;
    return result;
}

struct PlacementVisual {
    M3 rotation;
    V3 position;
    TextureVisualRange local;
};

bool WorldPose(void *frame, float *world) {
#ifdef MML_ENGINE_PORT
    return engine::matrix(frame, world) != 0;
#else
    __try {
        std::copy_n(game::WorldMatrix(frame), 16, world);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
#endif
}

bool PlacementGeometry(void *model, FrameVisit visit, const TextureVisualRange &bounds, PlacementVisual &out) {
    // The verified native transform path covers local meshes immediately below
    // the model. World-space vertices and nested frames need separate evidence.
    if (visit.parent != model || !MeshStaticTextureLocal(visit.frame)) return false;
    const auto root = reinterpret_cast<uintptr_t>(model);
    const auto visual = reinterpret_cast<uintptr_t>(visit.frame);
    uint32_t flags = 0;
    float world[16], local[16], scale[3], lodScale = 0;
    if (!MemRead(root + layout::kFrameFlags, &flags, sizeof flags) || (flags & 0x80) ||
        !WorldPose(visit.frame, world) || !MemRead(visual + layout::kFrameLocal, local, sizeof local) ||
        !MemRead(visual + layout::kFrameScale, scale, sizeof scale) ||
        !MemRead(visual + layout::kFrameWorldScale, &lodScale, sizeof lodScale)) return false;
    const auto worldBasis = M3::Raw(world);
    const float det = Dot(worldBasis.r[0], Cross(worldBasis.r[1], worldBasis.r[2]));
    if (!std::isfinite(det) || std::fabs(det) < 1e-8f || !Finite(Vector(world + 12)) ||
        !Finite(Vector(local + 12))) return false;
    for (float axis : scale)
        if (!std::isfinite(axis) || std::fabs(axis) < 1e-5f) return false;
    const auto rotation = ScaleAxes(M3::Raw(local), {1 / scale[0], 1 / scale[1], 1 / scale[2]});
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (std::fabs(Len(rotation.r[axis]) - 1) > 0.01f || !Finite(rotation.r[axis])) return false;
        if (std::fabs(Dot(rotation.r[axis], rotation.r[(axis + 1) % 3])) > 0.01f) return false;
    }
    const float lod = lodScale > 0 && std::isfinite(lodScale) ? bounds.lod_distance / lodScale : 0;
    const auto inverse = worldBasis.Inverse();
    out = {rotation, Vector(local + 12), TransformBox(bounds, inverse, -inverse.Apply(Vector(world + 12)), lod)};
    return Finite(Vector(out.local.lo)) && Finite(Vector(out.local.hi));
}

bool ProjectPlacement(const PlacementVisual &visual, const TextureCityPlacement &placement, TextureVisualRange &out) {
    if (!Finite(Vector(placement.position)) || !Finite(Vector(placement.scale)) ||
        !Finite(Vector(placement.visual_scale))) return false;
    const auto *q = placement.rotation;
    const float norm = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!std::isfinite(norm) || std::fabs(norm - 1.0f) > 0.01f) return false;
    float frame[16];
    QuatMatrix({q[0], q[1], q[2], q[3]}, frame);
    const auto root = ScaleAxes(M3::Raw(frame), Vector(placement.scale));
    const auto basis = ScaleAxes(visual.rotation, Vector(placement.visual_scale)) * root;
    const float lodScale = std::max({Len(basis.r[0]), Len(basis.r[1]), Len(basis.r[2])});
    if (!std::isfinite(lodScale) || lodScale <= 0) return false;
    out = TransformBox(visual.local, basis, root.Apply(visual.position) + Vector(placement.position),
                       lodScale * visual.local.lod_distance);
    return Finite(Vector(out.lo)) && Finite(Vector(out.hi));
}

void Record(uint32_t kind, uintptr_t identity = 0, uint64_t bytes = 0) {
    if (audit.loader_streaming) return;  // This owner consumes the native fence traces, not modeled events.
    if (audit.events.size() == 16384) {
        ++audit.dropped;
        return;
    }
    LARGE_INTEGER tick{};
    QueryPerformanceCounter(&tick);
    audit.events.push_back({static_cast<uint64_t>(tick.QuadPart), bytes, identity, kind});
}

void ObserveUse(Resource &resource, uint32_t kind) {
    if (resource.audit_image == AuditImage::Resident || resource.last_observed == audit.frame_time) return;
    resource.last_observed = audit.frame_time;
    resource.observed_while_absent = true;
    Record(kind, resource.audit_identity, resource.bytes);
}

void Forget(const Resource &resource) {
    if (resource.audit_image == AuditImage::Resident) return;
    // Keep only the hypothetical restore debt. Pinning the COM texture outside
    // its active block lifetime would change native resource ownership during the audit.
    const auto readyAt = resource.audit_image == AuditImage::Queued ? resource.ready_at : Clock::time_point{};
    audit.detached.try_emplace(resource.audit_identity, Audit::Restore{resource.bytes, readyAt});
    Record(MML_TEXTURE_AUDIT_FORGET, resource.audit_identity, resource.bytes);
}

void ResetCatalog() {
    audit.sources.clear();
    audit.awaiting_sample.clear();
    audit.catalog = {};
    audit.catalog_complete = false;
    audit.catalog_failed = false;
}

void MarkUnmapped(Texture *texture) {
    if (audit.unmapped.size() < 16384) audit.unmapped.insert(texture);
    else if (!audit.unmapped.contains(texture)) audit.unknown_overflow = true;
}

bool Trusted(Texture *texture, const Resource &resource) {
    return !audit.unknown_overflow && resource.native_blocks == resource.blocks &&
        !audit.unmapped.contains(texture) && audit.sources.contains(resource.audit_identity);
}

void TraceTrial(const char *event, uint64_t id, uint64_t bytes, uint64_t duration = 0) {
    LARGE_INTEGER tick{};
    QueryPerformanceCounter(&tick);
    HLOG("MML_TEXTURE_PLAN %s %llu %llu %llu %llu", event, id,
         static_cast<uint64_t>(tick.QuadPart), bytes, duration);
}

void TraceTrial(const char *event, const TrialImage &image, uint64_t duration = 0) {
    TraceTrial(event, image.id, image.bytes, duration);
}

void OfferTrial(const Resource &resource) {
    if (!trialEnabled || trialFailed || trialImages.size() >= 24 || trialBytes >= audit.settings.bytes_per_batch ||
        std::any_of(trialImages.begin(), trialImages.end(), [&](const TrialImage &image) {
            return image.identity == resource.audit_identity;
        })) return;
    ComPtr<ITextureTrial> backend;
    if (FAILED(resource.texture.As(&backend))) return;
    UINT64 bytes = 0, used = 0;
    BOOL detached = FALSE;
    const uint64_t id = backend->GetAuditId();
    if (!id || FAILED(backend->GetImageState(&bytes, &used, &detached)) || detached ||
        !bytes || bytes > std::min(kTrialUploadBytes, audit.settings.bytes_per_batch - trialBytes) ||
        FAILED(backend->ScheduleRelease())) return;
    trialBytes += bytes;
    trialImages.push_back({resource.texture, std::move(backend), {}, resource.audit_identity, id, bytes});
    TraceTrial("scheduled", trialImages.back());
}

void ResetTrial(bool restore) {
    for (auto &image : trialImages) {
        if (image.state == TrialState::Pending) image.backend->CancelRelease();
        if (restore && image.state == TrialState::Detached) image.texture->PreLoad();
    }
    trialImages.clear();
    trialDraws.clear();
    trialBytes = 0;
}

void TickTrial(Clock::time_point now) {
    if (trialImages.empty()) return;
    auto distance = [](const TrialImage &image) {
        const auto live = resources.find(image.texture.Get());
        return live == resources.end() ? kUnbounded : live->second.visibility_gap;
    };
    std::sort(trialImages.begin(), trialImages.end(),
        [&](const TrialImage &a, const TrialImage &b) { return distance(a) < distance(b); });
    uint64_t remaining = kTrialUploadBytes;
    const auto stop = Clock::now() + kTrialSubmitTime;
    for (auto it = trialImages.begin(); it != trialImages.end();) {
        auto &image = *it;
        auto finish = [&] {
            trialBytes -= image.bytes;
            it = trialImages.erase(it);
        };
        if (image.state == TrialState::Restoring) {
            const auto code = image.ready->GetData(nullptr, 0, 0);
            if (code == S_FALSE) { ++it; continue; }
            if (code == S_OK) TraceTrial("ready", image);
            else {
                TraceTrial("fence_failed", image);
                trialFailed = true;
            }
            finish();
            continue;
        }
        const auto live = resources.find(image.texture.Get());
        const bool needed = trialFailed || live == resources.end() || !Trusted(live->first, live->second) ||
            live->second.last_needed == now;
        if (image.state == TrialState::Pending) {
            if (needed) {
                image.backend->CancelRelease();
                TraceTrial("cancelled", image);
                finish();
                continue;
            }
            const HRESULT result = image.backend->PollRelease();
            if (result == S_OK) {
                image.state = TrialState::Detached;
                trialDraws.insert_or_assign(image.texture.Get(), TrialDraw{image.id, image.bytes});
            } else if (result != S_FALSE) {
                TraceTrial("cancelled", image);
                finish();
                continue;
            }
        } else if (needed && image.bytes <= remaining &&
                   (remaining == kTrialUploadBytes || Clock::now() < stop)) {
            remaining -= image.bytes;
            const auto begin = Clock::now();
            image.texture->PreLoad();
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count();
            UINT64 bytes = 0, used = 0;
            BOOL detached = TRUE;
            auto *device = static_cast<IDirect3DDevice9 *>(RenderDevice(9));
            if (FAILED(image.backend->GetImageState(&bytes, &used, &detached)) || detached || bytes != image.bytes ||
                !device || FAILED(device->CreateQuery(D3DQUERYTYPE_EVENT, image.ready.GetAddressOf())) ||
                FAILED(image.ready->Issue(D3DISSUE_END))) {
                TraceTrial("restore_failed", image, elapsed);
                trialFailed = true;
                finish();
                continue;
            }
            image.state = TrialState::Restoring;
            TraceTrial("upload", image, elapsed);
        }
        ++it;
    }
}

void ObserveTrialDraw(Texture *texture) {
    const auto watch = trialDraws.find(texture);
    if (watch == trialDraws.end()) return;
    const auto pendingTrial = std::find_if(trialImages.begin(), trialImages.end(),
        [&](const TrialImage &image) { return image.id == watch->second.id; });
    if (pendingTrial != trialImages.end()) {
        if (pendingTrial->state == TrialState::Restoring && pendingTrial->ready->GetData(nullptr, 0, 0) == S_OK) {
            TraceTrial("ready", *pendingTrial);
            trialBytes -= pendingTrial->bytes;
            trialImages.erase(pendingTrial);
        } else {
            TraceTrial("late_draw", *pendingTrial);
            trialFailed = true;
        }
    }
    TraceTrial("draw", watch->second.id, watch->second.bytes);
    trialDraws.erase(watch);
}

void Drop(Block &block) {
    for (auto *texture : block.textures) {
        auto it = resources.find(texture);
        if (it == resources.end()) continue;
        it->second.native_blocks -= block.native_textures.contains(texture);
        if (--it->second.blocks == 0) {
            Forget(it->second);
            readyCount -= it->second.ready;
            resources.erase(it);
        }
    }
    block.textures.clear();
    block.native_textures.clear();
    block.visibility.clear();
    block.checked.clear();
    block.roots.clear();
    block.walk.clear();
    block.scanned = false;
}

void Refresh() {
    const void *next = TextureCityBlocks(current);
    if (next != city || current.size() != blocks.size()) {
        city = next;
        if (TextureAuditWanted()) {
            for (const auto &entry : resources) Forget(entry.second);
        }
        resources.clear();
        readyCount = 0;
        if (TextureAuditWanted()) ResetCatalog();
        blocks.clear();
        blocks.resize(current.size());
        rootBlocks.clear();
        visualBlocks.clear();
    }
    bool changed = false;
    for (unsigned index = 0; index < current.size(); ++index) {
        auto &block = blocks[index];
        if (block.bounds.active != current[index].active) {
            Drop(block);
            if (current[index].active) {
                TextureCityRoots(index, block.roots);
                for (auto *root : block.roots) block.walk.push_back({root, nullptr});
            }
            changed = true;
            ++state.block_changes;
        }
        block.bounds = current[index];
    }
    if (!changed) return;
    rootBlocks.clear();
    visualBlocks.clear();
    for (unsigned index = 0; index < blocks.size(); ++index)
        for (const void *root : blocks[index].roots) {
            auto [it, inserted] = rootBlocks.emplace(root, int(index));
            if (!inserted && it->second != int(index)) it->second = -1;
        }
}

int FindBlock(const void *visual) {
    if (const auto it = visualBlocks.find(visual); it != visualBlocks.end()) return it->second;
    int block = -1;
    const void *ancestor = visual;
    for (unsigned depth = 0; ancestor && depth < 96; ++depth) {
        if (const auto root = rootBlocks.find(ancestor); root != rootBlocks.end()) {
            block = root->second;
            break;
        }
        const void *parent = nullptr;
        if (!MemRead(reinterpret_cast<uintptr_t>(ancestor) + layout::kFrameParent, &parent, sizeof(parent))) break;
        ancestor = parent;
    }
    if (visualBlocks.size() < 32768) visualBlocks.emplace(visual, block);
    return block;
}

uint64_t UploadBudget(Texture *texture) {
    if (!texture || texture->GetType() != D3DRTYPE_TEXTURE) return 0;
    auto *image = static_cast<IDirect3DTexture9 *>(texture);
    D3DSURFACE_DESC info{};
    if (FAILED(image->GetLevelDesc(0, &info)) || info.Pool != D3DPOOL_MANAGED || info.Usage) return 0;
    // Reserve four bytes per texel for the common native color formats, including
    // block-compressed inputs. Leave uncommon formats to normal rendering.
    switch (info.Format) {
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_A8B8G8R8:
    case D3DFMT_R5G6B5: case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5:
    case D3DFMT_A4R4G4B4: case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_A8L8:
    case D3DFMT_DXT1: case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5:
        break;
    default: return 0;
    }
    uint64_t bytes = 0;
    for (UINT level = 0, levels = image->GetLevelCount(); level < levels; ++level) {
        if (level && FAILED(image->GetLevelDesc(level, &info))) return 0;
        bytes += 4ull * std::max(info.Width, 4u) * std::max(info.Height, 4u);
    }
    return bytes;
}

void Index(Block &block, Texture *texture, bool drawn, const TextureVisualRange *range) {
    if (!texture) return;
    auto it = resources.find(texture);
    if (it == resources.end()) {
        const uint64_t bytes = UploadBudget(texture);
        if (!bytes) return;
        it = resources.emplace(texture, Resource{ComPtr<Texture>(texture), bytes}).first;
        if (TextureAuditWanted()) {
            auto &resource = it->second;
            resource.audit_identity = gfxvk::TextureIdentity(texture);
            const auto prior = audit.detached.find(resource.audit_identity);
            if (prior != audit.detached.end()) {
                resource.ready_at = prior->second.ready_at;
                resource.audit_image = resource.ready_at == Clock::time_point{} ? AuditImage::Released : AuditImage::Queued;
                audit.detached.erase(prior);
            }
        }
    }
    it->second.drawn |= drawn;
    if (block.textures.insert(texture).second) ++it->second.blocks;
    if (TextureAuditWanted()) {
        if (!drawn && block.native_textures.insert(texture).second) ++it->second.native_blocks;
        if (drawn) {
            it->second.last_needed = audit.frame_time;
            if (!audit.awaiting_sample.empty() && it->second.audit_image == AuditImage::Resident)
                audit.awaiting_sample.erase(it->second.audit_identity);
            if (audit.catalog_complete) {
                const auto uses = audit.sources.find(it->second.audit_identity);
                const auto region = static_cast<unsigned>(&block - blocks.data());
                if (uses == audit.sources.end() || !uses->second.contains(region)) MarkUnmapped(texture);
            }
        }
    }
    if (ObserveVisibility()) {
        if (drawn) ObserveUse(it->second, MML_TEXTURE_AUDIT_OBSERVED);
        block.visibility[texture].Include(range);
    }
}

bool ContainsBox(const auto &outer, const TextureVisualRange &inner) {
    constexpr float tolerance = 0.05f;
    for (unsigned axis = 0; axis < 3; ++axis)
        if (inner.lo[axis] < outer.lo[axis] - tolerance || inner.hi[axis] > outer.hi[axis] + tolerance) return false;
    return true;
}

void ValidatePlacement(unsigned region, void *visual, Texture *texture, const TextureVisualRange &range) {
    const auto found = resources.find(texture);
    if (found == resources.end() || !blocks[region].checked[visual].insert(texture).second) return;
    const auto uses = audit.sources.find(found->second.audit_identity);
    if (uses == audit.sources.end()) return;
    const auto source = uses->second.find(region);
    if (source == uses->second.end() || source->second.unknown_placement || source->second.placements.empty()) return;
    const auto &use = source->second;
    if (use.direct && (use.bounds.unknown || ContainsBox(use.bounds, range))) return;
    ++audit.validated;
    if (std::any_of(use.placements.begin(), use.placements.end(), [&](const TextureVisualRange &placement) {
        return ContainsBox(placement, range);
    })) return;
    MarkUnmapped(texture);
    if (++audit.placement_mismatches <= 12) {
        HLOG("texture audit: placement box missed region=%u key=%p actual=(%.2f %.2f %.2f)-(%.2f %.2f %.2f) projected=%zu",
             region, reinterpret_cast<void *>(found->second.audit_identity), range.lo[0], range.lo[1], range.lo[2],
             range.hi[0], range.hi[1], range.hi[2], use.placements.size());
    }
}

HRESULT NativeTexture(IUnknown *source, IDirect3DTexture9 **out) {
    // The D3D8 translation layer can expose its D3D9 resource via QueryInterface.
    // Untranslated D3D8 and wrappers without this interface use draw observation.
    __try {
#ifdef MML_ENGINE_PORT
        *out = EngineRetainTexture(source);
        return *out ? S_OK : E_NOINTERFACE;
#else
        return source->QueryInterface(__uuidof(IDirect3DTexture9), reinterpret_cast<void **>(out));
#endif
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_NOINTERFACE;
    }
}

using Nearby = std::vector<std::pair<float, unsigned>>;

Nearby NearbyBlocks(const float *eye, bool includeDistant = false) {
    Nearby nearby;
    for (unsigned index = 0; index < blocks.size(); ++index) {
        const auto &block = blocks[index];
        if (!block.bounds.active || (block.scanned && block.textures.empty())) continue;
        const float dx = eye[0] - block.bounds.x, dz = eye[2] - block.bounds.z;
        const float range = settings.radius + block.bounds.radius;
        const float distance = dx * dx + dz * dz;
        if (std::isfinite(range) && std::isfinite(distance) && (includeDistant || distance <= range * range))
            nearby.emplace_back(distance, index);
    }
    std::sort(nearby.begin(), nearby.end());
    return nearby;
}

template<class Owns, class Sink>
bool ScanFrames(std::vector<FrameVisit> &walk, Clock::time_point deadline, bool visibility, Owns owns, Sink sink) {
    while (!walk.empty()) {
        if (Clock::now() >= deadline) return false;
        const auto visit = walk.back();
        walk.pop_back();
        FrameLinks links{};
        if (!MemRead(reinterpret_cast<uintptr_t>(visit.frame) + layout::kFrameParent, &links, sizeof(links)) ||
            (visit.parent && links.parent != visit.parent)) continue;
        if (visit.parent && links.next) walk.push_back({links.next, visit.parent});
        if (!owns(visit)) continue;
        if (links.child) walk.push_back({links.child, visit.frame});
        IUnknown *textures[64];
        const unsigned count = MeshStaticTextures(visit.frame, textures, 64);
        TextureVisualRange range{};
        const bool bounded = count && visibility && MeshStaticTextureRange(visit.frame, &range);
        for (unsigned index = 0; index < count; ++index) {
            ComPtr<IDirect3DTexture9> native;
            if (SUCCEEDED(NativeTexture(textures[index], native.GetAddressOf())))
                sink(visit, native.Get(), bounded ? &range : nullptr);
        }
    }
    return true;
}

void Scan(const Nearby &nearby) {
    const auto deadline = Clock::now() + std::chrono::microseconds(250);
    for (const auto &region : nearby) {
        auto &block = blocks[region.second];
        block.scanned = ScanFrames(block.walk, deadline, ObserveVisibility(), [&](FrameVisit visit) {
            const auto root = rootBlocks.find(visit.frame);
            return root == rootBlocks.end() || root->second == int(region.second);
        }, [&](FrameVisit, Texture *texture, const TextureVisualRange *range) {
            Index(block, texture, false, range);
        });
        if (!block.scanned) return;
    }
}

void CatalogFailed() {
    ResetCatalog();
    audit.catalog_failed = true;
    HLOG("texture audit: native city ownership could not be enumerated");
}

void ScanCatalog() {
    if (audit.catalog_complete || audit.catalog_failed) return;
    auto &build = audit.catalog;
    const auto deadline = Clock::now() + std::chrono::microseconds(250);
    build.roots.resize(blocks.size());
    while (build.gathered < blocks.size()) {
        if (Clock::now() >= deadline) return;
        const auto region = static_cast<unsigned>(build.gathered++);
        auto &roots = build.roots[region];
        std::vector<TextureCityPlacement> models;
        if (!TextureCitySources(region, roots, models)) return CatalogFailed();
        build.anchors.insert(roots.begin(), roots.end());
        for (const auto &placement : models) {
            const auto [it, inserted] = build.by_type.try_emplace(placement.type, build.models.size());
            if (inserted) build.models.push_back({placement.type, {}});
            build.models[it->second].placements.emplace_back(region, placement);
        }
    }

    while (build.direct < build.roots.size()) {
        if (Clock::now() >= deadline) return;
        const auto region = static_cast<unsigned>(build.direct);
        if (build.walk.empty())
            for (auto *root : build.roots[region]) build.walk.push_back({root, nullptr});
        if (!ScanFrames(build.walk, deadline, ObserveVisibility(), [&](FrameVisit visit) {
            // Each nested native root is visited separately under its own block.
            return !visit.parent || !build.anchors.contains(visit.frame);
        }, [&](FrameVisit, Texture *texture, const TextureVisualRange *range) {
            auto &use = audit.sources[gfxvk::TextureIdentity(texture)][region];
            use.direct = true;
            use.bounds.Include(range);
        })) return;
        ++build.direct;
    }

    while (build.model < build.models.size()) {
        if (Clock::now() >= deadline) return;
        const auto &model = build.models[build.model];
        auto *root = TextureCityModelTemplate(model.type);
        if (!root) return CatalogFailed();
        if (build.walk.empty()) build.walk.push_back({root, nullptr});
        void *lastVisual = nullptr;
        std::vector<TextureVisualRange> projected;
        std::vector<bool> bounded;
        if (!ScanFrames(build.walk, deadline, ObserveVisibility(), [](FrameVisit) { return true; },
                        [&](FrameVisit visit, Texture *texture, const TextureVisualRange *range) {
            if (visit.frame != lastVisual) {
                lastVisual = visit.frame;
                PlacementVisual geometry{};
                const bool validGeometry = range && PlacementGeometry(root, visit, *range, geometry);
                projected.resize(model.placements.size());
                bounded.resize(model.placements.size());
                for (size_t i = 0; i < model.placements.size(); ++i) {
                    bounded[i] = validGeometry && ProjectPlacement(geometry, model.placements[i].second, projected[i]);
                    ++(bounded[i] ? build.placed : build.unbounded);
                }
            }
            auto &uses = audit.sources[gfxvk::TextureIdentity(texture)];
            for (size_t i = 0; i < model.placements.size(); ++i) {
                auto &use = uses[model.placements[i].first];
                if (bounded[i]) use.placements.push_back(projected[i]);
                else use.unknown_placement = true;
            }
        })) return;
        ++build.model;
    }
    HLOG("texture audit: catalogued %zu textures across %zu blocks and %zu pooled models, %zu positioned visual uses, %zu conservative",
         audit.sources.size(), blocks.size(), build.models.size(), build.placed, build.unbounded);
    audit.catalog_complete = true;
    build = {};
}

bool Poll() {
    if (!issued) return true;
    const HRESULT status = completion->GetData(nullptr, 0, 0);
    if (status == S_FALSE) return false;
    if (status == S_OK) {
        for (const auto &texture : inFlight) {
            const auto it = resources.find(texture.Get());
            if (it != resources.end() && !it->second.ready) {
                it->second.ready = true;
                ++readyCount;
            }
        }
    } else {
        completion.Reset();
    }
    inFlight.clear();
    issued = false;
    return status == S_OK;
}

void Submit(const Nearby &nearby) {
    if (!settings.bytes_per_frame || resources.size() == readyCount) return;
    // A turn in place keeps the same regional set. Distance only orders work
    // inside it; camera direction never excludes the back of the neighborhood.
    uint64_t remaining = settings.bytes_per_frame;
    std::unordered_set<Texture *> planned;
    std::vector<Resource *> batch;
    for (const auto &region : nearby) {
        for (auto *texture : blocks[region.second].textures) {
            auto &resource = resources.at(texture);
            if (resource.ready || !planned.insert(texture).second) continue;
            if (resource.bytes > remaining) {
                if (resource.bytes > settings.bytes_per_frame) ++state.budget_skipped;
                continue;
            }
            batch.push_back(&resource);
            remaining -= resource.bytes;
        }
    }
    if (batch.empty()) return;
    auto *device = static_cast<IDirect3DDevice9 *>(RenderDevice(9));
    if (!device || (!completion && FAILED(device->CreateQuery(D3DQUERYTYPE_EVENT, completion.GetAddressOf())))) return;
    const auto begin = Clock::now();
    for (auto *resource : batch) {
        resource->texture->PreLoad();
        inFlight.push_back(resource->texture);
    }
    issued = SUCCEEDED(completion->Issue(D3DISSUE_END));
    if (!issued) {
        inFlight.clear();
        completion.Reset();
    }
    ++state.submits;
    state.submitted_bytes += settings.bytes_per_frame - remaining;
    state.last_submit_us = static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count());
}

using VisibilityDemand = std::vector<std::pair<float, Resource *>>;

VisibilityDemand VisibleTextures(const MmlViewCamera &camera, const Nearby &nearby, Clock::time_point now) {
    const float *eye = &camera.world[12];
    const bool visibility = ObserveVisibility();
    const float envelope = visibility ? RenderCameraEnvelope(camera) : settings.radius;
    const bool validCamera = std::isfinite(envelope) && envelope > 0 &&
        std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]);
    const float quality = (audit.settings.flags & MML_TEXTURE_AUDIT_NATIVE_LOD) ? RenderNativeLodQuality() : 0;
    float advance = 0;
    if (validCamera && audit.previous_pose_time != Clock::time_point{}) {
        const auto elapsed = std::chrono::duration<float, std::milli>(now - audit.previous_pose_time).count();
        const auto &previous = audit.previous_eye;
        if (elapsed > 0) {
            float lead = static_cast<float>(audit.settings.upload_ms);
            if (trialEnabled || audit.test_unseen_sources) {
                const auto frames = (audit.settings.bytes_per_batch + kTrialUploadBytes - 1) / kTrialUploadBytes;
                lead = std::max(lead, elapsed * static_cast<float>(frames));
            }
            advance = std::hypot(eye[0] - previous[0], eye[1] - previous[1], eye[2] - previous[2]) *
                (1 + lead / elapsed);
        }
    }
    std::copy_n(eye, 3, audit.previous_eye.begin());
    audit.previous_pose_time = validCamera ? now : Clock::time_point{};

    constexpr float outside = std::numeric_limits<float>::max();
    auto distanceGap = [&](float squared, float radius) {
        if (!std::isfinite(squared) || !std::isfinite(advance)) return -kUnbounded;
        const float reach = radius + advance;
        if (squared > reach * reach) return outside;
        return std::min(advance, std::sqrt(squared) - radius);
    };
    auto distanceToBounds = [&](const auto &bounds) {
        if (!validCamera) return -kUnbounded;
        if constexpr (requires { bounds.unknown; })
            if (bounds.unknown) return -kUnbounded;
        float delta[3];
        for (unsigned axis = 0; axis < 3; ++axis)
            delta[axis] = std::max({0.0f, bounds.lo[axis] - eye[axis], eye[axis] - bounds.hi[axis]});
        const float limit = quality > 0 && bounds.lod_distance > 0 ?
            std::min(envelope, quality * bounds.lod_distance) : envelope;
        const float squared = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
        return distanceGap(squared, std::max(settings.radius, limit));
    };
    auto distanceToRegion = [&](unsigned region, bool pooled) {
        const auto &bounds = blocks[region].bounds;
        if (!validCamera || !std::isfinite(bounds.x) || !std::isfinite(bounds.z) ||
            !std::isfinite(bounds.radius) || bounds.radius < 0) return -kUnbounded;
        // A placement without verified geometry protects the whole block.
        const float radius = pooled ? std::max(settings.radius, envelope) : settings.radius;
        const float dx = bounds.x - eye[0], dz = bounds.z - eye[2];
        return distanceGap(dx * dx + dz * dz, radius + bounds.radius);
    };
    for (auto &entry : resources) entry.second.visibility_gap = outside;
    // Test the inexpensive native neighborhood first. A protected texture can
    // skip its placement geometry for the rest of this frame.
    for (const auto &region : nearby)
        for (auto *texture : blocks[region.second].textures)
            resources.at(texture).visibility_gap = 0;
    for (const auto &block : blocks) {
        for (const auto &[texture, bounds] : block.visibility) {
            auto &gap = resources.at(texture).visibility_gap;
            if (gap > 0) gap = std::min(gap, distanceToBounds(bounds));
        }
    }
    for (auto &entry : resources) {
        auto &resource = entry.second;
        if (resource.visibility_gap <= 0) continue;
        const auto uses = audit.sources.find(resource.audit_identity);
        if (uses == audit.sources.end()) {
            resource.visibility_gap = -kUnbounded;
            continue;
        }
        for (const auto &[region, use] : uses->second) {
            if (!visibility || use.direct || use.unknown_placement)
                resource.visibility_gap = std::min(resource.visibility_gap, distanceToRegion(region, use.unknown_placement));
            if (visibility && use.direct)
                resource.visibility_gap = std::min(resource.visibility_gap, distanceToBounds(use.bounds));
            for (const auto &placement : use.placements) {
                if (resource.visibility_gap <= 0) break;
                resource.visibility_gap = std::min(resource.visibility_gap, distanceToBounds(placement));
            }
            if (resource.visibility_gap <= 0) break;
        }
    }

    VisibilityDemand demand;
    for (auto &entry : resources) {
        auto &resource = entry.second;
        if (!std::isfinite(advance) || !std::isfinite(resource.visibility_gap) || resource.visibility_gap <= advance) {
            resource.last_needed = now;
            if (resource.audit_image == AuditImage::Released)
                demand.emplace_back(resource.visibility_gap, &resource);
        }
    }
    std::sort(demand.begin(), demand.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    return demand;
}

void Review(const Nearby &nearby, const VisibilityDemand &visible, Clock::time_point now) {
    bool pending = false;
    for (auto it = audit.detached.begin(); it != audit.detached.end();) {
        const auto readyAt = it->second.ready_at;
        if (readyAt != Clock::time_point{} && now >= readyAt) {
            Record(MML_TEXTURE_AUDIT_READY, it->first, it->second.bytes);
            it = audit.detached.erase(it);
        } else {
            pending |= readyAt != Clock::time_point{};
            ++it;
        }
    }
    for (auto &entry : resources) {
        auto &resource = entry.second;
        if (resource.audit_image != AuditImage::Queued) continue;
        if (now >= resource.ready_at) {
            resource.audit_image = AuditImage::Resident;
            Record(MML_TEXTURE_AUDIT_READY, resource.audit_identity, resource.bytes);
        } else {
            pending = true;
        }
    }

    const bool covered = audit.catalog_complete && !nearby.empty() && !audit.unknown_overflow &&
        std::all_of(blocks.begin(), blocks.end(), [](const Block &block) {
            return !block.bounds.active || block.scanned;
        });
    TickTrial(now);
    const auto retention = std::chrono::milliseconds(audit.settings.retention_ms);
    if (covered) {
        for (auto &[texture, resource] : resources) {
            if (resource.audit_image != AuditImage::Resident || (!resource.drawn && !audit.test_unseen_sources) ||
                now - resource.last_needed < retention || !Trusted(texture, resource) ||
                resource.bytes > audit.settings.bytes_per_batch) continue;
            // A predicted restore can be followed by directions that never
            // sample the texture. Keep it warm until there is an actual use.
            if (audit.detached.contains(resource.audit_identity) ||
                audit.awaiting_sample.contains(resource.audit_identity)) continue;
            resource.audit_image = AuditImage::Released;
            resource.observed_while_absent = false;
            Record(MML_TEXTURE_AUDIT_RELEASE, resource.audit_identity, resource.bytes);
            OfferTrial(resource);
        }
    }
    if (pending) return;

    uint64_t remaining = audit.settings.bytes_per_batch;
    const auto readyAt = now + std::chrono::milliseconds(audit.settings.upload_ms);
    // Loss of the last active source cancels eligibility. Charge the restore
    // to the same budget before serving normal predictions from nearby blocks.
    for (auto &[identity, restore] : audit.detached) {
        if (restore.ready_at != Clock::time_point{} || restore.bytes > remaining) continue;
        remaining -= restore.bytes;
        restore.ready_at = readyAt;
        audit.awaiting_sample.insert(identity);
        Record(MML_TEXTURE_AUDIT_QUEUE, identity, restore.bytes);
    }
    auto queue = [&](Resource &resource) {
        if (resource.audit_image != AuditImage::Released || resource.bytes > remaining) return;
        remaining -= resource.bytes;
        resource.audit_image = AuditImage::Queued;
        resource.ready_at = readyAt;
        audit.awaiting_sample.insert(resource.audit_identity);
        Record(MML_TEXTURE_AUDIT_QUEUE, resource.audit_identity, resource.bytes);
    };
    // A resource whose ownership became uncertain takes priority over predicted returns.
    for (auto &[texture, resource] : resources)
        if (resource.audit_image == AuditImage::Released &&
            (resource.observed_while_absent || !Trusted(texture, resource))) queue(resource);
    for (const auto &item : visible) queue(*item.second);
}
} // namespace

bool TexturePrefetchWanted() { return owner != nullptr; }
bool TextureAuditWanted() { return audit.settings.size != 0; }

bool TexturePrefetchSet(MmlMod *mod, const MmlTexturePrefetchSettings *request) {
    if (!mod || GetCurrentThreadId() != MainThread() || (owner && owner != mod) || TextureAuditWanted()) return false;
    if (!request) {
        TexturePrefetchModGone(mod);
        return true;
    }
    if (request->size < sizeof(*request) || (request->flags & ~MML_TEXTURE_PREFETCH_CENTER) ||
        !std::isfinite(request->radius) || request->radius <= 0 || request->radius > 10000) return false;
    if (request->flags & MML_TEXTURE_PREFETCH_CENTER)
        for (float coordinate : request->center)
            if (!std::isfinite(coordinate)) return false;
    if (!owner) {
        if (!GeomTextureIndexEnable()) return false;
        MirrorUse(true);
    }
    owner = mod;
    settings = *request;
    return true;
}

namespace {
bool SetTextureAudit(MmlMod *mod, const MmlTextureAuditSettings *request, bool loaderStreaming) {
    if (!mod || GetCurrentThreadId() != MainThread()) return false;
    if (!request) {
        if (owner != mod || !TextureAuditWanted()) return false;
        TexturePrefetchModGone(mod);
        return true;
    }
    if (owner || request->size < offsetof(MmlTextureAuditSettings, flags) || !request->bytes_per_batch || !request->retention_ms ||
        !request->upload_ms || !std::isfinite(request->radius) || request->radius <= 0 || request->radius > 10000)
        return false;
    constexpr uint32_t camera = MML_TEXTURE_AUDIT_CAMERA_RANGE, lod = MML_TEXTURE_AUDIT_NATIVE_LOD;
    const uint32_t flags = request->size >= sizeof(*request) ? request->flags : 0;
    if ((flags & ~(camera | lod)) || ((flags & lod) && !(flags & camera))) return false;
    MmlTexturePrefetchSettings index{};
    index.size = sizeof(index);
    index.radius = request->radius;
    if (!TexturePrefetchSet(mod, &index)) return false;
    audit.settings = {sizeof(MmlTextureAuditSettings), request->bytes_per_batch,
        request->retention_ms, request->upload_ms, request->radius, flags};
    trialEnabled = loaderStreaming ||
        ((flags & camera) && Enabled(L"MML_SDK_TEXTURE_TRIAL") && Enabled(L"MML_DXVK_TEXTURE_TRIAL"));
    trialFailed = false;
    audit.test_unseen_sources = loaderStreaming || ((flags & camera) && Enabled(L"MML_SDK_TEXTURE_UNSEEN"));
    audit.validate_placements = trialEnabled || Enabled(L"MML_PLACEMENT_VALIDATE");
    audit.loader_streaming = loaderStreaming;
    Record(MML_TEXTURE_AUDIT_RESET);
    return true;
}
}

bool TextureAuditSet(MmlMod *mod, const MmlTextureAuditSettings *request) {
    return SetTextureAudit(mod, request, false);
}

bool TextureStreamingStart() {
    auto *device = static_cast<IDirect3DDevice9 *>(RenderDevice(9));
    if (!device) return false;
    ComPtr<IDirect3DTexture9> sample;
    ComPtr<ITextureTrial> backend;
    if (FAILED(device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                     sample.GetAddressOf(), nullptr)) ||
        FAILED(sample.As(&backend)) || !backend->GetAuditId()) {
        Log(MML_LOG_WARN, "host", "texture streaming requires the supplied DXVK d3d9.dll");
        return true;
    }
    constexpr uint32_t flags = MML_TEXTURE_AUDIT_CAMERA_RANGE | MML_TEXTURE_AUDIT_NATIVE_LOD;
    constexpr MmlTextureAuditSettings stream{sizeof(MmlTextureAuditSettings), 24 * 1024 * 1024, 450, 90, 155.0f, flags};
    if (SetTextureAudit(kLoaderOwner, &stream, true))
        HLOG("settings: DXVK texture streaming active");
    else
        Log(MML_LOG_WARN, "host", "texture streaming could not acquire the scene texture service");
    return true;
}

uint32_t TextureAuditRead(MmlMod *mod, MmlTextureAuditEvent *out, uint32_t capacity, uint64_t *dropped) {
    if (mod != owner || !TextureAuditWanted() || GetCurrentThreadId() != MainThread() || (!out && capacity)) return 0;
    if (audit.validate_placements && audit.catalog_complete) {
        unsigned unseen = 0, unverified = 0, observedElsewhere = 0, inRange = 0, distant = 0, distantUnseen = 0;
        uint64_t distantBytes = 0, distantUnseenBytes = 0;
        const auto retention = std::chrono::milliseconds(audit.settings.retention_ms);
        for (const auto &[texture, resource] : resources) {
            const bool inside = !std::isfinite(resource.visibility_gap) || resource.visibility_gap <= 0 ||
                audit.frame_time - resource.last_needed < retention;
            if (!resource.drawn) {
                ++unseen;
                if (!inside && Trusted(texture, resource)) {
                    ++distantUnseen;
                    distantUnseenBytes += resource.bytes;
                }
            } else if (audit.unmapped.contains(texture)) {
                ++observedElsewhere;
            } else if (!Trusted(texture, resource)) {
                ++unverified;
            } else if (inside) {
                ++inRange;
            } else {
                ++distant;
                distantBytes += resource.bytes;
            }
        }
        HLOG("texture audit: coverage unseen=%u unverified=%u observed_elsewhere=%u held=%u distant=%u/%llu distant_unseen=%u/%llu",
             unseen, unverified, observedElsewhere, inRange, distant, distantBytes, distantUnseen, distantUnseenBytes);
    }
    if (dropped) *dropped = audit.dropped;
    const auto count = static_cast<uint32_t>(std::min<size_t>(capacity, audit.events.size()));
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = audit.events.front();
        audit.events.pop_front();
    }
    return count;
}

bool TexturePrefetchState(MmlMod *mod, MmlTexturePrefetchState *out) {
    if (!mod || mod != owner || GetCurrentThreadId() != MainThread() ||
        !out || out->size < sizeof(*out)) return false;
    auto snapshot = state;
    snapshot.size = sizeof(snapshot);
    snapshot.textures = static_cast<uint32_t>(resources.size());
    snapshot.pending = static_cast<uint32_t>(inFlight.size());
    snapshot.ready = static_cast<uint32_t>(readyCount);
    for (const auto &block : blocks) {
        snapshot.active_blocks += block.bounds.active;
        snapshot.indexed_blocks += !block.textures.empty();
        snapshot.scanned_blocks += block.scanned;
    }
    for (const auto &entry : resources) {
        snapshot.indexed_bytes += entry.second.bytes;
        const bool nativeOnly = !entry.second.drawn;
        snapshot.native_only += nativeOnly;
        snapshot.native_ready += nativeOnly && entry.second.ready;
    }
    *out = snapshot;
    return true;
}

void TexturePrefetchFrame(void *scene) {
    ProfScope scope(nullptr, "texture prefetch");
    // Pool frames can be reassigned to another block between native cache ticks.
    visualBlocks.clear();
    audit.last_visual = nullptr;
    Refresh();
    state.last_submit_us = 0;
    const bool canSubmit = Poll();
    if (blocks.empty()) {
        if (TextureAuditWanted()) Review({}, {}, Clock::now());
        return;
    }
    MmlViewCamera camera{};
    const float *eye = settings.center;
    if (!(settings.flags & MML_TEXTURE_PREFETCH_CENTER)) {
        if (!FrameCameraState(scene, &camera)) {
            if (!trialImages.empty()) {
                trialFailed = true;
                TickTrial(Clock::now());
            }
            return;
        }
        eye = &camera.world[12];
    }
    const auto nearby = NearbyBlocks(eye);
    if (TextureAuditWanted()) {
        audit.frame_time = Clock::now();
        Scan(NearbyBlocks(eye, true));
        ScanCatalog();
        const auto visible = VisibleTextures(camera, nearby, audit.frame_time);
        Review(nearby, visible, audit.frame_time);
    } else {
        Scan(nearby);
        if (canSubmit) Submit(nearby);
    }
}

void TexturePrefetchObserve(void *visual, Texture *const *textures, unsigned count) {
    if (!trialDraws.empty()) {
        for (unsigned stage = 0; stage < count; ++stage) ObserveTrialDraw(textures[stage]);
    }
    const int block = visual && !rootBlocks.empty() ? FindBlock(visual) : -1;
    if (block >= 0 && count) {
        if (audit.last_visual != visual) {
            audit.last_visual = visual;
            audit.last_bounded = ObserveVisibility() && MeshStaticTextureRange(visual, &audit.last_range);
        }
        for (unsigned stage = 0; stage < count; ++stage) {
            Index(blocks[block], textures[stage], true, audit.last_bounded ? &audit.last_range : nullptr);
            if (audit.validate_placements && audit.catalog_complete && audit.last_bounded && textures[stage])
                ValidatePlacement(static_cast<unsigned>(block), visual, textures[stage], audit.last_range);
        }
    } else if (TextureAuditWanted()) {
        for (unsigned stage = 0; stage < count; ++stage) {
            auto *texture = textures[stage];
            if (!texture) continue;
            if (ObserveVisibility()) {
                const auto resource = resources.find(texture);
                if (resource != resources.end()) ObserveUse(resource->second, MML_TEXTURE_AUDIT_UNMAPPED);
            }
            MarkUnmapped(texture);
        }
    }
}

void TexturePrefetchReset() {
    ResetTrial(false);
    if (TextureAuditWanted()) Record(MML_TEXTURE_AUDIT_RESET);
    audit.unmapped.clear();
    audit.detached.clear();
    ResetCatalog();
    audit.previous_pose_time = {};
    audit.last_visual = nullptr;
    audit.unknown_overflow = false;
    completion.Reset();
    inFlight.clear();
    issued = false;
    blocks.clear();
    current.clear();
    rootBlocks.clear();
    visualBlocks.clear();
    resources.clear();
    readyCount = 0;
    city = nullptr;
    state = {};
}

void TexturePrefetchModGone(MmlMod *mod) {
    if (owner != mod || !owner) return;
    if (audit.validate_placements)
        HLOG("texture audit: validated %zu placement boxes, %zu mismatches", audit.validated, audit.placement_mismatches);
    ResetTrial(true);
    trialEnabled = false;
    owner = nullptr;
    audit = {};
    TexturePrefetchReset();
    MirrorUse(false);
}
} // namespace host
