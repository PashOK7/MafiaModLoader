# Launching MafiaModLoader from the usual x64 game entry

## January 2027 local build

The three tested Mafia 2027 launchers work with a native x64 ASI.
The Hf1 inner game works with its menu argument. This is a local test
package. See the [installation guide](../tools/pack/README-MML-x64-ASI.txt)
before choosing a package. Keep existing game binaries, Win32 plugins,
settings and saves. Never replace an unrelated wrapper.

| Entry | Observed game process | Local result |
|---|---|---|
| `Mafia64.exe` | `Mafia64Game.exe` | Menu, save, return, exit |
| `Mafia64-Mods.exe` | `Mafia64ModsGame.exe` | Menu, saves, Free Ride transitions, exit |
| `mafia64-deluxe7.exe` | `Mafia64Deluxe7Game.exe` | Menu, save, return, exit |
| Hf1 inner `Game.exe --steam-menu` | `Game.exe` | Menu, save, exit. Without the argument the inner game exited before the menu. |
| Direct `Mafia64ModsGame.exe --steam-menu` | `Mafia64ModsGame.exe` | Heavy loose resources, city and interior |

The distribution launcher still verifies its own inputs. The modified
retail LAA image failed that check even with no loader. The old CMD remains
usable independently. Do not edit the game to pass a launcher check.

### How it starts

The official [Ultimate ASI Loader v10.1.4](https://github.com/ThirteenAG/Ultimate-ASI-Loader/releases/tag/v10.1.4)
Win64 binary uses the supported `winmm.dll` name. Its `winmm.ini`
lists one extra plugin, `MML64\mml\MafiaModLoader64.asi` in a mixed
folder or `mml\MafiaModLoader64.asi` for standalone Hf1. An existing
compatible x64 host can call the same plugin's `InitializeASI` before
renderer selection. Install only one x64 ASI host. A Win32 host may
still use its existing `dinput8.dll`. The two plugin architectures
remain separate.

The ASI entry runs outside DllMain. It checks its location, package,
executable, discovery results, asset root and private runtime hashes.
A portable package opts in to other compatible sibling executables via
`asi.json`. The selected game's pinned identity still has to match.
The adapter rechecks the live installation. An absent folder, unknown
renderer, late callback or validation error leaves the game alone.
A managed launch that already chose the private renderer needs no
second initialization. The ordinary launcher supplies the variant,
asset and graphics options. The ASI selects **MML's private DXVK**
using the engine's process-local renderer option. The distribution's
renderer files remain untouched. Keeping arbitrary custom renderers
active together with all host graphics features remains open work.

`engine.state.asi` distinguishes the ASI route from a managed launch.
Use the isolated MCP ID described in [discovery](DISCOVERY.md#switching-the-mafia-2027-mods-renderer).
Renaming only the selected `mml` directory disables MML on ordinary
startup. The ASI host and any unrelated plugins remain installed.

### Building for a local installation

Build the [native port](HF1_QUICKSTART.md) and its optional Upscaler
first. Include the `MmlAsi64` target. From the repository root run

```powershell
python tools/deps.py ual64
python tools/pack_asi.py --tag local
python tools/pack_asi.py --tag local --base build/dist/MafiaModLoader-Renegade-x64-Portable-20261225.zip
```

The first packaging command needs an existing standalone engine stage.
The second is optional. It requires the exact local December portable
package with licensed runtimes. It creates incremental ASI and core
updates and a separate fresh-install ZIP. No game executable is
distributed. The core update has no ASI files and leaves ordinary
launcher behavior unchanged. The portable update preserves per-mod
manifests, user data and settings. Do not use the full package over
an existing mod collection.

## Qualification target

A player copies one distribution into an existing installation, starts their usual EXE and sees their existing game, mods and MML. No new command, shortcut, permanent system setting, author-supplied patch or replacement of an existing EXE or DLL. Closing the game and renaming the x64 `mml` directory disables MML. Restoring its name enables it. A shared retail installation keeps its own directory.

Treat this as a qualification target. Discovery runs *after* code has been invited into the game process. A matching engine layout alone cannot guarantee that invitation. A build with no compatible extension point remains unsupported for ordinary launch. Keep the [portable command](DISCOVERY.md#switching-the-mafia-2027-mods-renderer) available independently.

## Qualifying additional builds

The [initial observations](JOURNAL.md#2026-12-24-unchanged-x64-launch-requirement)
cover the renderer selector. Mafia 2027 chooses `m648.dll` in the
launcher. The ASI callback was observed before that module loaded in
the game. Future builds need their own startup check.

1. Inventory documented plugin interfaces already honored in the game and supported Win64 ASI hosts. Check the installed versions and conflict rules. Retail's ASI lifecycle is a reference. A Win64 download alone proves no game support.
2. Start with Mods, then the other three rows. Use a diagnostic plugin that reports only the process identity, callback thread, startup order and unload. Measure the first available callback against renderer creation, first presentation, resource initialization and the first menu. Run from the unmodified normal launcher with a clean environment. Record direct starts separately where supported. Code running only in a parent launcher fails the test.
3. For each row record **early**, **late**, **absent** or **conflict**, with evidence and supported features. Stop at this milestone if no compatible host exists. Do not bypass integrity checks, overwrite a wrapper, alter Windows configuration or count a custom launcher as ordinary startup.

## Criteria for wider support

1. **Optional entry.** Select the matching plugin adapter independently of the SDK. Resolve paths from the verified game directory. Check for the x64 folder before initialization, locks, logging, creating directories or graphics work. Missing means inactive, with no fallback to another installation. Validate the package and reject duplicate initialization. On invalid input keep the original game path available.
2. **Engine discovery.** Reuse the [x64 resolver](DISCOVERY.md). Identify the live modules and layouts, file reader, resource root and save directory. Expose only verified capabilities. Test a shifted compatible build and an ambiguous or incompatible fixture. Avoid per-EXE address tables and per-mod version logic.
3. **Host lifecycle.** Separate the game-thread service loop from the private renderer in `ports/present.h` and `ports/engine.cpp`. Preserve the early factory callback where available, successful first presentation, device creation, reset/loss, frame ordering and shutdown. Attach the Hf1 adapter exactly once. A late start must report missed capabilities. Protect the current private route with the same tests.
4. **Graphics and coexistence.** Retain the distribution's renderer and settings. Qualify the frame, depth, camera, eye views and GPU lifetime contracts on each path. Check overlays, DLAA/FSR and other installed graphics plugins together. Mark unavailable early hooks explicitly. Do not claim equivalent rendering based on a menu screenshot.
5. **Distribution and tooling.** Keep SDK binaries and mod manifests usable. Isolate x64 plugins, settings, logs, helpers and caches from retail. Teach lab status, bridge discovery and deployment about an isolated installation, including stale bridge files and simultaneous retail use. Match the process and directory. Never guess which live instance owns a command.

## Release gate

- For each row capture unmodified baseline, installed/on, renamed/off, restored/on and removed. Repeat with an incomplete package and competing plugin. Preserve hashes of pre-existing binaries and configs, original launch arguments, working directory, profile, saves, resource overrides and renderer selection. No duplicate host, recreated disabled folder, lingering helper or new system setting.
- Compare the same menu and saves under identical settings. Record loose-file names and counts, sample overridden content, check player control, return to menu, reload and clean exit. Include the heavy Mods city and interior. Compare startup, first controllable frame, CPU/GPU pacing and memory against both stock and the portable route. Report cold and warm runs separately.
- Verify FPS Unlock, LoadRemover, Upscaler, an independent native SDK mod and a compatible Win32 SDK mod, individually and together. Run SDK, hot reload, fault, device reset and both retail regressions before promoting a shared change. Keep arbitrary Win32 ASI plugins outside the SDK compatibility claim.
- Publish a matrix of demonstrated launch routes and missing features. Keep the portable option for unresolved rows. A new compiler layout, protected launcher or missing extension interface requires its own qualification.
