#pragma once
#include "mml/mml.h"

namespace host {
inline constexpr const char *kBoneNames[MML_BONE_COUNT] = {
    "pelvis", "back1", "back2", "back3", "neck",
    "r_shoulder", "r_arm", "r_elbow", "r_hand", "l_shoulder", "l_arm", "l_elbow", "l_hand",
    "r_thigh", "r_shin", "r_foot", "l_thigh", "l_shin", "l_foot", "root"
};

// The unnamed joint above either thigh is the pelvis. Its parent anchors
// the pose. Missing named bones keep their slots on every architecture.
template<class Find, class Parent>
bool SkeletonFrames(void *model, void **out, Find find, Parent parent) {
    for (int i = 0; i < MML_BONE_COUNT; ++i)
        if (i != MML_BONE_PELVIS && i != MML_BONE_ROOT) out[i] = find(model, kBoneNames[i]);
    void *thigh = out[MML_BONE_R_THIGH] ? out[MML_BONE_R_THIGH] : out[MML_BONE_L_THIGH];
    void *pelvis = out[MML_BONE_PELVIS] = thigh ? parent(thigh) : nullptr;
    out[MML_BONE_ROOT] = pelvis ? parent(pelvis) : nullptr;
    return pelvis != nullptr;
}
} // namespace host
