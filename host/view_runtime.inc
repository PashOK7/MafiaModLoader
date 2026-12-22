// The adapter supplies the verified scene layout, camera access and render gates.
// Keep ownership, camera restoration and target composition identical on both ABIs.
constexpr int kMaxViews = 8;
LARGE_INTEGER g_freq;
struct View {
    MmlMod *mod;
    int handle;
    int w, h;
    MmlViewFn fn;
    void *user;
    unsigned drawn = 0, skipped = 0, faults = 0;
    double ms = 0;   // smoothed CPU time of a drawing
    std::string last = "not drawn yet";
    float eye[3] = {}, fwd[3] = {};
};
std::vector<View> g_views;
int g_nextHandle = 1;
// What a view changes, kept to be put back: the camera's, and the scene's callback, listener, flares and rectangle.
struct Saved {
    CamSaved cam;
    uint8_t *camera;
    void *callback, *listener;
    uint32_t mask, lensCount;
    int32_t rect[4];
};
Saved g_saved;
bool g_put;
void *g_putScene;

void Restore() {
    if (!g_put) return;
    g_put = false;
    void *scene = g_putScene;
    uint8_t *cam = g_saved.camera;
    RestoreCam(cam, g_saved.cam);
    At<void *>(scene, kSceneCallback) = g_saved.callback;
    At<uint32_t>(scene, kSceneMask) = g_saved.mask;
    At<void *>(scene, kSceneListener) = g_saved.listener;
    At<uint32_t>(scene, kSceneLensCount) = g_saved.lensCount;
    memcpy(static_cast<uint8_t *>(scene) + kSceneRect, g_saved.rect, sizeof g_saved.rect);
}
DWORD SafeRestore() { __try { Restore(); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { g_put = false; return GetExceptionCode(); } }

int __stdcall ViewStage(int stage, int, int);
int g_stageHandle;
bool g_viewStageComplete;

// The scene's camera turned into the view's (see the top). False with why: nothing is left changed.
bool Put(void *scene, uint8_t *cam, const MmlViewCamera &c, int w, int h, std::string *why) {
    if (!PutCamera(cam, c, &g_saved.cam, why)) return false;
    g_saved.camera = cam;
    g_saved.callback = At<void *>(scene, kSceneCallback);
    g_saved.mask = At<uint32_t>(scene, kSceneMask);
    g_saved.listener = At<void *>(scene, kSceneListener);
    g_saved.lensCount = At<uint32_t>(scene, kSceneLensCount);
    memcpy(g_saved.rect, static_cast<uint8_t *>(scene) + kSceneRect, sizeof g_saved.rect);
    g_put = true;
    g_putScene = scene;
    // the scene: the loader's callback, no listener, no lens flares on its list, the view's rectangle
    At<void *>(scene, kSceneCallback) = reinterpret_cast<void *>(&ViewStage);
    At<uint32_t>(scene, kSceneMask) = 1u << 1;
    At<void *>(scene, kSceneListener) = nullptr;
    At<uint32_t>(scene, kSceneLensCount) = 0;
    int32_t rect[4] = {0, 0, w, h};
    memcpy(static_cast<uint8_t *>(scene) + kSceneRect, rect, sizeof rect);
    return true;
}
DWORD SafePut(void *scene, uint8_t *cam, const MmlViewCamera &c, int w, int h, std::string *why, bool *ok) {
    __try { *ok = Put(scene, cam, c, w, h, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ok = false;
        DWORD code = GetExceptionCode();
        SafeRestore();
        RestorePartialCamera(cam, &g_saved.cam);
        return code;
    }
}
DWORD SafeRender(RenderFn render, void *driver, void *scene, int view = -1) {
    __try {
        if (view >= 0) RenderWithVisibility(view, render, driver, scene);
        else render(driver, scene);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

int __stdcall ViewStage(int stage, int, int) {
    if (stage == 1 && !g_shadowDrawing) {
        if (!GfxViewSkyOnly()) RenderViewWorld(g_stageHandle);
        GfxViewStage1();
        g_viewStageComplete = true;
    }
    return 0;
}

struct PlaceCall { View *v; MmlViewCamera *c; int r; };
void CallPlace(void *p) {
    auto *pc = static_cast<PlaceCall *>(p);
    pc->r = pc->v->fn(pc->c, pc->v->user);
}

double NowMs() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return 1000.0 * t.QuadPart / g_freq.QuadPart; }

void DrawOne(View &v, void *driver, void *scene, uint8_t *cam, RenderFn render) {
    MmlViewCamera c;
    GameCamera(cam, &c);
    PlaceCall pc{&v, &c, 0};
    if (!ModCall(v.mod, CallPlace, &pc, "its scene view's function")) return;
    // Placement can remove itself before its first target is allocated.
    if (!ModAlive(v.mod) || !ViewOwns(v.mod, v.handle)) return;
    if (!pc.r) { v.skipped++; v.last = "skipped: its function said 0"; return; }
    if (c.flags & ~(MML_VIEW_CLIP | MML_VIEW_OWN_SECTOR | MML_VIEW_SKY_ONLY)) {
        v.skipped++; v.last = "skipped: unsupported scene-view flags"; return;
    }
    c.size = sizeof c;
    double t0 = NowMs();
    std::string why;
    const float *clip = (c.flags & MML_VIEW_CLIP) ? c.clip : nullptr;
    unsigned w = static_cast<unsigned>(v.w), h = static_cast<unsigned>(v.h);   // (0, 0: the bridge gives the frame's)
    if (!GfxViewBegin(v.handle, &w, &h, clip, c.flags, &why)) {
        v.skipped++;
        v.last = "skipped: " + why;
        return;
    }
    bool ok = false;
    DWORD code = SafePut(scene, cam, c, static_cast<int>(w), static_cast<int>(h), &why, &ok);
    float view[16] = {}, proj[16] = {}, eye[3] = {};
    bool drawn = false;
    if (ok) {
        memcpy(view, cam + kCamView, sizeof view);
        memcpy(proj, cam + kCamProj, sizeof proj);
        memcpy(eye, cam + kCamWorld + 48, sizeof eye);
        GfxViewBackdrop(reinterpret_cast<const float *>(cam + kCamBackView));
        g_viewStageComplete = false;
        g_stageHandle = v.handle;
        g_drawing = true;
        DWORD rc = SafeRender(render, driver, scene, v.handle);
        g_drawing = false;
        g_stageHandle = 0;
        DWORD bc = SafeRestore();
        drawn = rc == 0 && bc == 0 && g_viewStageComplete;
        char hex[16];
        snprintf(hex, sizeof hex, "%08X", static_cast<unsigned>(rc));
        if (rc) { v.faults++; v.last = std::string("a fault inside LS3D's drawing (exception ") + hex + ")"; }
        else if (bc) { v.faults++; v.last = "a fault while the camera was put back"; }
        else if (!g_viewStageComplete) { v.skipped++; v.last = "no post-scene callback"; }
    } else {
        v.skipped++;
        v.last = code ? "skipped: a fault while the camera was set" : "skipped: " + why;
    }
    GfxViewEnd(drawn, view, proj, eye);
    if (!drawn) return;
    v.drawn++;
    v.last = "drawn";
    memcpy(v.eye, eye, sizeof eye);
    v.fwd[0] = view[2]; v.fwd[1] = view[6]; v.fwd[2] = view[10];
    double ms = NowMs() - t0;
    v.ms = v.drawn == 1 ? ms : v.ms * 0.9 + ms * 0.1;
}
