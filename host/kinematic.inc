// Same owner, validity and sector update rules on all engines.
// Include inside namespace host with the native placement and eligibility helpers in scope.
int HumanKinematic(MmlMod *mod, void *human, bool enabled) {
    if (GetCurrentThreadId() != MainThread() || !mod || !human) return 0;
    auto found = g_kinematic.find(human);
    if (found != g_kinematic.end() && found->second.owner != mod) return 0;
    if (!enabled) { g_kinematic.erase(human); return 1; }
    if (!KinematicOnFoot(human) || !EnsureKinematicHooks()) return 0;
    g_kinematic.try_emplace(human, KinematicControl{mod});
    return 1;
}

int HumanKinematicMove(MmlMod *mod, void *human, const MmlVec3 *point) {
    if (GetCurrentThreadId() != MainThread() || !point || !std::isfinite(point->x) ||
        !std::isfinite(point->y) || !std::isfinite(point->z)) return 0;
    auto found = g_kinematic.find(human);
    if (found == g_kinematic.end() || found->second.owner != mod || !KinematicOnFoot(human)) return 0;
    const ULONGLONG now = GetTickCount64();
    const bool updateSector = now - found->second.sectorUpdate >= 500;
    if (updateSector) found->second.sectorUpdate = now;
    return PlaceKinematic(human, point, updateSector);
}

void ControlKinematicModGone(MmlMod *mod) {
    for (auto it = g_kinematic.begin(); it != g_kinematic.end();) {
        if (it->second.owner == mod) it = g_kinematic.erase(it);
        else ++it;
    }
}
