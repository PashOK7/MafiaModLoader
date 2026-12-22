#include "host.h"
#ifndef MML_ENGINE_PORT
#include "mml/game/game.h"
#endif
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace host {
namespace {

#ifndef MML_ENGINE_PORT
constexpr int kVtUpdate = 0x18 / sizeof(void *), kVtSetOn = 0x24 / sizeof(void *);
constexpr uint32_t kVisible = 1;
bool Finite(const MmlVec3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
bool RotationValid(const float *q) {
    const float norm = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    return std::isfinite(norm) && norm >= 1e-6f;
}

template <class F> bool Guarded(F &f) {
    __try { f(); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

#endif
struct Lifetime { void *frame; bool alive = true; };
struct VisibilityRule { MmlMod *owner; std::shared_ptr<Lifetime> frame; int view, state; };
struct PriorState { std::shared_ptr<Lifetime> frame; int state; };
std::recursive_mutex g_mutex;
std::vector<VisibilityRule> g_rules;
std::unordered_map<void *, std::shared_ptr<Lifetime>> g_watched;
std::atomic<bool> g_hasRules = false;

void FrameGone(void *frame, void *) {
    std::lock_guard lock(g_mutex);
    auto lifetime = g_watched.find(frame);
    if (lifetime == g_watched.end()) return;
    lifetime->second->alive = false;
    std::erase_if(g_rules, [frame](const VisibilityRule &rule) { return rule.frame->frame == frame; });
    g_watched.erase(lifetime);
    g_hasRules = !g_rules.empty();
}

void ReleaseUnusedWatch(const std::shared_ptr<Lifetime> &lifetime) {
    // The registry and this argument are the last references when no rule or draw needs it.
    if (!lifetime->alive || lifetime.use_count() != 2) return;
    std::string ignored;
    FrameWatch(kLoaderVisibility, lifetime->frame, nullptr, nullptr, false, &ignored);
    g_watched.erase(lifetime->frame);
}

void RemoveRule(std::vector<VisibilityRule>::iterator &it) {
    const auto lifetime = it->frame;
    it = g_rules.erase(it);
    ReleaseUnusedWatch(lifetime);
    g_hasRules = !g_rules.empty();
}

void ApplyRules(int view, std::vector<PriorState> &prior) {
    std::lock_guard lock(g_mutex);
    for (auto it = g_rules.rbegin(); it != g_rules.rend(); ++it) {
        const auto &rule = *it;
        if (rule.view != view) continue;
        if (std::any_of(prior.begin(), prior.end(), [&](const PriorState &p) { return p.frame == rule.frame; })) continue;
        void *frame = rule.frame->frame;
        const int before = FrameIsOn(frame);
        if (before < 0) continue;
        prior.push_back({rule.frame, before});
        if (before != rule.state) FrameSetOn(frame, rule.state != 0);
    }
}

void RestoreRules(std::vector<PriorState> &prior) {
    std::lock_guard lock(g_mutex);
    while (!prior.empty()) {
        auto saved = std::move(prior.back());
        prior.pop_back();
        if (saved.frame->alive) FrameSetOn(saved.frame->frame, saved.state != 0);
        ReleaseUnusedWatch(saved.frame);
    }
}

int DrawScoped(RenderFn draw, void *driver, void *scene, std::vector<PriorState> &prior) {
    __try { return draw(driver, scene); }
    __finally { RestoreRules(prior); }
}

} // namespace

#ifndef MML_ENGINE_PORT
void *FrameParent(void *frame) {
    if (!frame) return nullptr;
    __try { return game::at<void *>(frame, game::kFrameParent); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int FrameLocalPose(void *frame, MmlFrameLocalPose *pose) {
    if (!game::g_exe || !frame || !pose) return 0;
    __try {
        if (pose->size < sizeof *pose) return 0;
        game::WorldMatrix(frame);
        const auto *local = &game::at<float>(frame, game::kFrameLocal);
        const Q q = QuatOf(M3::FromWorld(local));
        *pose = {sizeof *pose, {local[12], local[13], local[14]}, game::at<MmlVec3>(frame, game::kFrameScale),
                 {q.w, q.x, q.y, q.z}};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FrameLocalWrite(void *frame, const MmlVec3 *position, const float rotation[4]) {
    if (!frame || (!position && !rotation)) return 0;
    __try {
        if (position && !Finite(*position)) return 0;
        if (rotation) {
            if (!RotationValid(rotation)) return 0;
            game::SetLocalRotation(frame, {rotation[0], rotation[1], rotation[2], rotation[3]});
        }
        if (position) game::SetLocalPosition(frame, {position->x, position->y, position->z});
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FrameInfo(void *frame, MmlFrameInfo *info) {
    if (!frame || !info) return 0;
    __try {
        if (info->size < sizeof *info) return 0;
        const Q q = game::at<Q>(frame, game::kFrameRot);
        *info = {sizeof *info, game::at<uint32_t>(frame, game::kFrameType),
                 game::at<const char *>(frame, game::kFrameName), {q.w, q.x, q.y, q.z}};
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FrameWorldToParent(void *frame, const MmlVec3 *world, MmlVec3 *local) {
    if (!game::g_exe || !frame || !world || !local) return 0;
    __try {
        if (!Finite(*world)) return 0;
        const V3 p = game::ToParentPoint(frame, {world->x, world->y, world->z});
        const MmlVec3 result{p.x, p.y, p.z};
        if (!Finite(result)) return 0;
        *local = result;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void *FrameFindChild(void *frame, const char *name) {
    if (!frame || !name) return nullptr;
    __try { return game::FindChild(frame, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

int FrameChildren(void *frame, bool descendants, void **out, int capacity) {
    if (!frame || capacity < 0 || (!out && capacity)) return 0;
    std::vector<void *> children;
    auto read = [&] {
        if (descendants) game::EnumFramesDeep(frame, &children);
        else game::EnumFrames(frame, &children);
        if (capacity) std::copy_n(children.begin(), std::min<size_t>(capacity, children.size()), out);
    };
    return Guarded(read) ? static_cast<int>(children.size()) : 0;
}

int FrameLocalScale(void *frame, const MmlVec3 *scale) {
    if (!frame || !scale) return 0;
    __try {
        if (!Finite(*scale)) return 0;
        game::WorldMatrix(frame);
        game::at<MmlVec3>(frame, game::kFrameScale) = *scale;
        auto &flags = game::at<uint32_t>(frame, game::kFrameFlags);
        flags &= ~(game::kFlagScaled | game::kFlagLocalBuilt | game::kFlagWorldValid | game::kFlagBoundValid);
        flags |= game::kFlagRotValid | game::kFlagConstructed;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FrameQuatFromMatrix(const float matrix[16], float quat[4]) {
    if (!matrix || !quat || !game::g_ls3d) return 0;
    using Make = void(__stdcall *)(float *, const float *);
    static const auto make = reinterpret_cast<Make>(
        GetProcAddress(GetModuleHandleW(L"LS3DF.dll"), "?Make@S_quat@@QAGXABUS_matrix@@@Z"));
    if (!make) return 0;
    __try {
        make(quat, matrix);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FramePoseBatch(void *root, const MmlFramePoseWrite *writes, int count) {
    if (!root || !writes || count <= 0 || count > 256) return 0;
    __try {
        for (int i = 0; i < count; ++i) {
            const auto &write = writes[i];
            if (!write.frame || (!write.position && !write.rotation) ||
                (write.position && !Finite(*write.position)) ||
                (write.rotation && !RotationValid(write.rotation))) return 0;
        }
        for (int i = 0; i < count; ++i) {
            const auto &write = writes[i];
            if (write.rotation) game::SetLocalRotation(write.frame, {write.rotation[0], write.rotation[1], write.rotation[2], write.rotation[3]});
            if (write.position) game::SetLocalPosition(write.frame, {write.position->x, write.position->y, write.position->z});
        }
        return FrameRefresh(root, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FrameRefresh(void *frame, bool parentChanged) {
    if (!frame) return 0;
    __try {
        if (parentChanged) {
            auto &flags = game::at<uint32_t>(frame, game::kFrameFlags);
            flags = (flags & ~(game::kFlagWorldValid | game::kFlagBoundValid)) | game::kFlagConstructed;
        }
        using Update = void(__stdcall *)(void *);
        reinterpret_cast<Update>((*reinterpret_cast<void ***>(frame))[kVtUpdate])(frame);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

int FrameIsOn(void *frame) {
    if (!frame) return -1;
    __try { return (game::at<uint32_t>(frame, game::kFrameFlags) & kVisible) != 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

int FrameSetOn(void *frame, bool on) {
    if (!frame) return 0;
    __try {
        auto flag = game::at<uint32_t>(frame, game::kFrameFlags) & kVisible;
        if ((flag != 0) != on) {
            using SetOn = void(__stdcall *)(void *, bool);
            reinterpret_cast<SetOn>((*reinterpret_cast<void ***>(frame))[kVtSetOn])(frame, on);
        }
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

#else
// Source ports call us on both sides of their outer render. The frame
// lifetime watch remains active during nested draws and owners' callbacks.
static std::vector<PriorState> mainVisibility;
void EngineVisibilityBegin() {
    if (g_hasRules) ApplyRules(0, mainVisibility);
}
void EngineVisibilityEnd() {
    if (!mainVisibility.empty()) RestoreRules(mainVisibility);
}
#endif

int FrameViewOn(MmlMod *mod, void *frame, int view, int state, std::string *error) {
    if (!frame || view < 0 || state < -1 || state > 1 || (view > 0 && !ViewOwns(mod, view))) {
        *error = "expected a frame, main or owned view, and inherit/hide/show state";
        return 0;
    }
    std::lock_guard lock(g_mutex);
    auto existing = std::find_if(g_rules.begin(), g_rules.end(), [&](const VisibilityRule &r) {
        return r.owner == mod && r.view == view && r.frame->frame == frame;
    });
    if (state < 0) {
        if (existing != g_rules.end()) RemoveRule(existing);
        return 1;
    }
    auto watched = g_watched.find(frame);
    if (watched == g_watched.end()) {
        if (!FrameWatch(kLoaderVisibility, frame, FrameGone, nullptr, false, error)) return 0;
        watched = g_watched.emplace(frame, std::make_shared<Lifetime>(Lifetime{frame})).first;
    }
    if (existing != g_rules.end()) g_rules.erase(existing);
    g_rules.push_back({mod, watched->second, view, state});
    g_hasRules = true;
    return 1;
}

void FrameViewRemove(MmlMod *mod, int view) {
    std::lock_guard lock(g_mutex);
    for (auto it = g_rules.begin(); it != g_rules.end();) {
        if (it->owner == mod && (!view || it->view == view)) RemoveRule(it);
        else ++it;
    }
}

int RenderWithVisibility(int view, RenderFn draw, void *driver, void *scene) {
    if (!g_hasRules) return draw(driver, scene);
    std::vector<PriorState> prior;
    ApplyRules(view, prior);
    return DrawScoped(draw, driver, scene, prior);
}

} // namespace host
