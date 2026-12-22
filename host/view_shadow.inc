bool PutShadow(void *scene, uint8_t *cam, const float world[16], float half, float halfY, float nearZ, float farZ, int size, std::string *why) {
    if (!PutOrtho(cam, world, half, halfY, nearZ, farZ, &g_saved.cam, why)) return false;
    g_saved.camera = cam;
    g_saved.callback = At<void *>(scene, kSceneCallback);
    g_saved.mask = At<uint32_t>(scene, kSceneMask);
    g_saved.listener = At<void *>(scene, kSceneListener);
    g_saved.lensCount = At<uint32_t>(scene, kSceneLensCount);
    memcpy(g_saved.rect, static_cast<uint8_t *>(scene) + kSceneRect, sizeof g_saved.rect);
    g_put = true;
    g_putScene = scene;
    At<void *>(scene, kSceneCallback) = reinterpret_cast<void *>(&ViewStage);
    At<uint32_t>(scene, kSceneMask) = 0; // depth only: do not alter Render's enclosing callback flag
    At<void *>(scene, kSceneListener) = nullptr;
    At<uint32_t>(scene, kSceneLensCount) = 0;
    int32_t rect[4] = {0, 0, size, size};
    memcpy(static_cast<uint8_t *>(scene) + kSceneRect, rect, sizeof rect);
    return true;
}
DWORD SafePutShadow(void *scene, uint8_t *cam, const float world[16], float half, float halfY, float nearZ, float farZ, int size, std::string *why, bool *ok) {
    __try { *ok = PutShadow(scene, cam, world, half, halfY, nearZ, farZ, size, why); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) {
        *ok = false;
        DWORD code = GetExceptionCode();
        SafeRestore();
        RestorePartialCamera(cam, &g_saved.cam);
        return code;
    }
}
