# Automatic engine discovery

MafiaModLoader finds code and data in the installed game before setting up
hooks. This works across builds that preserve an understood engine ABI.
An ABI includes calling conventions, object and stack layouts, virtual
methods and ownership rules. A new compiler, layout, renderer or distribution
may change those assumptions. The loader requires evidence for the entire
selected adapter before it uses the resulting addresses.

## Check a folder without starting the game

Use an isolated installation of your own game. Build the [retail loader](../README.md#retail-quick-start)
for a Win32-only inspector, or follow the [x64 build steps](HF1_QUICKSTART.md#build-from-source)
for the inspector that understands both architectures. Python needs the
[port dependencies](../ports/requirements.txt).

```powershell
$game = 'D:\Games\Mafia\Game files'
python -B tools\engine_lab.py --inspect "$game"
```

This reads local executables and the specific DLLs they import. It never
loads them. When several games match, select one by its filename. For
example, to inspect one of the tested x64 variants, run

```powershell
python -B tools\hf1.py inspect --game "$game" --exe Mafia64ModsGame.exe
```

For the full report including rejected checks, run the C++ tool directly.
The retail build puts it in `build\x86\tools`. The x64 build supports both
PE32 and PE32+ and also accepts a retail executable.

```powershell
& 'build\ports-x64\out\Release\MmlResolve.exe' --detail (Join-Path $game 'Mafia64ModsGame.exe')
```

Check `compatible` in the returned JSON. A completed inspection can return
an incompatible result with named reasons in `rejected`. Errors reading or
interpreting the input return a nonzero exit code and an `error`. Incomplete
results omit both `locations` and `bindings_sha256`. The Python commands
exit unsuccessfully for an incompatible or ambiguous selection. Inspection
determines adapter compatibility. It cannot establish the provenance of
an executable or guarantee correct behavior throughout the campaign.

## Install on an x64 derivative

1. Use the same build and requirements as [Hf1](HF1_QUICKSTART.md).
   For the original release, keep the full eleven-image verification.
   For a derivative, inspect the installed game as above.
2. Close that game. Back up the installation and saves. Register the
   directory containing the actual game EXE in `mml.config.json` under
   `labs`. Use `mafia-re-x64` or an additional key such as
   `mafia-re-x64-test`. Keep the existing default. The folder containing
   `A1.dta` must be isolated from other configured installations.
   Both the EXE directory and its parent are supported, in that order.
3. Stage the matching runtime. For example, with the additional key and
   the Mods executable selected, run

```powershell
python -B tools\engine_lab.py --build mafia-re-x64 --stage --lab mafia-re-x64-test --exe Mafia64ModsGame.exe
```

4. Put the launcher in the **game EXE directory**, using a free filename.
   The original Hf1 layout also allows the launcher beside the
   `Mafia-RE-x64` directory. Keep every game executable in place.

```powershell
$built = (Resolve-Path 'build\ports-x64\out\Release\Hf1Launcher.exe').Path
$play = Join-Path $game 'PlayMML.exe'
[System.IO.File]::Copy($built, $play, $false)
$check = Start-Process -FilePath $play -ArgumentList '--check' -WindowStyle Hidden -Wait -PassThru
if ($check.ExitCode -ne 0) { throw 'Recheck the game files, asset directory and MML runtime' }
```

5. Start `PlayMML.exe` or use MCP `game_launch` with the registered lab.
   The game identifies as `mafia-re-x64` regardless of the lab key. The
   original game EXE alone starts without the launcher's setup. The loader
   does not run patch installers or other launchers. Separate options
   supplied by a distribution's launcher may therefore differ.

### Loose assets and archive preloading

The desktop launcher and MCP read optional asset switches from
`mml/launcher.json` beside `engine.json`. For example, a distribution with
unpacked missions, tables and high-resolution maps can use the following
settings with an existing profile 0.

```json
{"profile":0,"loose_files":true,"preload_archives":false}
```

- `loose_files` defaults to false. True passes `MAFIA_RE_MODS=1` to the
  child for readers that implement the distribution's loose-file mode.
  False removes the variable. Even the string `"0"` can enable those readers.
  This option does not convert ASI plugins or add a new file reader.
- `preload_archives` defaults to true. False selects the host's
  `no-preload` mode for this installation only. It avoids cataloguing
  archive entries at startup when most would resolve to external files.
  `loading_model` and `loading_prioritize` are unavailable in this mode.
  Mods should check capabilities. Leave preloading enabled for a normal
  archive-based installation.
- Both switches require JSON booleans. MCP keeps the profile selected in
  the launch request. Changing the settings takes effect at the next start.

Check the game's file log, actual mission, save location and loaded mods.
A matching engine does not establish that the package contains every
required data archive. See the [loose asset test](JOURNAL.md#2026-12-24-loose-assets-and-x64-memory).

#### Switching the Mafia 2027 Mods renderer

The [x64 ASI option](X64_STARTUP_PLAN.md) supports the unmodified
`Mafia64.exe`, `Mafia64-Mods.exe` and `mafia64-deluxe7.exe` launchers.
It validates the actual game before renderer selection. The vendor
launcher must already accept the retail files. Close the game and
rename only `MML64/mml` to `MML64/mml.off` to disable this entry.
Keep retail's root `mml`, ASI and `dinput8.dll` in place.

For the December CMD option, extract the portable package's
`MML64` directory beside `Mafia64ModsGame.exe`. Launch
`MML64/Играть.cmd` ([source](../tools/pack/mafia2027-mods.cmd)).
Keep the complete directory together. The older layout with the CMD and
its own `mml` directly beside the EXE remains supported on a dedicated
installation.

The portable runtime loads from
`MML64/mml/runtime/mafia-re-x64/MmlEngine.dll`. The x64 host selects
`MML64/mml` for its mods, data, helpers, cache, logs and bridge when
loaded from that path. The game directory, loose resources and save root
stay in place. A retail `mml` can therefore coexist. It is never merged
or scanned by the portable package. A registered folder with a nested
engine marker has a separate MCP target, e.g. `1.2:MML64`. The unqualified
ID still addresses the root. Use the exact target in each call. Check
`game_status` and `engine.state.asi` to identify the active route.
A managed MCP launch explicitly selects the private runtime. The ASI
steps aside if that runtime is already selected.

The command runs in the selected mode.
It uses Windows PowerShell 5.1 and the engine's private renderer path
for this process only. In both layouts, `mml` below refers to the folder
beside the command file.
Start through this same command file for both modes. Close the game
before renaming anything.

- With `mml` present the selector checks the named game images and three
  runtime files against `engine.json`, reads `launcher.json` and requests
  `MmlD3D8.dll`. Both file switches must be explicit booleans. A broken
  installation stops with an error.
- Rename the folder to `mml.off` to use the original `m648.dll` and
  `m649.dll` pair from this distribution. Leave `Mafia64-DXVK.conf`
  available for the stock renderer. Loose data remains enabled.
  Restore the name `mml` to use the loader again.
- Run the command with `--check` to print the chosen renderer without
  starting a game. The switch is local to this entry point. Neither
  Windows settings nor the distributor's launcher are modified.

All three reviewed Mafia 2027 launchers explicitly select `m648.dll`.
All three scene libraries and Toiko Hf1 use the private path when set
and search System32 alone for the default D3D8 library otherwise.
The supported ASI callback runs before that choice is consumed by the
scene library. A private renderer file on its own has no effect.

#### High-resolution texture loading

The x64 host accelerates the checked LS3DF 16-bit dither path during
loading. It works with either preload setting. No repacking, new mod or
asset manifest is required. With preloading enabled the archive worker
also omits speculative models with loose material overrides. The normal
reader still decides which files to open.

The host locates the converter through the texture creation calls and
checks the normalized routine before hooking it. An unknown implementation,
unsupported size or format, or disabled `MML_LOAD_MODELS` policy keeps
the native converter. Large CPU buffers can use three helpers alongside
the load thread. Direct3D operations stay on the load thread.

A process-local cache holds the decoded input and converted output for
eligible levels. A lookup compares the entire input, dimensions, format
and floating-point controls. A different file with the same name cannot
supply stale pixels. Cache admission is limited to the smaller of 6 GiB
and 20% of physical RAM, subject to available physical and commit space.
The 4 GiB headroom check applies at admission, not to subsequent game
or graphics allocations. The cache does not replace decoding, mipmap
generation or GPU upload and does not increase VRAM.

For diagnostics, check `Hf1 load: dither` in `mml/logs/mml.log`.
Counts are surface levels, including mipmaps. Set just one of these
environment variables before starting the game and remove it afterward.

- `MML_HF1_CHECK_PIXELS=1` runs both paths and compares every active
  row against the native result. The game uses native output in this mode.
- `MML_HF1_NATIVE_PIXELS=1` forces the original conversion for timing.
  Use the same profile, save and preload settings for both measurements.

On a derivative, `mml/engine.json` records only the selected module names,
hashes, music implementation and save directory under `discovery`. It never
stores resolved addresses. Both the desktop launcher and a matching MCP
server recheck the selected installation before launch. The host resolves
its own bindings in the new process. After a game update inspect it again
and repeat staging with the same `--exe`. Do not copy an old marker over
a different executable. Updating a staged runtime preserves local mod data
and refuses to overwrite a locally changed managed file.

## What was tested

All four x64 selections use the same host and the same catalogue derived
from [one Hf1 reference](MAFIA_RE_X64.md#windows-x64-package-evidence).
There is no table of addresses for Standard, Mods or Deluxe7. The
[archive comparison](MAFIA_RE_X64.md#mafia-2027-archive-comparison) identifies
the specific games and their initial differences.

| Game | Resolved locations | Changed reference locations | Save folder | Music |
|---|---:|---:|---|---|
| Retail 1.2 | 399 | Separate Win32 reference | `savegame` | Retail |
| Retail 1.0 | 487 | Separate Win32 reference | `savegame` | Retail |
| Hf1 | 842 | 0 | `savegame` | Decoder bridge |
| Standard | 842 | 0 | `save64re` | Decoder bridge |
| Mods | 842 | 648 | `save64re` | Native worker |
| Deluxe7 | 842 | 648 | `save64re` | Native worker |

A location can be a function, instruction inside a function, global,
virtual table or supporting check. These counts are independent of the
number of SDK calls. The moved count covers reference fields used by
the adapter and excludes supporting checks and bypassed decoder hooks.
The separate Win32 source port supplies typed callbacks directly.

Each tested x64 game has 939 pieces of instruction and data evidence,
561 checked links and 14 verified continuations. For example, both gear
buttons must call the same shift function. The clutch and mode controls
must belong to the same player input routine used for the first controlled
frame. The [transmission service](GEARBOX.md) shares that entry with the
load timer.

The three additional game executables reached the menu in an isolated
installation. Live checks covered profile 4 save 490, a controlled frame,
LoadRemover, FPS Unlock, Win32 SDK clients, a save-dialog cancellation,
free-ride collision, drawing and sound. The game copies used the same
base resources. Package-specific content, third-party launchers and a
full playthrough were outside these tests.

## How matching works

- [Read PE files](../host/discovery/image.cpp). Identify the renderer,
  archive reader and controller from groups of imported symbols. Confirm
  that the libraries export those functions, match the executable's
  architecture and agree on the archive reader. The executable and local
  DLLs can have different names. Three independent save filename templates
  must identify one local directory.
- [Find instruction windows](../host/discovery/match.cpp). Search executable
  sections for indexed candidates and verify the full normalized window.
  Normalize address operands while preserving opcode and layout evidence.
  Check branch, import, switch and data destinations against section types,
  other named sites and available x64 unwind records. Independent references
  to a global must agree. Duplicates remain ambiguous even at an old address.
- [Bind retail](../host/discovery/retail_live.cpp). Choose game and renderer
  layouts independently, then fill the tables used by the loader and
  current C++ and Rust helpers. A loader that rejects a match never falls
  back to a known address. The historical helpers remain available when
  building against an older host that lacks the table interface.
- [Bind x64](../ports/hf1_resolve.cpp). Resolve the private adapter profile
  in memory. Confirm fourteen splice continuations and the traffic filename
  producer and consumer in their owning functions. Detect the decoder
  path and verify worker shutdown before relying on native playback. At
  startup check the actual loaded module paths and instructions. The
  per-frame and mission loading paths use the resolved bindings directly.

## SDK and support reports

Existing portable SDK mods continue to use their declared capabilities.
A mod that embeds game addresses or an old copy of a low-level retail
helper may need rebuilding to follow relocated code. An actual change in
the engine ABI needs a verified adapter. The Win32 worker has its own
[capability set](COMPAT32.md#coverage).

Use `sdk.capabilities.discovery` in the running process. It contains the
module identities, matched layouts or x64 evidence, counts, timing and
failure details. A source adapter can return null. The x64 `engine.state`
also separates the resolver report in `discovery` from `installation`.
Compare `bindings_sha256` with the offline report to verify every named
location independently of ASLR. It covers the sorted name, module role,
module-relative address and witness count. Only the offline `--detail`
option emits concrete addresses. `lookup_us` measures resolver work,
excluding process launch and the time to reach a playable frame.

Use `MML_HAS(host, save_dir)` or Rust `Host::save_dir()` for a mod that
needs the actual save directory. Prefer the normal SDK save APIs for mod
state. Use mod-owned data folders for other persistent data.

## Reproduce the checks

Regular builds consume the checked-in catalogues. Regeneration is a
maintainer operation using the reviewed reference images and the Python
dependencies. Keep binaries and intermediate image data out of Git.

```powershell
python -B tools\discovery_tables.py
python -B tools\gen_retail.py --retail12 "$retail12" --retail10 "$retail10" --check
python -B tools\gen_discovery.py --reference "$hf1" --check
python -B tests\game\discovery_images.py --game 1.2 --game 1.0 --game mafia-re-x64
python -B tests\game\run.py --game 1.2 --game 1.0 --profile 1.2=4 --profile 1.0=Run discovery.bindings
python -B tests\game\hf1_discovery.py --lab mafia-re-x64-test --profile 4 --slot 490 --scene --win32
```

The first four commands are read-only. The image test edits copies in
memory and covers relocation, duplicated code, conflicting references,
renamed dependencies and inconsistent save templates. The paired retail
test compares both live sets to the offline locations. The last command
launches and closes the selected lab. It needs the local build, matching
MCP server, default example settings, Win32 fixtures and an existing test
profile and save. See the [journal](JOURNAL.md) for run-specific evidence.
