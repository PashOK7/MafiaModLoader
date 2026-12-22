# Upscaler

Options > Mods > Upscaler selects Off, AMD FSR or NVIDIA DLSS.
The quality selection is shared. Native AA runs FSR at native size
or selects DLAA on NVIDIA. F12 switches between FSR and DLSS.
**DLSS Picture** exposes the Neural Rendering model A, B and C and the
picture controls. **DLSS Compare** contains the split-screen controls.
**DLSS Advanced** contains the NR preset, the Super Resolution preset
(Default, J, K, L and M), and the diagnostic settings.
The game draws its native HUD over the chosen provider's output.

The optional Mafia-RE laboratory builds support FSR 3.1.6 and DLSS SR
with their private DXVK renderer, including switching at runtime.
Use F12 and the config service on those builds until mod menus are
available. The local lab stage validates the vendor runtimes separately.
FSR leaves the world at native resolution without jitter while the first
GPU dispatch completes, discards that image and starts with fresh history.
DLSS starts at the display resolution and lowers the render size
after it produces a frame. If DLSS stops producing frames, the game
returns to the display resolution and resumes upscaling when frames
arrive again. Update both DLLs together for a hot reload.

The shared entry point owns the method setting and deactivates the
previous provider before enabling the next. Deactivation withdraws
its upscaler, motion and jitter requests and the optional DLSS
Frame Generation callback. Both providers use the same mod handle,
with separate sidecar channels and resources.

Build `mod_antialiasing` on x86 and `mod64_antialiasing` and
`mml_sidecar64` on x64. Fetch AMD headers and runtime with
`python tools/deps.py fsr`. Enable `MML_NGX` when configuring the
x64 build for DLSS. `python tools/pack.py fsr` stages the shared
mod with AMD's runtime. DLSS Super Resolution uses an optional
licensed `nvngx_dlss.dll` next to the mod manifest.

`antialiasing.state` reports the selected method and quality.
`antialiasing.fsr_state` and `antialiasing.dlss_state` report the
provider results. For DLSS Super Resolution, `sr.available` reports
availability and `drawn` counts the pictures composited by the game.

The Renegade update installs Upscaler over `mml/mods/dlss_nr` and
keeps that mod ID. Its command prefix is `dlss_nr`. The update
retains the existing NVIDIA runtime and both DLSS configuration
files. Upscaler uses the old `on` and `upscale` values to initialize
`method` and `quality` if those keys are missing. The existing
Neural Rendering, Frame Generation and advanced settings continue
to apply when DLSS is selected. Extract the update beside `Game.exe`
and accept replacements. An installation that already contains
another Upscaler or a standalone FSR should keep only the replacement
`dlss_nr` manifest enabled.
