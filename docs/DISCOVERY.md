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
