# Upscaler

Options > Mods > Upscaler selects Off, AMD FSR or NVIDIA DLSS.
The quality selection is shared. Native AA runs FSR at native size
or selects DLAA on NVIDIA. F12 tries the other compatible provider.
Use a free key for `switch_key` if another mod has already bound F12.
On a detected non-NVIDIA adapter a saved DLSS choice uses FSR without
starting NVIDIA NGX. F12 cannot select a known incompatible provider.
The saved choice survives an automatic fallback. An explicit hotkey
change is saved only once the destination has answered successfully.
**DLSS Picture** exposes the Neural Rendering model A, B and C and the
picture controls. **DLSS Compare** contains the split-screen controls.
**DLSS Advanced** contains the NR preset, the Super Resolution preset
(Default, J, K, L and M), and the diagnostic settings.
**DLSS Advanced > Messages** is off by default. Enable `messages` to
show DLSS status lines such as `DLSS: SR DLAA` when a mission starts,
including on-screen availability warnings. The log still records
diagnostics when messages are off. On x64, change `messages` in
`mml/data/antialiasing/config.json` or use `config.set` for the
`antialiasing` mod. Leave `method` and `quality` unchanged.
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

In binary 0.3.3, `antialiasing.state` reports `version`, `requested`,
`method`, `quality`, a pending `trial`, the fallback `reason` and the
numeric PCI `adapter_vendor` and `adapter_device`. Zero means unknown.
`occupied` indicates another owner of the upscaler slot. Wait for
`ready` and the provider's frame counter before measuring a change.
The older per-mod manifest can remain at 0.3.2 after a binary update.
`antialiasing.fsr_state` and `antialiasing.dlss_state` report the
provider results. For DLSS Super Resolution, `sr.available` reports
availability and `drawn` counts the pictures composited by the game.

For an AMD provider comparison, keep the same save and quality and set
`method` to 1. `fsr_version` defaults to 0 for automatic provider selection.
An explicit 3 or 4 selects a matching provider reported for the current
D3D12 device. An unsupported request releases the upscale slot and logs
a warning. Restore 0 for automatic selection. Check `fsr_state.provider`
and the first composite in the log. A setup message alone does not
establish that a frame was displayed.

The January x64 portable update uses the `antialiasing` ID under
`MML64/mml`. It replaces only the two Upscaler binaries in this mod.
Leave `frame_gen` at 0 during diagnosis and compare the same save with
`method` set to 1 (FSR) and 0 (Off). The optional `fg_stand_in` tests
presentation only. Hardware generation requires separate validation.

The older retail update installs Upscaler over `mml/mods/dlss_nr` and
keeps that mod ID. Its command prefix is `dlss_nr`. The update
retains the existing NVIDIA runtime and both DLSS configuration
files. Upscaler uses the old `on` and `upscale` values to initialize
`method` and `quality` if those keys are missing. The existing
Neural Rendering, Frame Generation and advanced settings continue
to apply when DLSS is selected. Extract the update beside `Game.exe`
and accept replacements. An installation that already contains
another Upscaler or a standalone FSR should keep only the replacement
`dlss_nr` manifest enabled.
