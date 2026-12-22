bool ViewDrawShadow(void *driver, void *scene, RenderFn render, const float world[16], float half, float halfY, float nearZ, float farZ, int size,
                    float viewProj[16], float backView[16], std::string *why) {
    if (!driver || !scene || !render || g_drawing) { *why = "no game, or a view is being drawn"; return false; }
    void *props[19], *cachedViewport = nullptr;
    if (!ShadowBindings(props, &cachedViewport, render, why)) return false;
    uint8_t *cam = nullptr;
    if (SafeCamera(scene, &cam) || !cam) { *why = "the scene's camera is not LS3D's I3D_camera"; return false; }
    bool ok = false;
    DWORD cached[19];
    for (int i = 0; i < 19; ++i) memcpy(&cached[i], props[i], sizeof(DWORD));
    DWORD viewport[6];memcpy(viewport,cachedViewport,sizeof viewport);
    auto *device=static_cast<IDirect3DDevice9 *>(RenderDevice(9));
    IDirect3DStateBlock9 *states=nullptr;
    if (!device || FAILED(device->CreateStateBlock(D3DSBT_ALL,&states))) { *why="cannot preserve shadow render state";return false; }
    DWORD code = SafePutShadow(scene, cam, world, half, halfY, nearZ, farZ, size, why, &ok);
    if (!ok) { states->Apply();states->Release();if (code) *why = "a fault while the camera was set"; return false; }
    memcpy(viewProj, cam + kCamViewProj, 64);
    memcpy(backView, cam + kCamBackView, 64);
    ShadersShadowBegin(backView);   // (shaders.cpp: the sky told apart by its view)
    g_stageHandle = 0;
    g_drawing = true;
    g_shadowDrawing = true;
    // The sun is not the player's eye: camera occluders cannot remove its casters. Give the driver's setting back
    // before the frame and reflection views draw. LS3D handles materials, alpha tests and every live actor itself.
    using GetRs = int(__stdcall *)(void *, int);
    using SetRs = int(__stdcall *)(void *, int, int);
    auto getRs = (*reinterpret_cast<GetRs **>(driver))[6];
    auto setRs = (*reinterpret_cast<SetRs **>(driver))[5];
    const int occlusion = getRs(driver, 39);
    setRs(driver, 39, 0);
    DWORD rc = SafeRender(render, driver, scene);
    setRs(driver, 39, occlusion);
    ShadersShadowEnd();
    g_shadowDrawing = false;
    g_drawing = false;
    DWORD bc = SafeRestore();
    states->Apply();states->Release();
    for (int i = 0; i < 19; ++i) memcpy(props[i], &cached[i], sizeof(DWORD));
    memcpy(cachedViewport,viewport,sizeof viewport);
    char hex[16];
    snprintf(hex, sizeof hex, "%08X", static_cast<unsigned>(rc ? rc : bc));
    if (rc) { *why = std::string("a fault inside LS3D's drawing (exception ") + hex + ")"; return false; }
    if (bc) { *why = "a fault while the camera was put back"; return false; }
    return true;
}
