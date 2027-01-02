# Mafia-RE x64 on Windows

Use `main` to build the experimental native x64 loader, its launcher and example mods.
The [retail downloads](https://github.com/PashOK7/MafiaModLoader/releases/tag/v0.1)
cover Mafia 1.0 and 1.2. The 64-bit sidecar in a retail package runs helpers for a
32-bit game. This guide runs the game itself in a 64-bit process.

## Identify the game

For another x64 installation, including the three tested
[Mafia 2027 variants](MAFIA_RE_X64.md#mafia-2027-archive-comparison), build
the loader below and follow [automatic discovery](DISCOVERY.md). The
`verify` command in this section is specific to the original Hf1 release.

Use an isolated copy of your own Mafia (2002) with the Windows **Ultra Hotfix 1**
from [Toiko's 64-bit Community Patch on ModDB](https://www.moddb.com/mods/mafia-the-city-of-lost-heaven-remastered/downloads/mafia-the-city-of-lost-heaven-64-bit-community-patch).
The reviewed package identifies itself as
`Mafia-RE x64 | Ultra 600 m Music / Steam Hotfix 1`. The page can change.
Identify the download by its contents.

| Reviewed input | Value |
|---|---|
| Package | `Mafia-RE-Ultra-Hf1.exe`, 5,578,752 bytes |
| Package SHA-256 | `dcb54954a62a17532417744692316ae6f3462103515f109910f7ba0002b778eb` |
| Installed `Mafia-RE-x64\Game.exe` SHA-256 | `2332f9324961a084de1fa24d59bf4b819c96d96509d1fc8c96ffb7cc250cdd6e` |
| Build ID for MML and mods | `mafia-re-x64` |

The [machine-readable profile](../ports/toiko-hf1.json) pins all 11 images and
the sites the adapter uses. The [package notes](MAFIA_RE_X64.md#windows-x64-package-evidence)
describe the four deltas and the separate [x86 reference source](MAFIA_RE_X64.md#source-coverage-for-the-current-sdk).
There is no verified x64 source commit for this package. The x86 source tree,
private reverse-engineering files and other people's saves are unnecessary.
Other compatible installations can have a different file set.
Keep the checks intact. MML contains no game, patch installer or game resources.

## Get the source

Use Windows x64, Git, 64-bit Python 3.10+, CMake 3.24+, Visual Studio 2022
with Desktop development with C++, MSVC v143 x86 and x64 tools, a Windows SDK
and stable Rust with the `x86_64-pc-windows-msvc` toolchain. The renderer uses
Vulkan via a private DXVK build. Run the following in PowerShell. Substitute your
own paths and check the exit code of each step before continuing.

```powershell
git clone --branch main --single-branch https://github.com/PashOK7/MafiaModLoader.git
Set-Location MafiaModLoader
git rev-parse HEAD
python -m venv build\hf1-env
$env:Path = "$PWD\build\hf1-env\Scripts;$env:Path"
python -m pip install -r ports\requirements.txt
```

If you already have the game patched, verify the **inner folder**. Its parent
holds the original data archives including `A1.dta`. This check is read-only
and works before building the loader.

```powershell
$assets = 'D:\Games\MafiaHf1'
$game = Join-Path $assets 'Mafia-RE-x64'
python -B tools\hf1.py verify --game "$game"
```

If you have the original package and a clean Mafia 1.2 installation, you
can first check both together. This reconstructs the expected images in memory.
It neither runs the installer nor writes the game files.

```powershell
python -B tools\hf1.py verify --patch 'D:\Downloads\Mafia-RE-Ultra-Hf1.exe' --retail 'D:\Games\Mafia12'
```

The original 1.2 `Game.exe` input has SHA-256
`303eb95ee2de3433511ce0cb518921dcb96b62b0f64ebfcc436723ff5083f298`.
A patched retail executable can fail this check. Use matching originals for
`Game.exe`, `IJoy.dll`, `LS3DF.dll` and `rw_data.dll`.

For the original release, run `verify --game` on the installed Hf1 copy.
A successful check reports `Mafia-RE-Ultra-Hf1`, 11 images and the native profile.
If a hash differs, stop and check the patch and original game version. Do not
substitute a retail executable or rename a different build to pass a check.

## Build from source

```powershell
python -B tools\hf1.py deps
python -B tools\hf1.py build -j 4
```

`deps` fetches the pinned [DXVK sources and submodules](https://github.com/doitsujin/dxvk/tree/83247ae03db742faee609d31619a86dcdbfe0a3e),
Vulkan headers, glslang and [three DirectX 8.1 headers](https://github.com/Marvisak/dx81sdk/tree/b398787d95b54c2432788bbdb1126bca1e82a43a/include)
under `third_party/_deps`. Cargo may need network access for locked crates.
The build compiles the Win32 compatibility worker, AMD64 host, matching D3D8/D3D9
pair, launcher and examples. It creates and rechecks a local bundle under
`build/engine-labs`. Neither command modifies a game. Use fewer jobs on a
memory-constrained machine.

For the optional port tests, install the Win32 Rust target, then run the
following **instead of** the regular build. This also builds the MCP server.
Close any clients holding that build of the server first. Tests requiring private
game inputs can skip on a fresh checkout.

```powershell
rustup target add i686-pc-windows-msvc
python -B tools\hf1.py build --tests -j 4
```

## Install and play

1. Close the target game. Back up the copy and saves you plan to use.
2. Create `mml.config.json` at the repository root, using absolute paths.
   If a config already exists, merge just the `mafia-re-x64` entry into `labs`
   and keep your other entries and default. An x64-only config can be this small.

```json
{
  "game_dir": "D:/Games/MafiaHf1/Mafia-RE-x64",
  "labs": {
    "mafia-re-x64": "D:/Games/MafiaHf1/Mafia-RE-x64"
  }
}
```

3. Check that the configured folder is the same one you verified. Its asset
   root must be separate from other configured games. Stage the runtime and
   examples into the inner folder.

```powershell
python -B tools\engine_lab.py --build mafia-re-x64 --stage
```

4. Choose a startup route. The optional [native x64 ASI](X64_STARTUP_PLAN.md)
   uses the existing inner game. Build `MmlAsi64`, run
   `python tools/deps.py ual64` and `python tools/pack_asi.py --tag local`.
   Extract **ASI-Standalone-Addon** beside the staged inner `Game.exe`
   only when `winmm.dll` and `winmm.ini` are both absent there. Keep
   the original files. Use `Game.exe --steam-menu` from that directory
   and check `engine.state.asi`. With this route skip step 5. For Mafia
   2027, use the separate mixed-folder guide linked above.

   For the desktop launcher route, put the **launcher** beside `A1.dta`.
   Choose a free filename. This first-install
   example refuses to replace an existing file. Leave both the original retail
   `Game.exe`, if present, and `Mafia-RE-x64\Game.exe` untouched.

```powershell
$built = (Resolve-Path 'build\ports-x64\out\Release\Hf1Launcher.exe').Path
$play = Join-Path $assets 'PlayMML.exe'
[System.IO.File]::Copy($built, $play, $false)
$check = Start-Process -FilePath $play -ArgumentList '--check' -Wait -PassThru
if ($check.ExitCode -ne 0) { throw 'Check the Hf1 files, asset root and staged runtime' }
```

5. Double-click `PlayMML.exe`. By default the game handles profile selection.
   To select an existing numbered profile on every launch, put a local file
   `Mafia-RE-x64\mml\launcher.json` beside `engine.json` with e.g. `{"profile":2}`.
   Use your own profile number (0 to 999). `--profile N` overrides it for one
   launch. Omit the file for first use or to return to the game's behavior.
   The launcher starts the original inner executable with its private renderer
   and exits. Python and the MCP server are optional while playing. Starting
   the inner executable directly without an ASI host omits the loader setup.

On updates, rebuild and repeat `--stage` with the game closed. It checks hashes,
preserves user overrides in `mml/data` and refuses to overwrite locally changed
managed files. Review any conflicts before updating. Back up and refresh the
outer launcher only after confirming that it is the one you installed.
To return to the original setup, use the unmodified game copy. Keep changed
saves and mod data separate when restoring a backup.

## Verify the running game

The inner `mml/logs/mml.log` should report the engine ABI and loaded mods.
Keep the build folder available for background launch through MCP. The
server compares the installed `MmlEngine.dll` byte for byte with the host
in its checkout. If it reports `background launch needs the x64 host staged
from this build`, use the matching checkout or rebuild and stage from the
checkout that runs the server. Use `engine_lab.py --stage` for engine ports.
The retail `deploy` command refuses them.
For agent access, build `cargo build --release --locked --manifest-path mcp/Cargo.toml`
if you skipped `--tests`, then follow [agent setup](AGENT_SETUP.md).
Use the `game_status` tool with `{"game":"mafia-re-x64"}` first. The following
are arguments to the MCP `call` tool, one at a time.

```json
{"game":"mafia-re-x64","method":"sdk.capabilities"}
```
```json
{"game":"mafia-re-x64","method":"mods.list"}
```

Expect `pointer_bytes` 8 and `compat32.pointer_bytes` 4. The verified native
adapter implements [333 SDK functions and 43 events](COMPAT32.md#coverage).
Existing Win32 SDK DLLs are recognized automatically and can use 309 functions
through the worker. Check requirements and `mods.list` for each mod.
A hardcoded address, retail build check or dependency on a process-local
pointer can still require changes. AMD64 mods run only on a compatible x64 host.

## Start a native mod

| Example | What to try |
|---|---|
| [LoadRemover in C](../mods/examples/load_remover/README.md) | Claim the loading screen independently of other loading optimizations. Opt in with `mod.load`. |
| [FPS Unlock in C++](../mods/examples/fps_unlock/x64.md) | Request the game clock, toggle with F11 and inspect frame and simulation rates. Enabled in the Hf1 development bundle. |
| [Hello Rust](../mods/examples/hello_rust/src/lib.rs) | Build the same Rust client for the MSVC x64 target. The port packaging step supplies its native manifest. |

To rebuild only the first two DLLs after configuring the port, run

```powershell
cmake --build build/ports-x64 --config Release --target load_remover fps_unlock
```

Find each built folder under `build/ports-x64/out/Release/mml/mods`.
For your own mod, choose a unique folder and `id`, build an AMD64 DLL against
[the public header](../sdk/include/mml/mml.h) and place the folder under
`Mafia-RE-x64/mml/mods`. The DLL in `entry` runs in the game. Reserve `entry64`
for an out-of-process sidecar. For example, save this as `mod.json` in a new
project directory.

```json
{
  "id": "my_mod",
  "version": "0.1.0",
  "entry": "my_mod.dll",
  "enabled": true,
  "builds": ["mafia-re-x64"],
  "requires_sdk": ["log"]
}
```

The matching `my_mod.c` needs only the public SDK.

```c
#include "mml/mml.h"

MML_EXPORT uint32_t mml_mod_api(void) { return MML_API_VERSION; }

MML_EXPORT int mml_mod_load(const MmlHost *host, MmlMod *mod) {
    if (!MML_HAS(host, log)) return 1;
    host->log(mod, MML_LOG_INFO, "Hello from my_mod");
    return 0;
}

MML_EXPORT void mml_mod_unload(MmlMod *mod) { (void)mod; }
```

In the **x64 Native Tools Command Prompt for VS 2022**, open the directory
containing these two files and use your checkout's include directory.

```bat
set "MML_SDK=D:\Dev\MafiaModLoader\sdk\include"
cl /nologo /W4 /O2 /MT /LD /I"%MML_SDK%" my_mod.c /link /OUT:my_mod.dll
```

Copy `mod.json` and `my_mod.dll` to `Mafia-RE-x64\mml\mods\my_mod\`.
On the next launch look for `Hello from my_mod` in `mml/logs/mml.log`.
For an already running game, send
`{"game":"mafia-re-x64","method":"mod.load","params":{"id":"my_mod"}}`
to MCP `call`. After replacing the DLL use `mod.reload` with the same ID.

Declare all required SDK calls and events, check optional features, and keep
engine-specific hooks in the adapter. See [targeting rules](MODDING.md#targeting-the-engine-ports),
[frame timing](FRAME_PACING.md), [known gaps](ROADMAP.md#known-gaps) and
[validation notes](STATUS.md) before relying on a particular version or behavior.
