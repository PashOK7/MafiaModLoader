#pragma once
struct IUnknown;
struct IDirect3DTexture9;
namespace host {
IDirect3DTexture9 *EngineRetainTexture(IUnknown *source);
bool EngineCityBind(void *cache, void **current, void *enable, void *disable,
                    void *bounds, const float *quality);
bool EngineBoundsReady();
bool EngineTextureIndexReady();
bool EngineCityReady();
void EngineCityPrepare(void *scene);
} // namespace host
