# Running Win32 SDK mods on Mafia-RE x64

## Direction and baseline

The compatibility target is an existing PE32 MafiaModLoader mod running
against the x64 game, with its own 32-bit MmlHost ABI. A native AMD64 mod
continues to call the host directly. Win32 games keep their architecture
and feature set. Leave the existing optional entry64 helper protocol
independent. Each host advertises working services on its own merits.
In particular, keep the loading and pacing services on Hf1 without
requiring support for them on the retail games.

The December 22 baseline from the installed Hf1 was 257 / 329 SDK
functions and 38 / 43 events. Track native port coverage separately from
the set that can cross a process boundary. A call requiring a process-local
machine address, CPU context, device or private function table needs an
architecture-specific implementation. Keep these functions absent from
the worker and reject unsatisfied manifest requirements before load.

## Coverage

The December 23 x64 host supplies **333 of 333** functions in the
public `MmlHost` and **43 of 43** event types. On a matching installation
`sdk.capabilities` returns empty `missing` and `missing_events` arrays.
The Win32 compatibility worker exposes **309** of these functions.
Both clients can now query `save_dir` for the installed game's [actual
save folder](DISCOVERY.md#sdk-and-support-reports). Update the matching
host and worker together. The append-only layout preserves older mod DLLs.
All three [driver transmission functions](GEARBOX.md) cross the worker
boundary. A Win32 provider receives a car token, a copy of the snapshot
and a writable command. The worker keeps the callback and its context.

The table covers the 23 native additions shipped before `save_dir`.
Nineteen also work from existing Win32 SDK binaries.

| Area | SDK functions | Hf1 native | Win32 worker |
| --- | --- | ---: | ---: |
| Mid-function hooks | `hook_mid` | 1 | 0 |
| Sniper optics | `scope_lens_set`, `scope_lens_state` | 2 | 2 |
| Vehicle force feedback | `ffb_mute`, `ffb_state`, `ffb_device` | 3 | 3 |
| City blocks | `scene_residency`, `scene_residency_state`, `scene_residency_camera` | 3 | 3 |
| Texture work | `scene_texture_prefetch`, `scene_texture_prefetch_state`, `scene_texture_audit`, `scene_texture_audit_read`, `scene_texture_audit_features` | 5 | 5 |
| Scene collection | `scene_draw_collect`, `scene_draw_collect_ex`, `scene_draw_collect_features` | 3 | 0 |
| Character deformation | `skin_set`, `skin_gpu` | 2 | 2 |
| Dynamic objects | `prop_physics_provider_ex`, `prop_physics_motion`, `prop_physics_contact`, `prop_spawn_casings` | 4 | 4 |

For the current difference subtract `compat32.functions` from `functions`.
The 24 process-local entries are listed below. A Win32 mod can target Hf1
if it checks for optional services and all of its mandatory calls are available.

* Addresses, patches and CPU contexts require the matching game architecture.
  This covers `mem_read`, `mem_write`, `module_base`, `hook`, `unhook`,
  `hook_mid` and `code_patch`.
* Private service tables contain function pointers. This covers
  `service_publish` and `service_find`.
* Graphics code can retain devices, resources or callbacks in its own process.
  This covers `render_device`, `gfx_pass`, `gfx_pass_remove`, `gfx_pass_views`,
  `gfx_shared_texture`, `gfx_shared_fence`, `gfx_show`, `gfx_show_limited` and
  `gfx_upscale`.
* The observer group includes `scene_draw_observe`, `scene_draw_geometry`,
  `scene_draw_billboard` and the three scene collection calls in the table.

Scene collection needs a registered observer on the same host. Its material
stages lend real D3D9 COM pointers that a mod can retain and release. A
Win32 mod using that API needs a native x64 implementation of the consumer.
The texture prefetch and audit APIs use no borrowed device pointers and work
from both clients.

## Installation and selection

Build the Win32 target `EngineCompat32` and the x64 host from the same
source. The x64 engine distribution includes `mml/compat32/mml-compat32.exe`.
Copy a mod folder to `mml/mods/<id>` as usual. The loader reads the actual
PE machine and DLL flags. A Win32 `entry` with omitted builds or a supported
retail or port ID goes to the worker. An AMD64 entry still requires explicit
x64 targeting and runs directly. `entry64` continues to mean a sidecar.
Files-only mods without a DLL still use explicit port IDs. No conversion
step, manifest rewrite or second copy of the game is required.

Keep `requires_sdk` and `requires_events` accurate. Check optional members
with MML_HAS in C and C++ or host_has! in Rust. An old binary without a
dependency list cannot declare an implicit assumption about an address,
the game version string or a graphics device. Such a binary can still
fail at load or in a callback. Only install trusted code. A worker isolates
a DLL fault, but runs with the user's permissions.

`sdk.capabilities` lists the native SDK and the `compat32` subset.
`mods.list` reports the runtime, worker PID, error, generation, average
cost per frame in ms and total callback and SDK request counts.
`game_build()` reports the real game. A legacy dependency on the reserved
`core` mod is satisfied only when the integrated world service is ready.
Other dependencies still have to load.

If `mml_mod_load` returns a nonzero code, the worker includes the first
synchronous `MML_LOG_ERROR` from that call in the `mod.load` failure and
the `mods.list` error field. For example, the original 0.1.74 Ragdoll
DLL explicitly requires Mafia 1.0 or 1.2 inside its load function.
On Hf1 the default path reports that reason and removes the failed
generation. A manifest can allow a build that the DLL itself refuses.

## Contract

- A generation has a private live copy, worker, 16 MiB message mapping
  and two directional events. A job closes the process with the host.
  The worker and host compare a generated schema before calling the DLL.
- The worker exposes a Win32 MmlHost. `tools/gen_compat32.py` generates
  record encoders, calls and reverse callbacks from mml.h. Scalars, sized
  records, bounded arrays and nested pointers are transferred as values.
  Game objects are opaque generation-local tokens. The worker keeps model,
  skin and per-frame arrays for their documented lifetimes.
- Projectile providers pass their own 32-bit hit identifier unchanged.
  An exclusion is a moving collision handle. During an impact each side
  remembers its current segment until the callback returns. Passing the
  original segment to `projectile_human_hit` resolves that same host
  contact. Copies, replays and calls outside an impact are rejected.
- The game thread services SDK requests during a callback. Each side
  handles reentrant calls until its own reply arrives. File enumeration
  snapshots matches in one transaction. Each callback runs locally and
  may stop early. An owned CPU job stays in its owner's process. The host
  cancels or drains outstanding work before normal unload.
- The load timeout is 15 s. A regular call has a 2.5 s deadline. A lost
  worker produces MOD_FAULTED and normal owner cleanup on the next frame.
  Reload creates a new generation. No successful stub, raw address or
  device pointer is substituted for an unavailable service.

## Behavioral checks

Run `python -B tests/test_compat32.py` after building both stand-ins,
the Win32 worker and CompatProbe. Use `tests/game/hf1_compat32.py`
with `--native --foreground` and then `--win32 --foreground` on the
verified Hf1 installation. The latter temporarily deploys original Win32
DLLs and manifests, runs reload, timing and ABI checks, then restores
the native package and checks its hashes. Use separate runs with
`--win32 --effects`, `--win32 --bodies` and `--win32 --drops` for particle
and weather callbacks, physical objects and weapon ownership across a
restore. Use `--win32 --seats`, `--win32 --entry` and `--win32 --riders`
to check seat transfer, entry filtering with nested cancellation and
vehicle hit callbacks. `--win32 --dogs` runs the AI and hit filter in
Old Prison, where four dogs are active. Use `--win32 --support` for the
vehicle support mask and script queries. `--win32 --corpse` checks removal
and restoration of the upper body volume. `--win32 --bullets` tests
exclusions, procedural impacts, capsule hits, ownership and teardown.
`--native --optics` and `--win32 --optics` exercise the Mosin, lens,
reticle and live reload with the camera still in mode 5.
Run `--feedback`, `--city`, `--textures` and `--skins` in both modes.
`--native --collect` exercises the observer group. The skin test sends
nested arrays in both directions, checks an invalid bone index, compares
all posed vertices with LS3D and exercises GPU enable, release and reload.
The separate `EngineSkin` CTest checks the [CPU fallback](../knowledge/notes/skinning.md#gpu-pose-readiness-on-both-hosts)
when a vertex read fails, then repeats the read successfully.
Run `--dynamics` and `--casings` in both modes. The former checks native
handoff, walking contacts, spatial audio and batch rollback. The latter
uses a Thompson, a shotgun, a reload and a controlled dropped item.
The dynamics and collection tests compare the installed SDK against
the complete C header, including the worker exclusions.
`--win32 --drivers` needs moving traffic and depends on gun spread.
Run the corresponding `--case` entries of
`engine_ports.py` on both native builds. See the [journal](JOURNAL.md)
for individual measurements. Continue to verify each new native binding
and its compatible subset separately.
