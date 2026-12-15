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

The 32-bit half prepares the active viewport, writes three shared textures,
and signals the input fence. The sidecar acknowledges a frame after
queuing its output fence. The game's graphics device waits on that
acknowledged value and composites the same frame. If acknowledgement
misses its deadline, the host displays its fallback and FSR resets
history before accepting the next frame. Switching presets, camera cuts
and mission transitions also reset history. A sidecar restart invalidates
its old frame requests and fence values. The client restores native
rendering until the replacement publishes its textures. Off releases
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
