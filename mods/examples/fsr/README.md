# AMD FidelityFX Super Resolution

The loader renders the 3D world at the selected preset's resolution and
provides depth, motion and jitter through the public graphics SDK. The
64-bit sidecar runs the AMD FSR SDK over those inputs. The game then draws
its HUD and menus at display resolution.

The runtime selects the upscaler available on the game's GPU. SDK 2.4.0
contains FSR 3.1.6 for supported Direct3D 12 GPUs and FSR 4.1.2 for
supported Radeon GPUs. Native AA keeps the world's display resolution
and uses temporal antialiasing. Options > Mods > FSR has the quality,
sharpening and Off controls. Turn off one upscaler before enabling another.

The optional FSR version setting (`fsr_version`) defaults to Auto (0).
A choice of 3 or 4 requests that major version if the current graphics
device supports it. The sidecar follows the [AMD version selection API](https://gpuopen.com/manuals/fsr_sdk/getting-started/ffx-api/).
It requests IDs and labels together, uses the matching ID for that
context and checks the selected provider before submitting a picture.
Unavailable selections release the render slot. Restore Auto to retry.
The first composite log and state counters distinguish successful
output from setup. Each mission resets its temporal history.

The game half prepares the active viewport, writes three shared textures,
and signals the input fence. The sidecar acknowledges a frame after
queuing its output fence. The game's graphics device waits on that
acknowledged value and composites the same frame. If acknowledgement
misses its deadline, the host displays its fallback and FSR resets
history before accepting the next frame. The submission budget tracks
the last frame interval, bounded to 5–33 ms. The wait ends as soon as
the matching setup and frame arrive. An unrelated reply cannot extend
the deadline. The state command reports the current budget, peak
acknowledgement and worker submission times in microseconds, the number
of successful waits over 5 ms, and actual submission timeouts.
Switching presets, camera cuts
and mission transitions also reset history. A sidecar restart invalidates
its old frame requests and fence values. The client restores native
rendering until the replacement publishes its textures. A cold startup
taking over ten seconds releases the upscaling slot and continues at
native size. A later reply resumes the matching setup automatically.
Changing method or quality cancels the previous request. Off releases
jitter, motion capture and the AMD context.

To build the two halves and the Windows package:

```powershell
python tools/deps.py fsr
cmake --preset x64
cmake --build --preset x64-release --target mod64_fsr mml_sidecar64
cmake --build --preset x86-release --target mod_fsr
python tools/pack.py fsr
```

`fsr.state` reports the active provider, render and display sizes, submitted
frames, missed acknowledgements and history resets. The package includes
AMD's signed upscaling DLLs and the notice from the
[pinned SDK release](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0).
