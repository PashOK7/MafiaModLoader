// Local frame operations for source engines and the verified Hf1 adapter.
// All LS3D views expire before the next engine callback. Keep only the
// owner and bone index for a bridge pose across rendered frames.
#include "scene.h"
#include "services.h"
#include "skeleton.h"
#include "recovery.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace host::engine {
namespace {
constexpr unsigned on = 1, appliedScale = 4, validQuat = 8, validLocal = 0x10,
                   validWorld = 0x20, validBounds = 0x100, changed = 0x40000000;

bool available() {
    auto *f = world.frames;
    return f && f->size >= offsetof(MmlEngineFrames, local_box) && f->access && f->find && f->children && f->update &&
           f->set_on && f->quat && world.parent;
}
bool view(void *frame, MmlEngineFrame &data) {
    return frame && world.frames->access(frame, &data) && data.local && data.rotation && data.scale && data.flags;
}
void *find(void *f, const char *name) {
    MmlEngineFrame data{};
    return name && view(f, data) ? world.frames->find(f, name) : nullptr;
}
void *parent(void *f) {
    MmlEngineFrame data{};
    return view(f, data) ? world.parent(f) : nullptr;
}

int __stdcall visit(void *frame, void *ctx) {
    auto &list = *static_cast<std::vector<void *> *>(ctx);
    if (frame) list.push_back(frame);
    return 1;
}
bool enumerate(void *f, bool deep, std::vector<void *> &all, int depth = 0) {
    MmlEngineFrame data{};
    if (!view(f, data)) return false;
    std::vector<void *> children;
    world.frames->children(f, visit, &children);
    for (void *child : children) {
        all.push_back(child);
        if (deep && depth < 32 && !enumerate(child, deep, all, depth + 1)) return false;
    }
    return true;
}
bool rotation(const float *q) {
    const float norm = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
    return std::isfinite(norm) && norm >= 1e-6f;
}
bool validWrite(const MmlFramePoseWrite &w, MmlEngineFrame &f) {
    return (w.position || w.rotation) && (!w.position || finite(*w.position)) &&
           (!w.rotation || rotation(w.rotation)) && view(w.frame, f);
}
// Match the SDK's retail SetLocalRotation and SetLocalPosition. Update
// marks descendants dirty even for a translation without a new rotation.
void write(const MmlFramePoseWrite &w, const MmlEngineFrame &f) {
    if (w.rotation) {
        memcpy(f.rotation, w.rotation, 4 * sizeof(float));
        *f.flags = (*f.flags & ~(appliedScale | validLocal | validWorld | validBounds)) | validQuat | changed;
    }
    if (w.position) {
        f.local[12] = w.position->x;
        f.local[13] = w.position->y;
        f.local[14] = w.position->z;
        *f.flags = (*f.flags & ~(validLocal | validWorld | validBounds)) | changed;
    }
}
} // namespace
bool refreshFrame(void *frame, bool parentChanged) {
    MmlEngineFrame data{};
    if (!view(frame, data)) return false;
    if (parentChanged) *data.flags = (*data.flags & ~(validWorld | validBounds)) | changed;
    world.frames->update(frame);
    return true;
}

namespace {
using Bones = std::array<void *, MML_BONE_COUNT>;
void *poseModel(void *h) {
    if (known(h, true)) return world.frame(h);
    MmlPedestrian p{};
    return PedestrianKnown(h) && PedestrianRead(h, &p) && p.spawned ? p.model : nullptr;
}
bool joints(void *h, Bones &bones) {
    void *model = poseModel(h);
    return model && SkeletonFrames(model, bones.data(), find, parent);
}
int skeleton(void *human, MmlBone *out, int max) {
    int count = 0;
    if (!attempt([&] {
        Bones bones{};
        if (!joints(human, bones)) return;
        for (int i = 0; out && i < std::min<int>(max, MML_BONE_COUNT); ++i) {
            auto &b = out[i];
            b = {};
            b.name = kBoneNames[i];
            b.frame = bones[i];
            if (!b.frame) continue;
            MmlEngineFrame data{};
            if (!view(b.frame, data) || !matrix(b.frame, b.world)) return;
            memcpy(b.pos, data.local + 12, sizeof b.pos);
            memcpy(b.rot, data.rotation, sizeof b.rot);
        }
        count = MML_BONE_COUNT;
    })) return 0;
    return count;
}

struct Owned { void *human, *model; };
std::vector<Owned> models, dirty;
struct LastPose : Owned {
    ULONGLONG at;
    float world[MML_BONE_COUNT][16];
};
std::vector<LastPose> drawn;
bool gathered;
void gather() {
    if (gathered) return;
    models.clear();
    void *const *items = nullptr;
    const auto count = world.actors(&items);
    if (!items || count > 1000000) return;
    for (unsigned i = 0; i < count; ++i) {
        if (items[i] && isPerson(world.type(items[i])))
            if (void *model = world.frame(items[i])) models.push_back({items[i], model});
    }
    if (EnginePedestriansReady()) for (void *e : PedestrianElements()) {
        MmlPedestrian p{};
        if (PedestrianRead(e, &p) && p.spawned && p.model) models.push_back({e, p.model});
    }
    gathered = true;
}
Owned ownerOf(void *frame) {
    gather();
    for (int i = 0; i < 16 && frame; ++i, frame = parent(frame))
        for (const auto &o : models) if (o.model == frame) return o;
    return {};
}
bool setBone(void *frame, const float *rot, const float *pos) {
    float q[4]{};
    if (rot) {
        const float n = std::sqrt(rot[0]*rot[0] + rot[1]*rot[1] + rot[2]*rot[2] + rot[3]*rot[3]);
        if (!std::isfinite(n) || n <= 1e-6f) return false;
        for (int i = 0; i != 4; ++i) q[i] = rot[i] / n;
    }
    MmlVec3 p = pos ? xyz(vector3(pos)) : MmlVec3{};
    MmlFramePoseWrite w{frame, pos ? &p : nullptr, rot ? q : nullptr};
    MmlEngineFrame data{};
    if (!validWrite(w, data)) return false;
    const auto owner = ownerOf(frame);
    write(w, data);
    if (!owner.model) return refreshFrame(frame, false);
    rememberPose(owner.human, owner.model);
    return true;
}

struct Held {
    void *person, *model;
    int index;
    ULONGLONG until;
    bool orient, translate;
    float q[4], pos[3];
};
std::vector<Held> held;

Json describe(const MmlBone &b) {
    if (!b.frame) return {{"name", b.name}, {"frame", nullptr}};
    auto vec = [](const float *p, int n = 3) {
        Json v = Json::array();
        for (int i = 0; i != n; ++i) v.push_back(std::round(p[i] * 10000.0) / 10000.0);
        return v;
    };
    return {{"name", b.name}, {"frame", hex(b.frame)}, {"world_pos", vec(b.world + 12)},
            {"rot", vec(b.rot, 4)}, {"pos", vec(b.pos)}, {"x_axis", vec(b.world)},
            {"y_axis", vec(b.world + 4)}, {"z_axis", vec(b.world + 8)}};
}
} // namespace
void *poseOwnerModel(void *h) { return poseModel(h); }
void rememberPose(void *h, void *model) {
    if (std::none_of(dirty.begin(), dirty.end(), [&](const Owned &o) { return o.model == model; }))
        dirty.push_back({h, model});
}
void setJoint(void *frame, const V3 *pos, const Q *rot) {
    MmlEngineFrame f{};
    if (!view(frame, f)) return;
    MmlVec3 p = pos ? xyz(*pos) : MmlVec3{};
    write({frame, pos ? &p : nullptr, rot ? &rot->w : nullptr}, f);
}
const float *jointLocal(void *frame) {
    MmlEngineFrame f{};
    return view(frame, f) ? f.local : nullptr;
}

bool placeFrame(void *frame, const V3 *pos, const Q *rot, const V3 *scale) {
    MmlEngineFrame f{};
    if (!view(frame, f)) return false;
    MmlVec3 p = pos ? xyz(*pos) : MmlVec3{};
    if (pos && !finite(p)) return false;
    float q[4]{};
    if (rot) {
        const float n = std::sqrt(rot->w*rot->w + rot->x*rot->x + rot->y*rot->y + rot->z*rot->z);
        if (!std::isfinite(n) || n <= 1e-9f) return false;
        q[0] = rot->w/n; q[1] = rot->x/n; q[2] = rot->y/n; q[3] = rot->z/n;
    }
    if (scale && !finite(xyz(*scale))) return false;
    write({frame, pos ? &p : nullptr, rot ? q : nullptr}, f);
    if (scale) {
        f.scale[0] = scale->x; f.scale[1] = scale->y; f.scale[2] = scale->z;
        *f.flags = (*f.flags & 0xBFFFFEC3u) | changed | validQuat;
    }
    world.frames->update(frame);
    return true;
}

void forgetActor(void *actor) {
    std::erase_if(held, [&](const Held &h) { return h.person == actor; });
    auto owned = [&](const Owned &o) { return o.human == actor; };
    std::erase_if(models, owned);
    std::erase_if(dirty, owned);
    std::erase_if(drawn, owned);
}

void clearPoses() {
    held.clear();
    dirty.clear();
    drawn.clear();
    models.clear();
    gathered = false;
}
void beforePoses() {
    if (ready()) AnimsBeforeRender();
    if (held.empty() || !ready()) return;
    const auto now = GetTickCount64();
    std::erase_if(held, [&](const Held &h) {
        if (now >= h.until) return true;
        bool applied = false;
        return !attempt([&] {
            if (poseModel(h.person) != h.model) return;
            Bones bones{};
            if (joints(h.person, bones))
                applied = setBone(bones[h.index], h.orient ? h.q : nullptr, h.translate ? h.pos : nullptr);
        }) || !applied;
    });
}
void flushPoses() {
    const auto now = GetTickCount64();
    std::erase_if(drawn, [now](const LastPose &p) { return now - p.at > 500; });
    for (const auto &o : dirty) attempt([&] {
        if (poseModel(o.human) != o.model || !refreshFrame(o.model, false)) return;
        // A handover requested on the next tick needs the pose actually rendered,
        // before the animation machine wrote its next set of local transforms.
        Bones bones{};
        if (!SkeletonFrames(o.model, bones.data(), find, parent)) return;
        LastPose pose{o, now, {}};
        for (int i = 0; i != MML_BONE_COUNT; ++i)
            if (bones[i] && !matrix(bones[i], pose.world[i])) return;
        for (auto &p : drawn) if (p.human == o.human) { p = pose; return; }
        drawn.push_back(pose);
    });
    dirty.clear();
    models.clear();
    gathered = false;
}

bool poseMethod(const std::string &method, const Json &args, Json &out, const char *&err) {
    if (!ready() || !available()) return false;
    auto fail = [&](const char *why) { err = why; return false; };
    const bool walker = args.contains("pedestrian");
    void *h = walker ? resolve({{"actor", args.at("pedestrian")}}) : resolve(args);
    if (walker && !PedestrianKnown(h)) return fail("invalid pedestrian");
    MmlBone b[MML_BONE_COUNT]{};
    if (!skeleton(h, b, MML_BONE_COUNT)) return fail("no current human skeleton");
    if (method == "human.skeleton") {
        Json list = Json::array();
        for (const auto &bone : b) list.push_back(describe(bone));
        out = {{"actor", hex(h)}, {"bones", std::move(list)}};
        return true;
    }
    const int ms = std::clamp(args.value("ms", 3000), 0, 600000);
    const auto end = GetTickCount64() + ms;
    const bool clear = args.value("clear", false);
    void *model = nullptr;
    if (!attempt([&] { model = poseModel(h); }) || !model) return fail("no current model");
    std::vector<Held> batch;
    if (args.contains("bones")) {
        const auto &parts = args["bones"];
        if (!parts.is_object()) return fail("expected named bones");
        for (auto it = parts.begin(); it != parts.end(); ++it) {
            int k = 0;
            while (k < MML_BONE_COUNT && it.key() != b[k].name) ++k;
            if (k == MML_BONE_COUNT || !b[k].frame) return fail("no such bone on this model");
            const auto &v = it.value();
            Held x{h, model, k, end, v.contains("rot"), v.contains("pos"), {}, {}};
            if (x.orient) {
                if (!v["rot"].is_array() || v["rot"].size() != 4) return fail("expected a quaternion");
                for (int i = 0; i < 4; ++i) x.q[i] = v["rot"][i].get<float>();
                if (!rotation(x.q)) return fail("invalid quaternion");
            }
            if (x.translate) {
                if (!v["pos"].is_array() || v["pos"].size() != 3) return fail("expected a local position");
                for (int i = 0; i < 3; ++i) x.pos[i] = v["pos"][i].get<float>();
                if (!finite(xyz(vector3(x.pos)))) return fail("invalid position");
            }
            if (!x.orient && !x.translate) return fail("expected pos or rot");
            batch.push_back(x);
        }
    }
    std::erase_if(held, [&](const Held &x) {
        return x.person == h && (clear || std::any_of(batch.begin(), batch.end(),
            [&](const Held &y) { return y.index == x.index; }));
    });
    if (!clear && ms) held.insert(held.end(), batch.begin(), batch.end());
    out = {{"actor", hex(h)}, {"ms", ms}, {"held", batch.size()}, {"poses_held", held.size()}};
    return true;
}

void installFrames(MmlHost &api) {
    if (!available()) return;
    api.human_skeleton = [](MmlMod *m, void *human, MmlBone *out, int max) {
        return valid(m) ? skeleton(human, out, max) : 0;
    };
    api.bone_set = [](MmlMod *m, void *f, const float *q, const float *p) -> int {
        bool ok = false;
        return valid(m) && attempt([&] { ok = setBone(f, q, p); }) && ok;
    };
    api.frame_local_pose = [](MmlMod *m, void *f, MmlFrameLocalPose *p) -> int {
        bool ok = false;
        return valid(m) && f && p && p->size >= sizeof *p && attempt([&] {
            MmlEngineFrame d{};
            float w[16];
            if (!view(f, d) || !matrix(f, w)) return;
            const auto q = QuatOf(M3::FromWorld(d.local));
            if (!finite(xyz(vector3(d.local + 12))) || !finite(xyz(vector3(d.scale)))) return;
            *p = {sizeof *p, xyz(vector3(d.local + 12)), xyz(vector3(d.scale)), {q.w, q.x, q.y, q.z}};
            ok = true;
        }) && ok;
    };
    api.frame_local_write = [](MmlMod *m, void *f, const MmlVec3 *p, const float *q) -> int {
        MmlFramePoseWrite w{f, p, q};
        MmlEngineFrame data{};
        bool ok = false;
        return valid(m) && attempt([&] {
            if (validWrite(w, data)) { write(w, data); ok = true; }
        }) && ok;
    };
    api.frame_refresh = [](MmlMod *m, void *f, int changedParent) -> int {
        bool ok = false;
        return valid(m) && attempt([&] { ok = refreshFrame(f, changedParent != 0); }) && ok;
    };
    api.frame_is_on = [](MmlMod *m, void *f) { return valid(m) ? FrameIsOn(f) : -1; };
    api.frame_set_on = [](MmlMod *m, void *f, int visible) -> int {
        return valid(m) && FrameSetOn(f, visible != 0);
    };
    api.frame_info = [](MmlMod *m, void *f, MmlFrameInfo *info) -> int {
        MmlEngineFrame d{};
        bool ok = false;
        return valid(m) && info && info->size >= sizeof *info && attempt([&] {
            if (!view(f, d)) return;
            *info = {sizeof *info, d.type, world.name(f), {}};
            memcpy(info->rotation, d.rotation, sizeof info->rotation);
            ok = true;
        }) && ok;
    };
    api.frame_find_child = [](MmlMod *m, void *f, const char *name) -> void * {
        void *child = nullptr;
        return valid(m) && attempt([&] { child = find(f, name); }) ? child : nullptr;
    };
    api.frame_children = [](MmlMod *m, void *f, int deep, void **out, int cap) {
        std::vector<void *> list;
        bool ok = false;
        if (!valid(m) || cap < 0 || (cap && !out) ||
            !attempt([&] { ok = enumerate(f, deep != 0, list); }) || !ok) return 0;
        const int count = static_cast<int>(list.size());
        if (out) std::copy_n(list.begin(), std::min(cap, count), out);
        return count;
    };
    api.frame_local_scale = [](MmlMod *m, void *f, const MmlVec3 *scale) -> int {
        bool ok = false;
        return valid(m) && scale && finite(*scale) && attempt([&] {
            MmlEngineFrame data{};
            float w[16];
            if (!view(f, data) || !matrix(f, w)) return;
            memcpy(data.scale, scale, sizeof *scale);
            *data.flags = (*data.flags & ~(appliedScale | validLocal | validWorld | validBounds)) | validQuat | changed;
            ok = true;
        }) && ok;
    };
    api.frame_quat_from_matrix = [](MmlMod *m, const float *mat, float *q) -> int {
        return valid(m) && mat && q && attempt([&] { world.frames->quat(q, mat); });
    };
    api.frame_pose_batch = [](MmlMod *m, void *root, const MmlFramePoseWrite *writes, int n) -> int {
        if (!valid(m) || !root || !writes || n < 1 || n > 256) return 0;
        bool ok = false;
        return attempt([&] {
            MmlEngineFrame data[256], model{};
            if (!view(root, model)) return;
            for (int i = 0; i != n; ++i) if (!validWrite(writes[i], data[i])) return;
            for (int i = 0; i != n; ++i) write(writes[i], data[i]);
            world.frames->update(root);
            ok = true;
        }) && ok;
    };
}
} // namespace host::engine

namespace host {
int FrameIsOn(void *f) {
    MmlEngineFrame d{};
    int visible = -1;
    engine::attempt([&] { if (engine::view(f, d)) visible = (*d.flags & engine::on) != 0; });
    return visible;
}
int FrameSetOn(void *f, bool visible) {
    const int before = FrameIsOn(f);
    return before >= 0 && ((before != 0) == visible || engine::attempt([&] { engine::world.frames->set_on(f, visible); }));
}
bool HumanLastPose(void *human, float world[][16], unsigned maxAgeMs) {
    if (!human || !world || !engine::ready()) return false;
    const auto now = GetTickCount64();
    for (const auto &pose : engine::drawn) {
        if (pose.human != human || now - pose.at > maxAgeMs) continue;
        void *model = nullptr;
        if (!engine::attempt([&] { model = engine::poseModel(human); }) || model != pose.model) return false;
        memcpy(world, pose.world, sizeof pose.world);
        return true;
    }
    return false;
}
bool HumanBones(void *human, void **frames) {
    if (!engine::ready() || !engine::available() || !frames) return false;
    engine::Bones bones{};
    bool ok = false;
    if (!engine::attempt([&] { ok = engine::joints(human, bones); }) || !ok) return false;
    std::copy(bones.begin(), bones.end(), frames);
    return true;
}
bool HumanPosable(void *human) {
    void *model = nullptr;
    return engine::ready() && engine::attempt([&] { model = engine::poseModel(human); }) && model;
}
} // namespace host
