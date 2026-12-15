#include "mml/gfx/frame.hlsli"

struct Prepared {
    float4 color : SV_Target0;
    float depth : SV_Target1;
    float4 motion : SV_Target2;
};

Prepared FsrPrepare(float4 pos : SV_Position) {
    int3 pixel = int3(pos.xy, 0);
    float z = g_sceneDepth.Load(pixel);
    Prepared value;
    value.color = float4(saturate(g_sceneColor.Load(pixel).rgb), 1);
    value.depth = IsSky(z) ? 1 : saturate(g_depthProj.x + g_depthProj.y / max(z, 1e-4));
    value.motion = float4(g_motion.Load(pixel).rg, 0, 0);
    return value;
}

float4 FsrComposite(float4 pos : SV_Position) : SV_Target {
    return float4(saturate(g_sceneColor.Load(int3(pos.xy, 0)).rgb), 1);
}
