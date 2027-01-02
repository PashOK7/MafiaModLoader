// In-process Hf1 adapter for the reviewed Windows x64 build.
#pragma once
#include <cstddef>
#include "../host/load_lookup.h"
#include <cstdint>
#include "mml/engine_combat.h"
#include "mml/engine_saves.h"
#include "mml/engine_scripts.h"
#include "mml/engine_views.h"
#include "mml/mml.h"

namespace hf1 {
namespace pack { struct Archives; }
namespace loading { struct Catalog; struct Placements; struct LightData; }
bool preparedLight(uint32_t handle, uint32_t end, loading::LightData *out) noexcept;
const loading::Placements *preparedBlock(uint32_t handle, uint32_t end, bool advance) noexcept;
const loading::Catalog *propReader(unsigned stage) noexcept;
const char *sceneModel(uint32_t handle, uint32_t end) noexcept;
void sceneReader(uint32_t handle, bool model) noexcept;
void entryTick(bool active) noexcept;
void loadingInventory(MmlLoadingState &) noexcept;
int loadingRead(const char *, uint32_t, void *, uint32_t, uint32_t *) noexcept;
const void *textureSource(pack::Archives *record) noexcept;
struct SegmentSites {
    void *read = nullptr;
    const void *afterActor = nullptr, *afterCorner = nullptr;
};
using ReadFn = uint32_t (*)(uint32_t, void *, uint32_t);
using SeekFn = uint32_t (*)(uint32_t, int32_t, int);
struct Reader {
    ReadFn read = nullptr;
    SeekFn seek = nullptr;
    CRITICAL_SECTION *lock = nullptr;
    unsigned char *const *handles = nullptr;
    size_t stride = 0, flags = 0, length = 0, offset = 0, position = 0, inBlock = 0;
    uintptr_t openEntry = 0, openEnd = 0;
};
void configureReader(Reader reader) noexcept;
void configureSamples(void *const *driver) noexcept;
void *readySample(void *device, const void *descriptor, uint32_t handle, bool *spatial) noexcept;
void drainArchives() noexcept;
void loadArchives(const char *mission) noexcept;
void closeArchives() noexcept;
void readChanges(const char *name) noexcept;
uint32_t readSegmentSpecial(ReadFn read, uint32_t handle, void *out, bool actor);
struct SaveSites {
    void *manager;
    size_t profile, slot, skipSave, game, missionEnd;
    const char **alternate;
    void *load, *save, *start, *remove, *quick;
    void *guid = nullptr, *inventory = nullptr;
    const void *afterGuid = nullptr;
    size_t actorHead = 0;
    void *resolve = nullptr;
    unsigned (*playerNumber)(void *, const char *) = nullptr;
    void *state = nullptr;
    const void *afterState = nullptr;
    size_t stateSize = 0;
    size_t name = 0, raceCars = 0, stealCars = 0, freeCars = 0, freeLevel = 0, garage = 0, garageStride = 0;
};
struct LifetimeSites {
    void *frame = nullptr, *mesh = nullptr, *level = nullptr, *destroy = nullptr, *deleting = nullptr;
};
struct ScriptSites {
    void *decode = nullptr, *params = nullptr, *next = nullptr;
    const void *afterAdvance = nullptr;
};
int compileProgram(void *p, char *source, int *offset, int *length, void (*init)(void *));
struct MenuMotion {
    void *camera = nullptr;
    float *angle = nullptr, *scale = nullptr;
    float *eye = nullptr, *speed = nullptr, *goal = nullptr;
    float *target = nullptr, *targetSpeed = nullptr, *targetGoal = nullptr;
    bool complete() const {
        return camera && angle && scale && eye && speed && goal && target && targetSpeed && targetGoal;
    }
};
struct AnimationSites {
    void *model = nullptr, *set = nullptr;
    void *position = nullptr, *rotation = nullptr, *scale = nullptr;
    void *blend = nullptr, *transition = nullptr;
    void *weight = nullptr, *previous = nullptr, *rest = nullptr, *left = nullptr;
    const void *scene = nullptr, *caller[14]{};
    bool complete() const {
        for (auto *p : caller) if (!p) return false;
        return scene && model && set && position && rotation && scale && blend && transition &&
               weight && previous && rest && left;
    }
};
// Both ends of a long motion filter are independently discovered within
// the same function. The compiled distance between them is not an ABI.
struct MotionBlock {
    void *first{}, *resume{};
    explicit operator bool() const { return first && resume; }
};
struct RecordSites {
    void *tick = nullptr, *eye = nullptr, *target = nullptr;
    MotionBlock eyePoint{}, atPoint{};
    void *direction = nullptr;
    void *human = nullptr, *blend = nullptr, *track = nullptr;
    void *actor = nullptr, *vehicle = nullptr, *speed = nullptr, *prop = nullptr;
    void *humanStart = nullptr, *actorStart = nullptr;
    MotionBlock vehicleStart{}, propStart{};
    bool complete() const {
        return tick && eye && target && eyePoint && atPoint && direction &&
               human && blend && track && actor && vehicle && speed && prop &&
               humanStart && actorStart && vehicleStart && propStart;
    }
};
struct ShotSites {
    void *dynamic = nullptr, *box = nullptr, *skeleton = nullptr, *rank = nullptr;
    const void *trace = nullptr, *aabb = nullptr, *obb = nullptr, *body = nullptr;
    void *scatter = nullptr, *hit = nullptr;
    MotionBlock spring{};
    const void *line = nullptr;
    bool complete() const {
        return dynamic && box && skeleton && rank && trace && aabb && obb && body &&
               scatter && spring && hit && line;
    }
};
struct TrialSites {
    void *random = nullptr, *panic = nullptr, *scream = nullptr, *crouch = nullptr;
    void *stumble = nullptr, *idle = nullptr, *look = nullptr;
    void *search = nullptr, *back = nullptr, *horn = nullptr;
    bool complete() const {
        return random && panic && scream && crouch && stumble && idle && look && search && back && horn;
    }
};
struct WeatherSites {
    void *update = nullptr;
    const void *caller = nullptr;
    const unsigned *tick = nullptr;
    void *rain = nullptr, *alpha = nullptr, *wind = nullptr;
    MotionBlock sway{};
    bool complete() const { return update && caller && tick && rain && alpha && wind && sway; }
};
struct RoadSites {
    void *wheels{}, *own{}, *material{}, *draw[6]{};
    const void *launch{}, *rolling{};
    void *rate{};
    bool complete() const { return wheels && own && material && launch && rolling && rate; }
};
struct DriveSites {
    void *control{}, *throttle{}, *brake{}, *start{}, *end{};
    void *steer{}, *steerCall{};
    bool complete() const { return control && throttle && brake && start && end && steer && steerCall; }
};
struct FollowingSites {
    MotionBlock foot{}, behind{}, around{}, velocity{}, cabin{}, pitch{}, velocityPitch{};
    float *direction{}, *position{}, *distance{}, *tilt{}, *stability{};
    bool complete() const {
        return foot && behind && around && velocity && cabin && pitch && velocityPitch &&
               direction && position && distance && tilt && stability;
    }
};
struct FragmentSites {
    void *debrisTime{}, *glassTime{}, *debrisMove{}, *glassMove{};
    void *bodyRun{}, *bodyTime{}, *bodyShow{}, *bodyRest{};
    void *bodyMove{};
    const void *boxMotion{}, *wheelMotion{};
    bool complete() const {
        return debrisTime && glassTime && debrisMove && glassMove &&
               bodyRun && bodyTime && bodyShow && bodyRest && bodyMove && boxMotion && wheelMotion;
    }
};
struct RigidSites {
    void *ai{}, *time{}, *step{}, *delay{};
    const void *normal{};
    bool complete() const {
        return ai && time && step && delay && normal;
    }
};
struct MotionSites {
    void *movement = nullptr, *vehicle = nullptr, *vehicleUpdate = nullptr;
    void *sweep = nullptr, *inOwner = nullptr, *rotation = nullptr;
    void *roughness = nullptr;
    RoadSites road{};
    DriveSites drive{};
    FollowingSites following{};
    FragmentSites fragments{};
    RigidSites rigid{};
    void *manualBrake{}, *autoBrake{}, *reverseBrake{}, *parkingBrake{};
    const void *singleSolve{}, *repeatedSolve{};
    MotionBlock displacement{};
    void *clutchSelect{};
    void *contact[6]{};
    MenuMotion menu{};
    void *decelerate = nullptr, *accelerate = nullptr, *turn = nullptr;
    void *turnLimit = nullptr, *recoil = nullptr, *alpha = nullptr, *scale = nullptr;
    AnimationSites animation{};
    RecordSites record{};
    void *airProbe = nullptr;
    void *playerRate = nullptr, *cameraTime = nullptr, *cameraLook = nullptr;
    void *stride = nullptr, *travel = nullptr;
    void *scriptInterval = nullptr, *projectile = nullptr;
    void *blockEntry{}, *blockCommand{}, *blockReturn{}, *blockDelay{}, *blockFade{}, *blockVolume{};
    void *fireEnd = nullptr, *fireRestart = nullptr, *fireFoot = nullptr, *fireCar = nullptr;
    WeatherSites weather{};
    void *fuel = nullptr, *fuelLeak = nullptr;
    void *chassis = nullptr, *chassisHit = nullptr, *turnAngle = nullptr;
    ShotSites shot{};
    TrialSites trials{};
    void *pedTime = nullptr, *pedStep = nullptr, *pedFade = nullptr;
    void *pedFall = nullptr, *pedDrop = nullptr;
    bool complete() const {
        for (auto *p : contact) if (!p) return false;
        return movement && vehicle && vehicleUpdate && sweep && inOwner && rotation && menu.complete() &&
               decelerate && accelerate && turn && turnLimit && recoil && alpha && scale && animation.complete() &&
               airProbe && playerRate && cameraTime && cameraLook && stride && travel && scriptInterval && projectile &&
               blockEntry && blockCommand && blockReturn && blockDelay && blockFade && blockVolume &&
               fireEnd && fireRestart && fireFoot && fireCar && weather.complete() &&
               fuel && fuelLeak && chassis && chassisHit && turnAngle && shot.complete() && trials.complete() &&
               pedTime && pedStep && pedFade && pedFall && pedDrop && record.complete() && road.complete() &&
               manualBrake && autoBrake && reverseBrake && parkingBrake && singleSolve && repeatedSolve &&
               displacement && clutchSelect && drive.complete() && following.complete() && fragments.complete() &&
               rigid.complete();
    }
};
struct PacingSites {
    void *timer = nullptr, *present = nullptr;
    const void *gameClock = nullptr, *gameDisplay = nullptr;
    const void *menuClock = nullptr, *menuDisplay = nullptr;
    const void *raceClock = nullptr, *raceDisplay = nullptr;
    const void *creditsClock = nullptr, *creditsDisplay = nullptr;
    const unsigned char *capture = nullptr;
    MotionSites motion{};
    bool complete() const {
        return timer && present && gameClock && gameDisplay && menuClock && menuDisplay &&
               raceClock && raceDisplay && creditsClock && creditsDisplay && capture;
    }
};
struct Sites {
    void *open, *close, *tick, *menu;
    void **active;
    size_t opened, name;
    void *drawAll = nullptr;
    void *hud = nullptr;
    void *render = nullptr;
    void *sceneCallback = nullptr;
    size_t scene = 0;
    void *getSector = nullptr;
    void *keyboardUpdate = nullptr, *controlsUpdate = nullptr, *controls = nullptr;
    unsigned char *keyboard = nullptr;
    void **graph = nullptr;
    void *graphClose = nullptr;
    const void *afterWindowClose = nullptr;
    void (*uninit)(void *) = nullptr;
    void *humanCtor = nullptr, *actorDtor = nullptr, *deleteActor = nullptr, *hit = nullptr;
    void *shoot = nullptr, *explosion = nullptr, *carExplosion = nullptr;
    // Optional verified GetOptimalPath assignments, in ascending address order.
    unsigned char *pathNodeStores[3] = {};
    struct AiRestore {
        void *first = nullptr, *firstPoint = nullptr, *second = nullptr, *secondPoint = nullptr;
        void *crouch = nullptr, *crouchResult = nullptr, *normal = nullptr, *normalResult = nullptr;
        bool complete() const {
            return first && firstPoint && second && secondPoint && crouch && crouchResult && normal && normalResult;
        }
        bool empty() const {
            return !first && !firstPoint && !second && !secondPoint && !crouch && !crouchResult && !normal && !normalResult;
        }
    } ai;
    SaveSites saves{};
    SegmentSites segments{};
    LifetimeSites lifetime{};
    struct Steamships {
        void *init = nullptr, *done = nullptr, *table = nullptr;
        const void *soundMethods = nullptr;
    } ships;
    void *mouseUpdate = nullptr, *mouse = nullptr;
    void *vehicle = nullptr;
    void *move = nullptr, *contact = nullptr;
    void *getText = nullptr, *getTextOrNull = nullptr;
    ScriptSites scripts{};
    void *pickupReturn = nullptr;
    unsigned pickupItems = 0;
    struct Bullets {
        void *cast = nullptr, *result = nullptr, *terminal = nullptr, *part = nullptr, *partResult = nullptr;
    } bullets{};
    void *bodyUpdate = nullptr;
    struct Support {
        void *usable = nullptr, *wheels = nullptr, *pass = nullptr;
        unsigned count = 0, array = 0, flags = 0;
    } support{};
    struct Animals {
        void *ai = nullptr, *hit = nullptr;
        unsigned health = 0;
    } animals{};
    struct Transport {
        void *car = nullptr, *rail = nullptr, *trafficKill = nullptr, *railKill = nullptr;
        void *select = nullptr, *selected = nullptr, *sector = nullptr, *cloned = nullptr;
    } transport{};
    struct CarEntry {
        void *use = nullptr, *resolve = nullptr, *resolved = nullptr, *finish = nullptr, *slide = nullptr;
        void *choices = nullptr;
        int (*notify)(unsigned, void *, void *, int, int) = nullptr;
    } entry{};
    struct Drops {
        void *add = nullptr, *erase = nullptr, *clear = nullptr, *state = nullptr, *read = nullptr;
        void *flightReturn = nullptr;
        void *(*registry)() = nullptr;
        unsigned (*notify)(unsigned, void *, unsigned) = nullptr;
    } drops{};
    void *pedHit = nullptr;
    unsigned pedPosition = 0;
    void *humanMove = nullptr, *humanJump = nullptr;
    void *fogProcess = nullptr;
    struct Groups {
        void *object = nullptr, *lit = nullptr, *billboard = nullptr, *shadow = nullptr, *copy = nullptr;
        bool (*gpuLod)(void *, int) = nullptr;
    } groups;
    void *walkerTick = nullptr, *walkerContact = nullptr, *walkerSweep = nullptr, *walkerSphere = nullptr;
    void *afterStep[2]{};
    struct Views {
        void *audio = nullptr, *afterAudio = nullptr, *lens = nullptr, *next = nullptr;
        const unsigned char *callback = nullptr;
        struct Shadow {
            void *lod = nullptr, *dispatch = nullptr;
            void *normals = nullptr, *distances = nullptr, *flags = nullptr;
            MmlEngineShadow layout{};
        } shadow;
    } views;
    struct Lookup {
        void *find = nullptr, *cache = nullptr, *collision = nullptr;
        const void *afterCache = nullptr, *afterCollision = nullptr;
        void *progress = nullptr;
        void *program = nullptr;
        const void *afterProgram = nullptr;
        const unsigned char *capture = nullptr;
        const void *intermediate[11]{};
        bool skipProgress = false;
        struct Startup {
            void *present = nullptr, *timer = nullptr;
            void *duplicate = nullptr;
            void (*voices)() = nullptr;
            const void *wait = nullptr, *garage = nullptr, *clear = nullptr;
            const void *afterTimer = nullptr, *afterFind = nullptr;
            const void *afterRender = nullptr;
            struct Entry {
                void *presentSkip = nullptr, *walk = nullptr, *drive = nullptr, *passenger = nullptr;
                const void *afterControls = nullptr;
                size_t player = 0;
                void *blockTick = nullptr, *blockRange = nullptr;
                const void *afterInner = nullptr, *afterInit = nullptr, *afterLoop = nullptr;
                bool early = false, stream = false;
                const void *afterScript = nullptr, *afterInitRender = nullptr;
                void *progressArt = nullptr;
                void *grant = nullptr;
                const void *afterGrant = nullptr;
                bool checkFaces = false, compactFaces = false;
                struct Lighting {
                    void *call = nullptr, *load = nullptr, *clear = nullptr, *copy = nullptr, *read = nullptr;
                    bool complete() const { return call && load && clear && copy && read; }
                } lighting;
                struct Buffers {
                    void *scan = nullptr, *first = nullptr, *create = nullptr, *destroy = nullptr;
                    bool verify = false;
                    bool complete() const { return scan && first && create && destroy; }
                } buffers, indices;
                struct Sectors {
                    void *add = nullptr, *remove = nullptr, *pop = nullptr;
                    void *addMiss = nullptr, *addFound = nullptr, *removeMiss = nullptr, *removeFound = nullptr;
                    void *popMiss = nullptr, *popLast = nullptr, *popMiddle = nullptr;
                    bool verify = false;
                    bool complete() const {
                        return add && remove && pop && addMiss && addFound && removeMiss && removeFound &&
                            popMiss && popLast && popMiddle;
                    }
                } sectors;
                struct Scene {
                    void *open = nullptr, *slot = nullptr, *collect = nullptr, *omni = nullptr;
                    const void *caller = nullptr;
                    bool verify = false;
                    const void *afterHeader = nullptr;
                    const void *afterModelHeader = nullptr;
                    bool complete() const { return open && slot && collect && omni && caller; }
                } scene;
                struct Traversal {
                    void *frames = nullptr, *node = nullptr;
                    void *volatile *removed = nullptr;
                    bool verify = false;
                    bool complete() const { return frames && node && removed; }
                } traversal;
                struct Skids {
                    void *loop = nullptr, *mark = nullptr;
                    void *(*grow)(void *, void *, const void *) = nullptr;
                    int (*open)(void *, void *, const char *, unsigned, void *, void *, void *) = nullptr;
                    void **scene = nullptr;
                    bool verify = false;
                    bool complete() const { return loop && mark && grow && open && scene; }
                } skids;
                void *entityDecode = nullptr;
                bool checkCommands = false;
                void *sequence = nullptr;
                const void *afterSequence = nullptr;
                const void *changeCreate = nullptr;
                bool checkChanges = false;
                struct Templates {
                    void *insert = nullptr;
                    void *(*create)(const void *) = nullptr;
                    void (*copy)(const void *, void *, void *) = nullptr;
                    bool verify = false;
                    bool complete() const { return insert && create && copy; }
                } templates;
                void *gameNew = nullptr, *engineNew = nullptr;
                void *gameMalloc = nullptr, *engineMalloc = nullptr;
                void *gameFree = nullptr, *engineFree = nullptr;
                bool stock = false, checkStock = false, deferSpatial = false, shareSource = false;
                bool earlyStock = false;
                bool extraScenery = false;
                size_t playerLock = 0;
                bool combineLocked = false;
                bool complete() const {
                    return presentSkip && walk && drive && passenger && afterControls && player && blockTick &&
                           blockRange && afterInner && afterInit && afterLoop && afterScript;
                }
            } entry;
            bool reuseNames = false, firstFrame = false;
            int (*getState)(void *, int) = nullptr;
            int (*setState)(void *, int, int) = nullptr;
            size_t hidden = 0;
            load_lookup::Mode mode = load_lookup::Mode::Native;
        } startup;
        struct Changes {
            void *link = nullptr, *unlink = nullptr, *name = nullptr, *model = nullptr;
            void *reset = nullptr, *copy = nullptr, *image = nullptr;
            bool complete() const { return link && unlink && name && model && reset && copy && image; }
        } changes;
        void *child = nullptr, *afterChild = nullptr, *modelSlot = nullptr, *sceneFrame = nullptr;
        void *soundOpen = nullptr, *gameInit = nullptr, *diff = nullptr;
        struct Samples {
            void *create = nullptr, *finish = nullptr;
            const void *caller = nullptr;
        } samples;
        struct Props {
            void *create = nullptr, *open = nullptr, *close = nullptr;
            const void *caller = nullptr;
            void **driver = nullptr;
            const void *driverTable = nullptr, *modelTable = nullptr, *cache = nullptr;
            unsigned (*material)(const uint32_t *) = nullptr;
            bool complete() const {
                return create && open && close && caller && driver && driverTable && modelTable && cache;
            }
        } props;
        struct ActorFrames {
            void *create = nullptr;
            const void *calls[6]{};
            int trafficLocal = 0;
        } actors;
        void *blockDuplicate = nullptr;
        const void *afterBlockDuplicate = nullptr;
        struct PlacementReader {
            void *begin = nullptr, *finish = nullptr, *grow = nullptr;
            bool complete() const { return begin && finish && grow; }
        } placements;
        struct Search {
            void *scan = nullptr, *hit = nullptr, *miss = nullptr;
            bool complete() const { return scan && hit && miss; }
        } search, textures, sources;
        void *textureClose = nullptr;
        const void *textureTable = nullptr;
        const void *textureMethods = nullptr;
        const void *graphMethods = nullptr;
        void *textureLock = nullptr;
        void *pixelWriter = nullptr;
        const void *afterCreateClose = nullptr;
        struct Settle {
            void *calm = nullptr, *tick = nullptr;
            const void *afterInit = nullptr, *afterStep = nullptr;
            size_t wake = 0, position = 0, turn = 0, velocity = 0;
            void *add = nullptr;
            const void *afterGarage = nullptr;
            size_t vehicle = 0, garageActor = 0;
            const void *afterScript[2]{};
            const void *afterParking[2]{};
            const void *afterGrid = nullptr;
            const void *afterSaved = nullptr;
            size_t type = 0, frame = 0, name = 0, local = 0;
            bool complete() const { return calm && tick && afterInit && afterStep && wake &&
                                           add && afterGarage && vehicle && garageActor; }
        } settle;
    } lookup;
    PacingSites pacing{};
};
using Begin = void (*)(void *, const char *);
using End = void (*)();
using Update = void (*)(int);
using Pause = void (*)();
struct Sink {
    Begin begin;
    End end;
    Update update;
    Pause pause;
    void (*draw)() = nullptr;
    int (*render)(unsigned, void *, int) = nullptr;
    void *(*sector)(const void *, const void *) = nullptr;
    int (*keys)(unsigned char *) = nullptr;
    int (*actions)() = nullptr;
    int (*actor)(void *, int) = nullptr;
    int (*hit)(MmlEngineHit *, int) = nullptr;
    int (*effect)(const MmlEngineEffect *) = nullptr;
    int (*saveEvent)(int, int, int, const char *) = nullptr;
    int (*mouse)(void *) = nullptr;
    void (*saveFormat)(unsigned, unsigned) = nullptr;
    int (*release)(void *) = nullptr;
    int (*vehicle)(void *, float) = nullptr;
    int (*hideHud)() = nullptr;
    const char *(*text)(unsigned) = nullptr;
    int (*moveBegin)(void *, float) = nullptr;
    int (*moveEnd)(void *, int) = nullptr;
    int (*contact)(void *, const void *, const void *, void *, const void *) = nullptr;
    int (*debugName)(const char *, int *) = nullptr;
    int (*debugParams)(const char *, void **) = nullptr;
    void (*debugExecute)(void *) = nullptr;
    void (*pick)(void *) = nullptr;
    int (*pedHit)(MmlEngineHit *, int) = nullptr;
    int (*holdMotion)(void *, int) = nullptr;
    int (*vertexFog)(unsigned char *, unsigned, unsigned, int) = nullptr;
    int (*groupBegin)(int, void *, void *) = nullptr;
    void (*groupEnd)() = nullptr;
    void (*skinCopy)(void *, unsigned char *, unsigned, int) = nullptr;
    void *(*walkerBegin)(unsigned, void *) = nullptr;
    void (*walkerEnd)(void *) = nullptr;
    int (*walkerStep)(float *, float *) = nullptr;
    load_lookup::Report loadReport = nullptr;
    void (*loadTrace)(const char *) = nullptr;
    void (*io)(bool, load_lookup::Mode) = nullptr;
    void (*joinFiles)() = nullptr;
    void (*readChanges)(const char *) = nullptr;
    const void *(*textureSource)(pack::Archives *) = nullptr;
    void *(*sample)(void *, const void *, uint32_t, bool *) = nullptr;
    const loading::Catalog *(*props)(unsigned) = nullptr;
    const char *(*scenery)(uint32_t, uint32_t) = nullptr;
    const loading::Placements *(*block)(uint32_t, uint32_t, bool) = nullptr;
    bool (*light)(uint32_t, uint32_t, loading::LightData *) = nullptr;
    void (*sceneReader)(uint32_t, bool) = nullptr;
    void (*entryTick)(bool) = nullptr;
    void (*inventory)(MmlLoadingState &) = nullptr;
    int (*residentRead)(const char *, uint32_t, void *, uint32_t, uint32_t *) = nullptr;
    void (*driver)(void *, unsigned, float *, float *, void (*)(void *, unsigned, float *, float *)) = nullptr;
};

void loadIo(bool begin, load_lookup::Mode mode) noexcept;

// One game thread owns mission updates and presentation.
bool install(const Sites &sites, Sink callbacks);
bool bindWindowClose(void *window) noexcept;
void presented() noexcept;
void sync();
void uninstall();
bool connect();
bool renderReady();
bool bindViews(MmlEngineViews &description);
bool fogReady();
bool lifetimesReady();
MmlEngineSaves saveBindings();
bool fileLayerMatches();
} // namespace hf1
