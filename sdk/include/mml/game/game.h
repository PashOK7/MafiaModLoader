// Native layouts of Mafia's Game.exe and LS3DF.dll, and the calls into them. The addresses differ between the game's
// builds (1.0, 1.2): they come from game_build.h (game::Exe(), game::Ls3d()), set by game::Detect. The layouts here
// are the same in both builds. Every address and layout was checked in our own disassembly (see MODLOG.md,
// docs/VERSIONS.md).
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "game_build.h"
#include "mathx.h"

extern "C" {   // (kernel32's, as windows.h declares them: TextUtf8 below, without windows.h in a header)
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int code_page, unsigned long flags, const char *str,
                                                        int len, wchar_t *wide, int wide_len);
__declspec(dllimport) int __stdcall WideCharToMultiByte(unsigned int code_page, unsigned long flags, const wchar_t *wide,
                                                        int wide_len, char *str, int len, const char *default_char,
                                                        int *used_default);
}

namespace game {

constexpr uint32_t kTestLineSolid    = 0x600000;  // flags the bullet code uses (exclusion mask, 0x20 is always added)

struct RayStats { unsigned rays, hits; V3 lastFrom, lastTo, lastHit, lastNormal; uint32_t lastPrimFlags; };
inline RayStats g_rayStats{};
inline uint32_t g_rayFlags = kTestLineSolid;

// I3D_frame
constexpr int kFrameWorld  = 0x10;   // float[16], row-major, translation in [12..14]
constexpr int kFrameLocal  = 0x50;   // float[16]
constexpr int kFrameScale  = 0x90;   // float[3]
constexpr int kFrameRot    = 0x9C;   // quat w,x,y,z
constexpr int kFrameFlags  = 0xAC;
constexpr int kFrameWorldScale = 0x114; // cached mean world scale, UpdateWMatrixProc writes it in both builds
constexpr int kFrameName   = 0x100;
constexpr int kFrameParent = 0x120;
constexpr int kFrameType   = 0x110;
// A scene's sectors (I3D_scene's constructor, both builds): +0x210 the primary sector (the world's top frame), +0x214
// the backdrop sector (the sky, its sun and flares: drawn first, from the camera's view without its place), +0x218
// the omni sector, +0x21C the near sector; each sector's +0x214 is its scene.
constexpr int kSectorScene = 0x214, kScenePrimary = 0x210, kSceneBackdrop = 0x214;
constexpr int kModelFile   = 0x154;  // a model frame's (type 9) file, as its Open was given it ("Models\\Tommy.i3d"), or null
constexpr uint32_t kFlagScaled = 0x4, kFlagRotValid = 0x8, kFlagLocalBuilt = 0x10, kFlagWorldValid = 0x20,
                   kFlagBoundValid = 0x100, kFlagConstructed = 0x40000000;
constexpr int kVtFindChild = 0x38;   // stdcall(I3D_frame* this, const char* name, uint flags) -> I3D_frame*

// C_actor / C_human
constexpr int kActorType  = 0x10;
// The act state (both builds): 0 ticked by C_game::Tick, 1 asleep (out of the player's sector), 2 its program
// reached END (C_program::ClearAfterEnd): out of C_game's lists, never ticked again (SetActState never leaves 2;
// C_actor::Rebirth makes it 0 but puts it into no list: knowledge/notes/game.md).
constexpr int kActorActState = 0x1C;
constexpr int kActStateTicked = 0, kActStateAsleep = 1, kActStateEnded = 2;
constexpr int kActorPos   = 0x24;
constexpr int kActorFacing = 0x30;   // V3, horizontal facing direction
constexpr int kActorAlive = 0x5D;
constexpr int kActorDead  = 0x5E;
constexpr int kActorFrame = 0x68;
constexpr int kHumanHealth = 0x644;
constexpr int kHumanHealthMax = 0x604;   // (the properties' maxima: +0x600..; the current ones +0x640..)
// G_Inventory, embedded at C_human +0x480 (both builds): +0x08 the extra items' count, +0x20 the item in the hand,
// +0x30 five belt slots, +0x80 the coat's (a big weapon), +0x90 four extra items, +0xD0 the one put away in a car;
// each an S_GameItem of 0x10 bytes: u16 id (0: empty), u16, u32 rounds in it, u32 in reserve, u32.
// The console message flag at +0xE0 and three padding bytes complete the 0xE4-byte inventory.
constexpr int kHumanInventory = 0x480;
// The fall (C_human::MovementIntern, both builds): the state +0x40C (game_build.h humanState) is 3 while he is in the
// air; each frame the fall's speed +0x418 (m/s, down) grows by 9.81 t; on landing the state turns 1 and a speed of 8
// or more hurts him (a hit of type 6, (speed - 2) * 10).
constexpr int kHumanFallSpeed = 0x418, kHumanStateAir = 3;
// humanActions dispatches to MovementIntern in these states. Other states can still move
// the actor through animation tracks, so its rendered or native position is not a velocity source.
constexpr int kHumanStateStand = 1, kHumanStateMove = 2, kHumanStateRunJump = 11;
constexpr int kHumanMoveVector = 0x420, kHumanPreviousMoveVector = 0x430, kHumanMoveBlend = 0x43C;
// PersonAnim (1.2 0x573E50, 1.0 0x4942C0) stores the sampled end-of-track lift at this +0x1DC.
// Disassembly: EBP=this+0xBC, FSTP [EBP+0x120]. A physical body's get-up must not climb that remote sample.
constexpr int kHumanTrackLift = 0x1DC;
// C_animations_machine_de_luxe: verified SetAnim/Tick/Reset in both builds, 2026-11-08.
// Root-motion track indices are separate from the model's skeletal cross-fade.
constexpr int kAnimTrack = 0x2C, kAnimPreviousTrack = 0x80, kAnimTrackOffset = 0x114;

// C_mission / C_game
constexpr int kMissionGame = 0x24;
// The road network (both builds): C_roads at C_mission +0x30 (what C_sledovacka +0x20 takes); its nodes a vector
// at +0x18 (begin) / +0x1C (end) of 0x18-byte nodes, the position (x, y, z) first; Exe().roadsNearNode finds one.
constexpr int kMissionRoads = 0x30, kRoadsNodes = 0x18, kRoadsNodesEnd = 0x1C, kRoadNodeSize = 0x18;
constexpr int kMissionScene = 0x10;   // I3D_scene* the game renders each frame (found with `rstat`)
// The pedestrians' web (check.bin; both builds, C_web_path::LoadNodes 1.2 0x54A8C0, 1.0 0x608CF0, the same code; host
// world.web, web_nodes): C_web_path at C_mission +0x2C, its nodes an array at +0x04 of 0x1E-byte records, their count
// at +0x0C; the nodes are sorted by x (GetNearNode's binary search). A node: its position f32[3], +0x0C its kind's
// bits (u16: GetNearNode's mask; 0x4000 leaves it out of the search), +0x0E its id (u16, FindNodeID's), +0x18 its
// links (a block of kWebLinkSize-byte records: {u16 the other node's index, u16 flags (0x80 one way: FlipOneWay),
// f32 the cost}), +0x1D their count (u8). The file's records are read whole; +0x18 is then the game's own block.
constexpr int kMissionWeb = 0x2C, kWebNodes = 0x04, kWebNodeCount = 0x0C, kWebNodeSize = 0x1E;
constexpr int kWebNodeKind = 0x0C, kWebNodeId = 0x0E, kWebNodeLinks = 0x18, kWebNodeLinkCount = 0x1D, kWebLinkSize = 8;
constexpr uint16_t kWebLinkOneWay = 0x80, kWebKindHidden = 0x4000;
// The items' table (tables\predmety.def; Exe().items: the records, their count 4 bytes after; game_build.h): 188-byte
// records, an item's id its index; the rounds a magazine holds and its usual reserve.
constexpr int kItemSize = 188, kItemFlags = 0x20, kItemMagazine = 0x60, kItemReserve = 0x64;
// The surfaces' table (tables\materials.def; Exe().materials, materialCount): records of 0x170 bytes, the name first
// (0x20 bytes, its makers' Czech in Windows-1250 whatever the game's language); a record's index is the surface's number.
constexpr int kMaterialSize = 0x170, kMaterialName = 0x20;
constexpr int kGamePlayer  = 0xE4;
constexpr int kGameScore = 0x3640, kGameScoreShown = 0x363E;   // the freeride's money (int), and whether the HUD shows it
// C_game's state, read by the game loop every frame (GameLoopSingle1, both builds): 0 playing, 1 leaving, 3: load the
// save slot (G_LoadSaveClass + saveSlot) now, at the loop's own place, as an arrest and the Game Over screen's retry do.
constexpr int kGameState = 0x48, kGameStateLoad = 3;
// G_LoadSaveClass's one-shot flag (a byte, both builds): SaveGameLoad sets it, and the next SaveGameFromScript is
// skipped and clears it (a program saved inside AUTOSAVEGAME runs that command again once loaded).
constexpr int kSaveSuppress = 0x1D4;
// The shot queue (C_game::NewShoot fills it, the bullets' tick C_game::TickShoot moves and resolves it; both builds):
// a vector at +0x1D8 (begin, end +0x1DC) of 0x5C-byte records: +0x00 where from, +0x0C the way to where it ends (the
// static world's impact NewShoot found with testLine, or the weapon's reach), +0x1C where the bullet is now, +0x28 the
// damage, +0x2C the shooter, +0x34 the static primitive struck, +0x38 its point, +0x44 its normal, +0x50 (byte) 1
// when there is one, +0x58 (byte) its surface. The tick asks collRayTest only for the moving objects on the way; at
// the end of the way (|now - from|^2 + 1 >= |way|^2) it makes the static impact's effects.
constexpr int kGameShots = 0x1D8, kShotSize = 0x5C, kShotFrom = 0x00, kShotWay = 0x0C, kShotNow = 0x1C, kShotDamage = 0x28,
              kShotShooter = 0x2C, kShotPrim = 0x34, kShotHitPos = 0x38, kShotHitNormal = 0x44, kShotHits = 0x50, kShotSurface = 0x58;

template <class T> inline T &at(void *p, int off) { return *reinterpret_cast<T *>(reinterpret_cast<uint8_t *>(p) + off); }

inline V3 HumanMovementVelocity(void *human, int state) {
    if (state != kHumanStateStand && state != kHumanStateMove &&
        state != kHumanStateAir && state != kHumanStateRunJump) return {};
    V3 v = at<V3>(human, kHumanMoveVector);
    // MovementIntern uses the decaying previous input after a locomotion input has ended.
    if (Dot(v, v) < 1e-16f)
        v = at<V3>(human, kHumanPreviousMoveVector) * at<float>(human, kHumanMoveBlend);
    if (state == kHumanStateAir || state == kHumanStateRunJump)
        v.y -= at<float>(human, kHumanFallSpeed);
    return v;
}

inline void *Mission() { return *reinterpret_cast<void **>(Exe().missionPtr); }
inline void *Collision() { return reinterpret_cast<void *>(Exe().collision); }
inline void *Game() { void *m = Mission(); return m ? at<void *>(m, kMissionGame) : nullptr; }
inline void *Player() { void *g = Game(); return g ? at<void *>(g, kGamePlayer) : nullptr; }

// All actors the game knows: the mission's scene actors (C_mission +0x38..+0x3C) and the temporary ones the
// traffic system adds (C_game +0x124..+0x128, see C_game::AddTemporaryActor 0x5A77C0).
inline void ListActors(std::vector<void *> *out) {
    void *m = Mission();
    if (!m) return;
    auto take = [&](void *vec) {
        void **b = at<void **>(vec, 0), **e = at<void **>(vec, 4);
        if (!b || e < b || e - b > 20000) return;
        for (void **p = b; p < e; p++) if (*p) out->push_back(*p);
    };
    take(reinterpret_cast<uint8_t *>(m) + 0x38);
    if (void *g = Game()) take(reinterpret_cast<uint8_t *>(g) + 0x124);
}

// The traffic's cars out in the world now (game_build.h trafficElements): C_car actors the game keeps out of the
// lists ListActors reads (the parked ones too), each element's +0 byte set while it is out, its +0xC the car.
constexpr int kTrafficElemOut = 0x0, kTrafficElemCar = 0xC;
inline void ListTrafficCars(std::vector<void *> *out) {
    if (!Mission() || !Exe().trafficElements) return;
    uint8_t **b = *reinterpret_cast<uint8_t ***>(Exe().trafficElements);
    uint8_t **e = *reinterpret_cast<uint8_t ***>(Exe().trafficElements + 4);
    if (!b || e < b || e - b > 1024) return;
    for (uint8_t **p = b; p < e; p++)
        if (*p && at<uint8_t>(*p, kTrafficElemOut))
            if (void *car = at<void *>(*p, kTrafficElemCar)) out->push_back(car);
}

inline void *FindChild(void *frame, const char *name) {
    using Fn = void *(__stdcall *)(void *, const char *, uint32_t);
    void **vt = *reinterpret_cast<void ***>(frame);
    return reinterpret_cast<Fn>(vt[kVtFindChild / 4])(frame, name, 0xffff);
}

// I3D_frame::EnumFrames (vtable +0x34): stdcall(this, callback, ctx, flags, nameMask); the callback is
// stdcall(frame, ctx) and returns 1 to continue, 2 to stop (as LS3DF's own FindChildFrame does).
constexpr int kVtEnumFrames = 0x34;
inline int __stdcall CollectFrame(void *frame, void *ctx) {
    static_cast<std::vector<void *> *>(ctx)->push_back(frame);
    return 1;
}
// Direct children only; EnumFramesDeep walks the whole subtree (depth-first, parents before children).
inline void EnumFrames(void *root, std::vector<void *> *out, uint32_t flags = 0xffff) {
    using Fn = void(__stdcall *)(void *, int(__stdcall *)(void *, void *), void *, uint32_t, const char *);
    void **vt = *reinterpret_cast<void ***>(root);
    reinterpret_cast<Fn>(vt[kVtEnumFrames / 4])(root, CollectFrame, out, flags, nullptr);
}
inline void EnumFramesDeep(void *root, std::vector<void *> *out, int depth = 0) {
    if (depth > 32) return;
    std::vector<void *> kids;
    EnumFrames(root, &kids);
    for (void *k : kids) { out->push_back(k); EnumFramesDeep(k, out, depth + 1); }
}

// The native receiver policy for dropped inventory models. The engine leaves lights and
// texture projectors enabled while excluding every visual in this subtree from shadow projection.
inline void DisableFrameShadowReceivers(void *root) {
    using Fn = void(__thiscall *)(void *);
    reinterpret_cast<Fn>(Exe().noShadowFrame)(root);
}

inline const float *WorldMatrix(void *frame) {
    using Fn = const float *(__fastcall *)(void *);
    return reinterpret_cast<Fn>(Exe().frameWorldMatrix)(frame);
}

// Ray against the static world. Returns true on hit and fills hit point and normal.
// A static primitive's surface (its first dword's top byte; materials.def): the water's faces are static faces too,
// at the water's height, which neither cars nor people stand on (the river's plane lies under the whole city).
constexpr int kSurfaceDeepWater = 31, kSurfaceShallowWater = 44;
inline bool IsWaterSurface(uint32_t primFlags) {
    int s = static_cast<int>(primFlags >> 24);
    return s == kSurfaceDeepWater || s == kSurfaceShallowWater;
}

inline bool TestLine(const V3 &from, const V3 &to, V3 *hit, V3 *normal, uint32_t *primFlags) {
    using Fn = void *(__thiscall *)(void *, const V3 *, const V3 *, V3 *, V3 *, uint32_t);
    V3 delta = to - from, h{}, n{};
    void *r = reinterpret_cast<Fn>(Exe().testLine)(Collision(), &from, &delta, &h, &n, g_rayFlags);
    g_rayStats.rays++;
    if (r) {
        if (hit) *hit = h;
        if (normal) *normal = n;
        if (primFlags) *primFlags = *reinterpret_cast<uint32_t *>(r);
        g_rayStats.hits++;
        g_rayStats.lastFrom = from; g_rayStats.lastTo = to; g_rayStats.lastHit = h; g_rayStats.lastNormal = n;
        g_rayStats.lastPrimFlags = *reinterpret_cast<uint32_t *>(r);
    }
    return r != nullptr;
}
inline bool TestLine(const V3 &from, const V3 &to, V3 *hit, V3 *normal) { return TestLine(from, to, hit, normal, nullptr); }

// An actor's position in the world: its model frame's. (The actor position +0x24 of someone sitting in a car, Tommy
// at the wheel included, is in the car's frame, not the world's.)
// An actor's position (+0x24, a pedestrian's +0x10) and facing are kept in its model's parent's space: the game sets
// the model's local position from them. That is the world for a person in the street (the sector's matrix is the
// identity) and the tram's frame for one walking in a tram (the game parents him to it). World -> that space:
inline const float *ParentWorld(void *model) {
    void *parent = model ? at<void *>(model, kFrameParent) : nullptr;
    return parent ? WorldMatrix(parent) : nullptr;
}
inline V3 ToParentPoint(void *model, const V3 &world) {
    const float *pw = ParentWorld(model);
    return pw ? M3::Raw(pw).Inverse().Apply(world - V3{pw[12], pw[13], pw[14]}) : world;
}
inline V3 ToParentDir(void *model, const V3 &world) {
    const float *pw = ParentWorld(model);
    if (!pw) return world;
    M3 r = M3::FromWorld(pw);
    return V3{Dot(world, r.r[0]), Dot(world, r.r[1]), Dot(world, r.r[2])};
}
inline V3 FromParentDir(void *model, const V3 &local) {
    const float *pw = ParentWorld(model);
    return pw ? M3::FromWorld(pw).Apply(local) : local;
}

inline V3 ActorWorldPos(void *actor) {
    if (void *f = at<void *>(actor, kActorFrame)) {
        const float *w = WorldMatrix(f);
        if (w) return V3{w[12], w[13], w[14]};
    }
    return at<V3>(actor, kActorPos);
}

// The same ray, giving the primitive it hit: its first dword's low byte holds flags (0x40: it carries a parameter),
// its fourth byte the surface material (what the game's thrown objects sound like on it). Null: no hit.
inline const uint8_t *TestLinePrimitive(const V3 &from, const V3 &to, V3 *hit, V3 *normal) {
    using Fn = void *(__thiscall *)(void *, const V3 *, const V3 *, V3 *, V3 *, uint32_t);
    V3 delta = to - from, h{}, n{};
    void *r = reinterpret_cast<Fn>(Exe().testLine)(Collision(), &from, &delta, &h, &n, g_rayFlags);
    if (r) { if (hit) *hit = h; if (normal) *normal = n; }
    return static_cast<const uint8_t *>(r);
}

// ---- the mission
// The open mission's folder name under missions\ ("freeitaly", "mise01", "00menu" the main menu); "" when none.
inline const char *MissionName() {
    void *m = Mission();
    const char *name = m && Exe().missionName ? at<const char *>(m, Exe().missionName) : nullptr;
    return name ? name : "";
}

// ---- the game's texts. They (tables\textdb_<ll>.def, the menus, the names) are in the code page of the game's
// language, whatever the system's: 1250 Czech, Polish, Hungarian, Slovak; 1251 Russian; 1252 the rest (the two
// letters at Exe().menuLang; a French "é" read in 1251 is a "й"). What a mod hands the host (draw_text, a reply, a
// log line) is UTF-8: TextUtf8 turns a game text into it.
inline unsigned TextCodePage() {
    if (!g_exe || !Exe().menuLang) return 1252;
    uint16_t lang = *reinterpret_cast<const uint16_t *>(Exe().menuLang);
    char a = static_cast<char>((lang & 0xFF) | 0x20), b = static_cast<char>((lang >> 8) | 0x20);   // (lower case)
    auto is = [&](const char *ll) { return a == ll[0] && b == ll[1]; };
    if (is("cz") || is("cs") || is("pl") || is("hu") || is("sk")) return 1250;
    if (is("ru")) return 1251;
    return 1252;
}
inline std::string TextUtf8(const char *text) {
    if (!text || !*text) return std::string();
    int n = MultiByteToWideChar(TextCodePage(), 0, text, -1, nullptr, 0);
    if (n <= 0) return std::string();
    std::wstring w(n, L'\0');
    MultiByteToWideChar(TextCodePage(), 0, text, -1, &w[0], n);
    int m = WideCharToMultiByte(65001 /* CP_UTF8 */, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (m <= 1) return std::string();
    std::string s(m, '\0');
    WideCharToMultiByte(65001, 0, w.c_str(), -1, &s[0], m, nullptr, nullptr);
    s.pop_back();   // (the terminator)
    return s;
}

// ---- the car. A C_car is an actor of type 4; its rigid body, a C_Vehicle, is inside it (C_car + Exe().vehicle).
// The fields' offsets differ between the builds: they come from game_build.h (each read in the game's code and
// seen in the running 1.2 game). Positions are metres, the world's; +y is up.
constexpr int kActorTypeCar = 4;
// C_railway (type 8: the trams, the elevated trains; both builds, C_railway::GetVagon 1.2 0x496E10, 1.0 0x4E82D0): car 0
// its model (+0x68), the others model frames of their own in the sector ("<name>_vagon<i>", made by its GameInit):
// +0xC4 a pointer to their frames, +0x1A8 how many.
constexpr int kActorTypeRailway = 8, kRailwayVagons = 0xC4, kRailwayVagonCount = 0x1A8;
// An actor's type by the class the game makes for it (C_mission::CreateActor, 1.2 0x53F7D0, 1.0 0x5FED70: the same
// switch in both builds, 2026-10-18); nullptr for a type it does not make (3, 0x11...).
inline const char *ActorTypeName(int type) {
    switch (type) {
    case 1: return "actor";             case 2: return "player";          case 4: return "car";
    case 5: return "detector";          case 6: return "door";            case 8: return "railway";
    case 9: return "villa";             case 10: return "bottle";         case 0x0C: return "traffic car";
    case 0x12: return "traffic generator"; case 0x14: return "bridge";    case 0x15: return "dog";
    case 0x16: return "airplane";       case 0x17: return "seagulls";     case 0x18: return "turnout";
    case 0x19: return "pumper";         case 0x1B: return "person";       case 0x1C: return "race camera";
    case 0x1D: return "plant";          case 0x1E: return "wagon";        case 0x1F: return "irenka";
    case 0x20: return "physics object"; case 0x21: return "shot actor";   case 0x22: return "clock";
    case 0x23: return "box";            case 0x24: return "car (extended)"; case 0x26: return "rail generator";
    default: return nullptr;
    }
}

// The scripts' triggers (mods/examples/debug_views, triggers; knowledge/structs, read in both builds: the same offsets).
// C_detector, actor kind 5: an invisible actor running a script (st0rm94's structs/detector.md). Its program is
// embedded at kDetProgram; DETECTOR_INRANGE counts the people within a radius whose human type (C_human +0x5FC)
// meets kDetInrangeMask (0x1 the player); kDetSignal the byte DETECTOR_SETSIGNAL / ISSIGNAL use; while
// DETECTOR_WAITFORUSE waits (kDetWaitUse), kDetUse is its use point in the game's Action list (S_using_object, 0x38
// bytes: the place f32[3], in the space of the matrix at kUseMatrix when it is not null; kUseReach2 the horizontal
// reach squared, 1.5 for a detector's; kUseText the action's id, the game's text of it the menu's line, 0 none).
// The Action key finds a record when the point 0.8 m before the player and 0.9 m up is within that reach and within
// 1.5 m of its height (C_using_object::FindNearObjects 1.2 0x55E180, 1.0 0x61BF50: 2.25 the height squared, both
// builds; knowledge/notes/game.md "The using objects"). While DETECTOR_WAITFORHIT waits (kDetWaitHit) or
// after DETECTOR_CREATEDYNCOLL, kDetVolumeCount boxes: kDetVolumes, 0x48-byte records (+0x24 the box's min and max
// in the volume's axes, f32[6]), and kDetVolumeWorld, a matrix each (0x40 bytes: its axes and place).
constexpr int kActorTypeDetector = 5, kActorTypeEntity = 0x1B;
constexpr int kHumanType = 0x5FC;   // u32, C_human's type as one bit (0x1 the player): what an inrange mask tests
constexpr int kDetProgram = 0x70, kDetInrangeMask = 0xD8, kDetSignal = 0xDC, kDetWaitUse = 0xDD, kDetWaitHit = 0xDE;
constexpr int kDetUse = 0xE0, kUseReach2 = 0x0C, kUseMatrix = 0x10, kUseText = 0x2C;
constexpr float kUseHeight = 1.5f;
constexpr int kDetVolumes = 0x118, kDetVolumeWorld = 0x11C, kDetVolumeCount = 0x124, kDetVolumeBox = 0x24;
constexpr int kEntityProgram = 0xA9C;   // C_entity's program (a person with a script)
// C_program (st0rm94's structs/program.md): its source text (char*), its instructions ({int opcode; void *params},
// 8 bytes each: game::ScriptCommandName in script_commands.h names them), the one running now, the frame registers.
constexpr int kProgSource = 0x08, kProgBegin = 0x10, kProgEnd = 0x14, kProgPc = 0x1C, kProgFrames = 0x50, kProgFrameCount = 0x54;
// Its float and actor registers: flt[] (float*, count), act[] (C_actor**, count).
constexpr int kProgFlts = 0x48, kProgFltCount = 0x4C, kProgActs = 0x58, kProgActCount = 0x5C;
// The distance tests a script waits on (mods/examples/debug_views, triggers; each command's handler in C_program::Process
// read in both builds, 2026-10-18: the same code, after pet1kk's developer tools). The params of
// GETACTORSDIST a, b, f: {int a, int b, int f} (act[] indices, flt[] index): flt[f] = the distance between act[a]'s
// and act[b]'s frames (0 when one is missing). IFFLTINRANGE lo, hi, f: {float lo, float hi, int f}: true while
// lo <= flt[f] < hi. IF: {int left, float left_imm, int right, float right_imm, int cmp} (an index -1: the immediate)
// with cmp 1 '<', 2 '>', 3 '=', 4 '!=' (its labels' names follow at +0x14 and +0x24).
struct ScriptDistParams { int a, b, f; };
struct ScriptRangeParams { float lo, hi; int f; };
struct ScriptIfParams { int left; float leftImm; int right; float rightImm; int cmp; };
constexpr int kScriptIfLess = 1, kScriptIfGreater = 2, kScriptIfEqual = 3, kScriptIfNotEqual = 4;
// I3D_area, LS3D's frame type 14 (FRAME_AREA): a closed mesh the scripts test with ISPOINTINAREA (the frame's
// CheckPoint, vtable +0x5C, stdcall(area, const float pt[3]) -> bool). Its vertices (count, its own space, the world)
// and its triangles (u16[3] each), as I3D_area::Build fills them (LS3DF 1.2 0x10005880, 1.0 0x10005810: the same).
constexpr uint32_t kFrameTypeArea = 14;
constexpr int kAreaVertCount = 0x140, kAreaVerts = 0x144, kAreaVertsWorld = 0x148, kAreaFaceCount = 0x14C, kAreaFaces = 0x150;
constexpr int kVtAreaCheckPoint = 0x5C;
// C_airplane (game_build.h planeAI): the same layout in both builds
constexpr int kActorTypeAirplane = 0x16;
constexpr int kPlaneState = 0xB4;   // int: 0 idle, 1 flying its route, 2 the take-off run
constexpr int kPlaneSpeed = 0xB8;   // float, m/s along the facing (kActorFacing)
constexpr int kPlaneRot   = 0xD0;   // Q {w, x, y, z}: what Update gives the model frame (its local rotation)
constexpr int kHumanVehicle = 0x98;   // C_human: the vehicle he is in (a car, a tram), or null
constexpr int kHumanLastVehicle = 0xA0;
constexpr int kHumanSeat = 0xAC;
constexpr int kHumanWeight = 0x678;

struct CarSeatSlot {
    V3 origin; // vehicle-local root position of the native sitting animation
    uint8_t usable;
    uint8_t door;
    uint16_t reserved;
    void *owner;
    uint8_t other[0x8C];
};
static_assert(sizeof(CarSeatSlot) == 0xA0);

inline const CarSeatSlot *CarSeats(void *car, int *count) {
    const auto begin = at<uintptr_t>(car, Exe().carSeatSlots);
    const auto end = at<uintptr_t>(car, Exe().carSeatSlots + sizeof(uintptr_t));
    *count = begin && end >= begin && end - begin <= 8 * sizeof(CarSeatSlot) &&
             (end - begin) % sizeof(CarSeatSlot) == 0
        ? static_cast<int>((end - begin) / sizeof(CarSeatSlot)) : 0;
    return reinterpret_cast<const CarSeatSlot *>(begin);
}

inline bool SetCarSeatOwner(void *car, void *human, int seat, float mass) {
    using Fn = bool(__thiscall *)(void *, void *, int, float);
    return reinterpret_cast<Fn>(Exe().carSetSeatOwner)(car, human, seat, mass);
}

inline void ForceExitCar(void *human) {
    using Fn = void(__thiscall *)(void *);
    reinterpret_cast<Fn>(Exe().humanForceExitCar)(human);
}

// The car the player sits in now; null on foot (or in a tram).
inline void *PlayerCar() {
    void *p = Player();
    void *v = p ? at<void *>(p, kHumanVehicle) : nullptr;
    return v && at<int>(v, kActorType) == kActorTypeCar ? v : nullptr;
}
// The car the player drives or drove last (the one the HUD's speedometer is for); null before the first one.
inline void *LastCar() { return Exe().hudCar ? at<void *>(reinterpret_cast<void *>(Exe().hud), Exe().hudCar) : nullptr; }

// A C_Vehicle's flags (Car::Flags; read in Move's rest test and Tick's end, both builds).
constexpr uint32_t kVehAwake = 1, kVehCalm = 2, kVehAirborne = 8;

struct Car {
    void *car;
    explicit Car(void *c) : car(c) {}
    explicit operator bool() const { return car != nullptr; }
    template <class T> T &v(int off) const { return at<T>(car, Exe().vehicle + off); }

    V3 Position() const { return v<V3>(Exe().vehPos); }
    V3 Velocity() const { return v<V3>(Exe().vehVelocity); }           // m/s, the world's axes
    float Speed() const { return v<float>(Exe().vehSpeed); }           // m/s (the speedometer shows it in mph)
    float SpeedKmh() const { return Speed() * 3.6f; }
    float SteerAngle() const { return v<float>(Exe().vehSteer); }      // the wheels now: radians, left negative
    float SteerWanted() const { return v<float>(Exe().vehSteerWanted); }   // what the driver asks for
    float SteerMax() const { return v<float>(Exe().vehSteerMax); }     // the limit at this speed
    float Steering() const { float m = SteerMax(); return m > 1e-4f ? SteerAngle() / m : 0.0f; }   // -1 left .. 1 right
    int Gear() const { return v<int>(Exe().vehGear); }                 // selected gear: -1 reverse, 0 neutral, 1...
    int EffectiveGear() const { return v<int>(Exe().vehGear - 4); }    // MotorRot's ratio in both builds
    int GearMax() const { return v<int>(Exe().vehGearMax); }
    float Rpm() const { return EngineOn() ? v<float>(Exe().vehRps) * 60.0f : 0.0f; }   // as C_Vehicle::GetRotations
    float Fuel() const { return v<float>(Exe().vehFuel); }             // litres
    float FuelTank() const { return v<float>(Exe().vehFuelTank); }
    bool EngineOn() const { return v<uint8_t>(Exe().vehEngineOn) != 0; }
    // The engine's health, 1 whole .. 0 dead (crashes and bullets lower it; the engine stops at 0).
    float EngineHealth() const { float m = v<float>(Exe().vehEngineHealthMax); return m > 1e-4f ? v<float>(Exe().vehEngineHealth) / m : 0.0f; }
    float Damage() const { return 1.0f - EngineHealth(); }
    void *Frame() const { return at<void *>(car, kActorFrame); }       // its model: WorldMatrix(Frame()) for its axes

    // The rigid body (knowledge/notes/vehicle_physics.md). The physics' own axes and angular velocity: what
    // C_Vehicle::Move integrates each substep (the model frame follows them).
    void *Vehicle() const { return &at<uint8_t>(car, Exe().vehicle); }   // C_Vehicle*: what Tick, Engine, Move take
    V3 AngularVelocity() const { return v<V3>(Exe().vehTurn); }        // rad/s
    V3 Forward() const { return v<V3>(Exe().vehAxes); }                // the body's axes, unit vectors in the world
    V3 Right() const { return v<V3>(Exe().vehAxes + 12); }
    V3 Up() const { return v<V3>(Exe().vehAxes + 24); }
    // Its flags (kVehAwake...): a calm car is one Move zeroed (slower than 0.01 m/s and 0.015 rad/s); Tick lets it
    // sleep (clears awake) after 1 s calm or 4 s within 0.15 m.
    uint32_t Flags() const { return v<uint32_t>(Exe().vehicleFlags); }
    bool Awake() const { return (Flags() & kVehAwake) != 0; }
    bool Calm() const { return (Flags() & kVehCalm) != 0; }
    float StepTime() const { return v<float>(Exe().vehicleStepTime); }   // s: the last step Engine made (its dt)
    float SubstepMax() const { return v<float>(Exe().vehSubstepMax); }   // s: Engine cuts its dt into substeps this long at most
    int WheelCount() const { return v<int>(Exe().vehWheelCount); }
    void *Wheel(int i) const {                                         // an S_wheel (the kWheel* fields), or null
        void **w = v<void **>(Exe().vehWheels);
        return w && i >= 0 && i < WheelCount() ? w[i] : nullptr;
    }
};

// A car's wheel: S_wheel, 0x1D4 bytes, the same layout in both builds (C_Vehicle::DoWheelsCollision's suspension
// reads and writes the suspension's fields with the same code in 1.2 and 1.0, checked by tools/check_builds.py; the
// frames and the load were seen in both builds' games, the core's `car` lists them). Floats unless said. The suspension force is (free length - compression) * stiffness plus the damper (the compression's speed
// times kWheelDamper or the next float, by direction), in N; a wheel whose force is not positive leaves the ground.
constexpr int kWheelSize = 0x1D4;
// I3D_frame*: the wheel ("<model>.WHL0") and its dummy ("<model>.DWHL0": UpdateSteeringWheels writes its rotation)
constexpr int kWheelFrame = 0x04, kWheelSteerFrame = 0x08;
constexpr int kWheelLoad = 0x38;                             // N: the weight on it (a quarter of the taxi's, standing)
constexpr int kWheelStiffness = 0x88;                        // N/m (68000 for the taxi)
constexpr int kWheelFreeLength = 0x8C;                       // m (0.2)
constexpr int kWheelForce = 0x90;                            // N: the suspension's force this substep
constexpr int kWheelCompression = 0x94;                      // m: the last compression
constexpr int kWheelDamper = 0x98;                           // N s/m (1400; +0x9C 2600 the other way)
constexpr int kWheelFlags = 0x120;                           // uint32: kWheelOnGround...
constexpr uint32_t kWheelHandbrake = 4, kWheelOnGround = 8, kWheelTouched = 0x40;

// A car repaired as the scripts' car_repair does: set on its wheels on the ground, its body undented, its engine
// whole (C_car::RepairPosition(car, true)). Game thread only.
inline void CarRepair(void *car) {
    using Fn = void(__thiscall *)(void *, bool);
    if (car && Exe().carRepair) reinterpret_cast<Fn>(Exe().carRepair)(car, true);
}

// A car's state (position, rotation, speeds, engine, gear, fuel, damage and dents, wheels, lights, doors) saved and
// put back with the game's own functions, the ones its saved games use for every car. Its size is not the model's:
// it grows with the body's dented vertices (the same taxi: 1237 bytes whole, 1613 after touching a curb). The game's
// load finds each part by its name, writes only the vertices the state lists and leaves the others as they are, so
// the car is repaired first (CarRepair): a state with fewer dents than the car now has then comes back whole. A
// state goes back only into a car built as the one it came from (CarStateFits; false otherwise): another model's
// parts would be skipped by name, its wheels and seats by count. Game thread only. The player may sit in the car.
inline size_t CarStateSize(void *car) {
    using Fn = int(__thiscall *)(void *);
    return car && Exe().vehStateSize ? static_cast<size_t>(reinterpret_cast<Fn>(Exe().vehStateSize)(&at<uint8_t>(car, Exe().vehicle))) : 0;
}
inline bool CarStateSave(void *car, std::vector<uint8_t> *out) {
    using Fn = char(__thiscall *)(void *, void *);
    size_t n = CarStateSize(car);
    if (n < 8 || n > (16u << 20)) return false;
    out->assign(n, 0);
    return reinterpret_cast<Fn>(Exe().vehStateSave)(&at<uint8_t>(car, Exe().vehicle), out->data()) != 0;
}
// Whether a state was made for a car built as this one: the counts the game's load walks by, u32s at +352 (lights),
// +356 (body parts), +360 (seats), +364 (wheels), compared with the car's own state now (saving it only reads the
// car). Two cars of one model have the same; the frames' names do not tell (every car's is its own).
inline bool CarStateFits(void *car, const std::vector<uint8_t> &state) {
    std::vector<uint8_t> now;
    return state.size() >= 368 && CarStateSave(car, &now) && now.size() >= 368 && !memcmp(state.data() + 352, now.data() + 352, 16);
}
inline bool CarStateLoad(void *car, const std::vector<uint8_t> &state) {
    using Fn = char(__thiscall *)(void *, const void *);
    // {u32 9 (the format), u32 its size}: what the game checks is the first; the second keeps a cut buffer out
    if (!car || state.size() < 8 || *reinterpret_cast<const uint32_t *>(state.data()) != 9 ||
        *reinterpret_cast<const uint32_t *>(state.data() + 4) != state.size() || !CarStateFits(car, state))
        return false;
    CarRepair(car);
    return reinterpret_cast<Fn>(Exe().vehStateLoad)(&at<uint8_t>(car, Exe().vehicle), state.data()) != 0;
}

inline void SetLocalRotation(void *frame, const Q &q) {
    float *r = &at<float>(frame, kFrameRot);
    r[0] = q.w; r[1] = q.x; r[2] = q.y; r[3] = q.z;
    uint32_t &f = at<uint32_t>(frame, kFrameFlags);
    f &= ~(kFlagScaled | kFlagLocalBuilt | kFlagWorldValid | kFlagBoundValid);
    f |= kFlagRotValid | kFlagConstructed;
}

// The local position written, the frame marked changed as LS3D's own SetPos marks it (I3D_frame::SetWorldPos,
// ls3d+1B160: flags & ~0x120 | 0x40000000): without kFlagConstructed (0x40000000, "changed") the model's Update
// (I3D_frame::UpdateChildren, ls3d+1C9A0) does not mark the children, and a bone moved by its position alone left its
// children's world matrices where they were (seen 2026-10-21: a corpse's pelvis moved 2.6 m, its legs and back not).
inline void SetLocalPosition(void *frame, const V3 &p) {
    float *m = &at<float>(frame, kFrameLocal);
    m[12] = p.x; m[13] = p.y; m[14] = p.z;
    uint32_t &f = at<uint32_t>(frame, kFrameFlags);
    f &= ~(kFlagLocalBuilt | kFlagWorldValid | kFlagBoundValid);
    f |= kFlagConstructed;
}

} // namespace game
