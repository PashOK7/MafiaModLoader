int ViewAdd(MmlMod *mod, int w, int h, MmlViewFn fn, void *user, std::string *err) {
    if (!fn) { *err = "no function"; return 0; }
    if (w < 0 || h < 0 || w > 8192 || h > 8192 || (!w) != (!h)) { *err = "a size of 1..8192 each, or 0, 0 (the frame's)"; return 0; }
    if (std::count_if(g_views.begin(),g_views.end(),[&](const View &v) { return v.mod==mod; }) >= kMaxViews) {
        *err = "eight views already for this owner"; return 0;
    }
    if (g_views.size()>=64) { *err="64 scene views already";return 0; }
    View v{mod, g_nextHandle++, w, h, fn, user};
    g_views.push_back(v);
    return v.handle;
}

void ViewRemove(MmlMod *mod, int handle) {
    FrameViewRemove(mod, handle);
    if (handle == 0) {
        if (g_ov.mod == mod) g_ov = Override{};
        CameraProvider(mod, 0, nullptr, nullptr);
    }
    for (auto it = g_views.begin(); it != g_views.end();) {
        if (it->mod == mod && (handle == 0 || it->handle == handle)) {
            GfxViewForget(it->handle);
            it = g_views.erase(it);
        } else {
            ++it;
        }
    }
}

bool ViewOwns(MmlMod *mod, int handle) {
    return std::any_of(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle && v.mod == mod; });
}

void ViewsDraw(void *driver, void *scene, RenderFn render) {
    if (g_views.empty() || !ViewGameReady() || g_drawing) return;
    if (!g_freq.QuadPart) QueryPerformanceFrequency(&g_freq);
    if (!EnsureHooks()) {
        for (View &v : g_views) { v.skipped++; v.last = "skipped: " + g_hookWhy; }
        return;
    }
    std::vector<int> handles;   // (a view's function may add or take back views)
    for (const View &v : g_views) handles.push_back(v.handle);
    for (int handle : handles) {
        auto it = std::find_if(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle; });
        if (it == g_views.end() || !ModAlive(it->mod)) continue;
        uint8_t *cam = nullptr;
        if (SafeCamera(scene, &cam) || !cam) { it->skipped++; it->last = "skipped: the scene's camera is not LS3D's I3D_camera"; continue; }
        View copy = *it;
        DrawOne(copy, driver, scene, cam, render);
        it = std::find_if(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle; });
        if (it != g_views.end()) *it = copy;
    }
}

bool ViewMethod(const std::string &method, const std::string &paramsJson, std::string *reply, bool *ok) {
    if (method != "view.state" && method != "view.show") return false;
    *ok = true;
    json p = json::parse(paramsJson.empty() ? "null" : paramsJson, nullptr, false);
    if (method == "view.show") {
        int handle = p.is_object() ? p.value("handle", 0) : 0;
        auto it = std::find_if(g_views.begin(), g_views.end(), [&](const View &v) { return v.handle == handle; });
        if (it == g_views.end()) { *ok = false; *reply = "no such view (view.state lists them)"; return true; }
        float rect[4] = {};
        if (p.contains("rect") && p["rect"].is_array() && p["rect"].size() == 4)
            for (int i = 0; i < 4; i++) rect[i] = p["rect"][i].get<float>();
        GfxViewShow(handle, rect);
        *reply = json({{"handle", handle}, {"rect", {rect[0], rect[1], rect[2], rect[3]}}, {"shown", rect[2] > 0}}).dump(-1, ' ', false, json::error_handler_t::replace);
        return true;
    }
    json views = json::array();
    auto r3 = [](double v) { return std::round(v * 1000) / 1000; };
    for (const View &v : g_views)
        views.push_back({{"mod", ModIdOf(v.mod)}, {"handle", v.handle}, {"size", {v.w, v.h}}, {"drawn", v.drawn}, {"skipped", v.skipped},
                         {"faults", v.faults}, {"last", v.last}, {"cpu_ms", r3(v.ms)},
                         {"eye", {v.eye[0], v.eye[1], v.eye[2]}}, {"fwd", {v.fwd[0], v.fwd[1], v.fwd[2]}}});
    json out = {{"views", views}, {"hooked", g_hooked},
                {"audio", {{"main_updates", ViewMainAudio()}, {"aux_skipped", ViewSkippedAudio()}}}};
    if (!ViewGameReady()) out["note"] = "no game known: no view is drawn";
    else if (g_hooksTried && !g_hooked) out["note"] = "no view is drawn: " + g_hookWhy;
    *reply = out.dump(-1, ' ', false, json::error_handler_t::replace);
    return true;
}
