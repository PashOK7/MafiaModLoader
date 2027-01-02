# Architecture

This describes the current source mechanisms. [STATUS.md](STATUS.md) records validation and open defects;
[the update notes](PATCHNOTES_2026-11-15.md) describe migration from the October 31 main.

Ordinary game windows resize through `host/fullscreen.cpp`: a sizing frame, root/child window synchronization,
coalesced between-frame native device reset, scene viewport/camera aspect/HUD/menu rebuild and failure recovery. The graphics bridge
releases D3D9 resources while retaining its D3D11 device and mod registrations; mods receive reset lifecycle events.
Details and both builds' native paths: `knowledge/notes/window.md`. Exclusive/bridge-borderless modes are unchanged.

Rendering features follow **host mechanism / public SDK / mod policy**. The atmosphere service in
`host/atmosphere.cpp` owns copied, validated requests, arbitration and frame snapshots; `render.cpp`/`gfx.cpp`
own native-state restoration, depth and composition. `mods/examples/atmosphere` owns its settings, palette and
weather tuning and uses only the public C ABI. No example id is referenced by the host. The same shared HLSL
handles water's outgoing reflected ray and the bridge's incoming camera leg. See `docs/ATMOSPHERE_SDK.md`.

[Driver transmission](GEARBOX.md) shares one implementation in
[gearbox.cpp](../host/gearbox.cpp). The build adapters supply the player
input routine, native gear and clutch setters and vehicle field offsets.
Hf1 shares its existing first-control observer when available. Other
bindings install a normal host detour. The local driver and car are checked
on the game thread. Providers and held requests arbitrate mode and pedal
independently. The host scopes button suppression to the original driver
call, then passes the requested clutch limit through the engine setter.
The vehicle solver owns engagement and RPM checks. The host releases
claims on exit, destruction, mission close, reload and fault.

```
   agent (Claude Code, Codex, ...)                          the game process (32-bit)
   ───────────────────────────────                          ───────────────────────────────────────────
   MCP (stdio)                                              Game.exe, LS3DF.dll
      │                                                       │  Ultimate ASI Loader (dinput8.dll)
   mml-mcp.exe (Rust, 64-bit) ──── TCP 127.0.0.1:47100 ────►  MafiaModLoader.asi  (the host: never unloaded)
      │  game process: launch, close (exact pid)               ├─ game hooks → events
      │  log on disk, crash dumps (minidump)                   ├─ hook chains (MinHook once per function)
      │  deploy (build → game folder → mod.reload)             ├─ bridge (NDJSON, token)
      │  knowledge base (knowledge/, MafiaReverse)              │
      │                                                         ├─ crash filter (dumps of a few MB), `where`, `tap`
      │                                                         ├─ the start (logos, profile, menus)
      │                                                         ├─ input, screenshots; for mods: drawing in the
      │                                                         │  frame, the game's menus extended, keys and
      │                                                         │  hotkeys, settings, data folders
      │                                                         └─ mods: mml\mods\<id>\ (each hot-reloadable)
      │                                                              ├─ core   (the game's live state)
      │                                                              ├─ telemetry, hello_c, hello_rust, your mods (C, C++, Rust...)
      │                                                              └─ sidecar link: shared channels/textures
   mml-sidecar64.exe: optional 64-bit halves, built with the x64 preset; hosted beside the 32-bit game
```

The [optional x64 ASI](X64_STARTUP_PLAN.md) validates the game and
installation outside DllMain. It selects the same private renderer used
by managed startup. It does not initialize a second SDK host. A mixed
installation stores the portable instance in `MML64/mml`. The process
image, asset paths and working directory stay in the game folder.

## The host (`host/`)

Reusable mechanisms have a shared, append-only SDK contract. The host checks ownership,
arbitrates incompatible requests and restores defaults on unload or fault. Build adapters
implement the contract where supported and keep native addresses, layouts and calls private.
Mods select policies independently. Keep the existing fast path with no mods installed.
Measure any extra work against the previous build on the same scenes. This applies equally
to loading, frame pacing, rendering and future worker services.

`MafiaModLoader.asi` is the one part that is never unloaded. Ultimate ASI Loader loads it early, on the game's main
thread, under the loader lock: there it only sets up (paths, log, crash filter, MinHook writes, the bridge's thread).
Mods load at the **first frame** (the game's frame limiter, LS3DF `0x72100` in 1.2: called once a frame in every state
except the intro videos), on the game thread, where `LoadLibrary` is safe.

- **Events.** The game's hooks (`game_hooks.cpp`) become `MmlEvent`s: `FRAME` (every frame), `MISSION_TICK`,
  `MISSION_CLOSE`, `ACTOR_DESTROYED`, `HUMAN_CREATED`, `HUMAN_HIT`; and the loader's own `SERVICES_CHANGED`,
  `MOD_LOADED`. [Engine discovery](DISCOVERY.md) verifies installed modules, fills the
  active `game_build.h` tables and makes them available to retail C++ and Rust clients.
  An incomplete selection prevents native game hooks. `MISSION_OPEN`, `MISSION_LOADED`,
  `GAME_PAUSED`, `GAME_RESUMED` and `CONFIG_CHANGED` are told below.
- **Human lifetime** (`humans.cpp`). The constructor registry survives a scene close because CHANGE_MISSION
  can carry the same player object. Native destruction removes the entry. Scene close drops held/dirty/cached
  poses; it does not imply destruction of every human. Traffic pedestrian elements have a separate registry.
- **Saves and statistics** (`saves.cpp`, `stats.cpp`). Only explicit mod-owned save records create companions.
  Empty state creates no `.mml`; legacy `mml/stats` is readable but omitted from new writes. A valid mod
  `stats_get` opts that owner into in-memory collection until unload; the last owner leaving stops collection.
  The diagnostic `stats.state` never starts collection. Durable counters belong to the requesting mod.
- **Audio compatibility** (`fixes.cpp`, `ogg.cpp`). Devices without hardware 3D capacity and without an EAX
  provider use LS3D's existing software allocation policy. Hardware/EAX paths remain native. Ogg Close requests
  a cooperative worker stop and joins it before decoder/archive cleanup. This host does not implement EAX DSP.
- **Native scene sources** (`geom.cpp`, `render.cpp`, SDK snapshot/ray helpers). Owner-scoped draw observation,
  bounded draw-free collection and explicit source residency provide prepared native geometry/material inputs.
  Callback borrows must be copied before return; missing coverage is explicit. CPU-only owned jobs cannot call
  the game/host/D3D immediate APIs. Contracts: `SCENE_RADIANCE_SNAPSHOT.md`, `SCENE_RESIDENCY.md` and MODDING.
- **Native sniper optics** (`scope_lens.cpp`). The host owns the D3D8 targets, shaders, camera tracking and both
  versions of the stock HUD hooks. One mod supplies copied effect settings through the SDK. Persistence and
  presentation presets live in the mod. Unload and fault release the owner and restore the stock HUD path.
- **Hook chains** (`hooks.cpp`). MinHook allows one detour per function; mods may want the same function. Each hooked
  function gets one MinHook hook whose detour is a 7-byte x86 thunk `jmp [head]` (FF 24 25 abs32, SIB absolute);
  RTSS's scanner misreads the former FF 25 abs32 encoding as RIP-relative on focus return. The shared crash/profile
  call-target resolver follows both encodings. The chain is a list of detours, the last
  one hooked outermost. Adding or removing a link only rewrites pointers (innermost first), so the game's bytes are
  written once and a running detour always has a valid next step. Tested in every load and unload order
  (`tests/run_tests.py`).
- **Hf1 x64 shared entries** (`ports/hf1_hooks.h`, `host/hooks.cpp`).
  The adapter registers a typed function and its existing continuation
  before mods load. It stays outermost to preserve native caller checks.
  The first mod redirects the continuation through the normal chain.
  Unloading the last consumer restores the exact original continuation.
  Batch rollback and shutdown retire the registrations with the adapter.
  Internal assembly gates remain private. `hooks.list` marks the first
  link with `engine:true` even with no mod attached.
- **Mods** (`mods.cpp`, `lifecycle.cpp`). Each load of a mod runs from its own folder,
  `mml\live\<id>_<pid>_<n>\`: its DLL (as `mod_<id>_<pid>_<n>.dll`) and copies of the other DLLs of its folder (its
  libraries, found next to it by `LOAD_WITH_ALTERED_SEARCH_PATH`; the folder is also the DLL directory during
  `mml_mod_load`). The originals can be rebuilt while the game runs. Unloading removes everything it registered
  (hooks, handlers, commands, services, posted calls): no pointer into its code is left behind. Before its DLL is
  freed, every other thread is suspended in turn and looked at (its EIP, the return addresses along its chain of
  saved EBPs, where it began): one still in the load's code keeps the load mapped until it has left. Each unload
  measures the process against the load (address space, handles, threads). Every call into a mod is behind `__try`: a fault
  marks it for unloading at the next frame. This isolates recoverable callback faults, not arbitrary process
  corruption: the November15 owner capture shows heap-internal failure blocking Faulted's own allocations
  before that next frame. See knowledge/notes/hang-20261115.md. `state_put`/`state_get` keep blobs across a mod's own
  reloads.
- **Services**: a mod publishes a versioned table of functions under a name; others find it. This is how separate
  mods share features at run time (the ragdoll mod's physics for a VR mod) without linking to each other.
- **64-bit halves** (`host/sidecar.cpp`, `sidecar/`, `mml/side.h`). A manifest's `entry64` loads in the optional
  sidecar process; channels and shared textures connect it to the 32-bit owner. Build with the x64 preset.
  Host ownership/fault/unload handling stays separate from the mod's policy. `sidecar.state` reports the
  actual process/half state; the full contract is MODDING's "64-bit halves" section.
  The helper owns `mml/live64` independently of the host's `mml/live`.
  [Working copy recovery](MODDING.md#64-bit-halves-the-sidecar) runs on its
  first hello, before loading a half. Retail can terminate the entire job on
  process exit. Do not rely on an unload callback for disk cleanup.
- **The bridge** (`bridge.cpp`): see `PROTOCOL.md`. Memory and log methods answer on the bridge's thread (even while
  the game thread hangs); mod commands wait for the game thread's next frame.
- **Crashes** (`crash.cpp`): an unhandled exception is logged (module+offset, registers, a stack scan) and written as
  a minidump of a few MB (`mml\crash\`: every thread's stack, every region's state, the globals of the game, the
  loader and the mods, and the memory around the faulting thread's registers three pointers deep; the heaps whole
  with `MML_FULL_DUMP=1` in the game's environment). A paired JSON report preserves recent log lines, events,
  taps and the checked stack. SetUnhandledExceptionFilter is hooked so later handlers chain after ours;
  only the fallback reinstalls ours each frame. Five isolated crash regressions cover normal faults,
  hook chains, later filters and threads without TLS.

- **The start** (`start.cpp`): `<game>\mml\start.json` (`{"skip_logos", "profile", "go":
  "menu"|"freeride"|"load"|"new"|"extreme", "kind", "place", "save", "traffic", "pedestrians", "police",
  "background"}`, written by `game_launch` or `tools/start.py`, deleted when read) takes the game to a profile and a
  freeride of any kind, a save or a new game by its own menus (the later screens found by their definitions'
  names, so both builds' screens alike): the logo videos answered "played"
  (PlayVideo; 1.0's AVI logos "not found" by `cd_find_game_file`), then in each menu's frame the command a click
  would send (1.2: the menu's vtable `+0x24`; 1.0: the screen's next tick's answer, `menus10.cpp`); the freeride
  menu's density sliders are set first, by the setter the menu sets them with. `menu.state` / `menu.command` /
  `menu.value` drive any menu the same way. `background`: user32's activating calls answered for the game's own
  windows, LS3D's focus, cursor clip and cursor moves skipped while it is not in front.
- **Input** (`input.cpp`): hands for agents, inside the game. *Actions*: the game reads its controls from one
  object, a list of binding slots (two an action: primary, secondary) and two float arrays parallel to it ("held",
  "pressed this frame") that its update fills from the devices once a frame, before the mission's tick reads them.
  The loader hooks that update and writes the values asked for after it: an action is pressed whatever it is bound
  to, even to nothing. *Keys*, for what is not an action (menus): LS3D's keyboard read is hooked and the keys asked
  for are set in its DirectInput state. Holds last for frames or milliseconds, may start after a delay
  (`input.seq`: a whole sequence on one clock); `turn` works the mouse axis out of an angle and the game's
  sensitivity. *The menus' mouse*: LS3D's mouse read is hooked too; after it the loader writes into its DirectInput
  state the move that takes the menus' cursor exactly to the point asked for (the difference to the cursor, which the
  menus' input tick adds), the buttons held and wheel notches; so the game's own code focuses what is under the
  cursor and clicks it (`input.mouse`, `menu.click`, MCP `input`'s `click`). Text is typed as keys: LS3D makes the
  characters of the keys it read (`input.text`). The user's keyboard and mouse are never touched, the window needs
  no focus.
- **Screenshots** (`screenshot.cpp`): eyes for agents. The device's `Present` is hooked at the first request; when
  a shot is asked for, the back buffer is copied before the frame is shown (through Direct3D 9 when a wrapper such
  as dxwrapper runs the game on it: a multisampled buffer is resolved with `StretchRect`; else Direct3D 8's
  `CopyRects`) and written raw to `<game>\mml\shots\<n>.bgra`. The MCP server makes the JPEG.
- **Drawing** (`draw.cpp`): text, lines and rectangles for mods (`mml.h` `draw_*`) and agents (`draw.*`). The game
  draws its 2D things (the HUD, the open menu, the console) in the callback it gives its scene, which LS3D's render
  calls once the 3D frame is drawn. The loader hooks that callback and draws what was queued after the game's own,
  with the game's own means: `G_IndicatorsClass::OutText` (the HUD's and the menus' fonts) and the two `IGraph`
  calls the game's rectangles are made of (`SetTexture`, `DrawPrimitive` with screen-space vertices). No device call
  of the loader's own: it works under plain Direct3D 8 and under a wrapper alike, and what is drawn is in the back
  buffer `screenshot` copies. The three engine states the HUD sets for itself are set and put back. Coordinates
  are the menus' 800x600 units, scaled as the HUD's. Mods' items live one frame; each owner's items are drawn behind
  a fault guard (a fault: that mod's drawing off until it is reloaded, logged).
- **The game's script machine** (`script.cpp`, docs/SCRIPTS.md): programs of agents and mods in the missions'
  language, each a standalone `C_program` of the loader's (the game's new and constructor), compiled by the game's
  `Compile` (the first line it does not take fails the program, named), its registers given before it starts, then
  stepped by the game's `CallProcess` once a mission tick, after the mission's own. Stopped at `END`, by a fault in a
  command (the guard), by its time, its mod's unload or the mission's close; actors deleted are taken out of its
  `act[]` by the game's `InvalidateActorReg`. `ScriptExec` runs a program at once instead (stepped until it stands on
  its end, in the same frame): what the world's named actions use.
- **The world** (`world.cpp`, docs/SCRIPTS.md "The world without a program"): actors made new from any model by the
  game's own functions (the scripts' `ACTOR_DUPLICATE` recipe with a model file of the caller's), kept in a list of
  their own (only those are taken out again, with their frame unlinked when their destructor runs); moving, seating
  and arming as the scripts' commands run by `ScriptExec`; the game's car list and items read for names.
- **The game's own menus, extended** (`menus.cpp`; 1.0's screens, other classes: `menus10.cpp`, the same services
  through the tick every screen calls, `docs/VERSIONS.md`): items and pages for mods (`menu_*`) and agents (`menu.item`,
  `menu.page`), made of the game's controls by the game's code; nothing drawn by the loader. The game's menus are
  `GM_Menu` objects holding controls it makes from definitions (`tables\menu\<name>.mnu`: 32-byte records) with one
  factory a kind; a click or Enter gives the control's id to the menu's command handler (vtable slot 9).
  *An item*: `GM_Menu::Create` is hooked; when a menu a mod asked for is made, the item is added by the game's own
  `PridejComponentPod` (how its profile and save lists grow: a copy of a control under it, the window grown, what is
  below moved), with an id between its neighbours'; the menu object gets a copy of its class's vtable whose command
  slot is the loader's (the items' ids to their mods, every other one to the class's handler). A mod's reload takes
  its live item over. *A page*: a `GM_Menu` made as the game makes its submenus (its operator new, constructor, a
  copy of the base class's vtable with the loader's name, OnCreate and command slots), put over the open menu by the
  game's push; its definition is read through the game's file layer (`rw_data.dll`'s `dtaOpen`/`dtaRead`/`dtaClose`
  hooked; that one name answered with records built from the description), so the factories make, lay out and
  focus every control. Texts are given as the game's files give them, as text ids: the game's text database
  (`G_TextDatabase::GetText`, `GetTextOrNULL`) is hooked to answer a range of ids of the loader's, which also gives
  switches and selectors their options (they walk a range of text ids). Values, ranges, pictures and a scrolled
  list's range are set in OnCreate by each control's own functions (`mml.h` lists the kinds). A scrolled list clips
  what is drawn after it, so its block goes last in the definition. A fault while the game makes a page drops it
  and makes the menu under it the active one again.
- **Keys, actions, hotkeys for mods** (`input.cpp`): after LS3D's keyboard read (and the injected keys set in it)
  the loader takes the state and its edges against the read before: `key_down`, `key_pressed`; hotkeys whose
  combination went down are called at the next loader frame. Actions are read from the controls' two arrays. So
  what agents inject is seen by mods exactly as a real key or action. With no game (the offline tests) the keyboard
  is what `input.key` holds.
- **The mission** (`game_hooks.cpp`): `C_mission::Open` is hooked: `MISSION_OPEN` (the name) once the old world has
  closed, `MISSION_LOADED` at the new one's first tick. `GAME_PAUSED` / `GAME_RESUMED`: a frame went by without the
  mission's tick while a menu is open (the pause menu's loop does not tick the mission; the main menu's does).
- **A mod's files and settings** (`config.cpp`): `<game>\mml\data\<id>\` for what a mod writes; its settings are
  `config.json` in its own folder (the defaults, shipped) with `config.json` of its data folder merged over them
  (the changes: `config_set`, `config.set`, a hand). Both folders are watched (`ReadDirectoryChangesW`, overlapped,
  its completion looked at by the game thread each frame: no thread, no call while nothing changes); a change is
  read once its writes have stopped for 10 ms and the mod gets `CONFIG_CHANGED`.
- **A mod's own files in the game** (`files.cpp`): `rw_data.dll`'s `dtaOpen` (the one function Game.exe and LS3D
  open every file by) is hooked in `Init`, and every enabled mod's `files\` folder is read there too, before the
  game opens its first table. A name a loaded mod ships is opened by rw_data's own `dtaOpen` from the mod's file
  (its full path), so the reads, seeks and closes after it are the game's; rw_data's `CreateFileA` import adds
  write and delete sharing for those files (a deploy replaces a file the game holds open). The answers (the last
  mod in load order a name) sit behind a reader-writer lock: the game opens files on several threads. Each mod's
  folder is watched (`FindFirstChangeNotification`), `file_add`'s files are looked at once a second; a changed
  answer is logged and sent as `FILE_CHANGED` at the next frame. The presaved copies of a texture a mod replaces
  (`<name>_<mips>.565` and the like) are answered "no such file", so LS3D makes the texture from the mod's picture.
  A mod of files alone (`"type": "files"`) is a load with no DLL.
- **The frame's drawing** (`render.cpp`): LS3D's `I3D_driver::Render` is hooked (both builds): `RENDER_BEGIN` and
  `RENDER_END` around the outermost call (the scene drawn inside another's is not told), `RENDER_WORLD` at its stage
  1 (`draw.cpp`'s hook of the scene's callback calls it; the game's scenes ask for stages 1 and 2, and the game does
  nothing at 1), `PRESENT` from `screenshot.cpp`'s Present hook (hooked at the first Render). Around the drawing
  events, on Direct3D 9 (a wrapper), a `D3DSBT_ALL` state block is captured and applied, the render target and the
  depth buffer put back, only in frames a mod subscribed.
- **The graphics bridge** (`gfx.cpp`, after mafia-ragdoll's): one Direct3D 11 device on the game's adapter (by its
  LUID; `d3d11.dll` loaded at the first frame with a pass), textures shared with the game's Direct3D 9Ex; around the
  world's Render a readable (INTZ) depth buffer; at stage 1 after the mods' drawing: the colour and the linear depth
  copied, the passes run in order (each in its mod's fault guard, GPU timestamps around each), the effects target
  blended over the frame, every Direct3D 9 state put back; event queries make the devices wait for each other. The
  world's fog and sun come from the game's own draw calls up to stage 1 (Direct3D 9's SetRenderState, SetLight,
  LightEnable and draw calls hooked), the mods' and the bridge's own not counted. `Direct3DCreate8`'s import is
  patched so that the device is made (and Reset) without multisampling while a mod with `"gfx": true` is enabled.
  The 2D pass for mods: `draw.cpp`'s hook of the scene's callback at stage 2 points the render target at a shared
  one (separate alpha blending ONE, INVSRCALPHA: the alpha is coverage), and back after, the target blended over
  the frame unless a mod hides it.
- **Tap** (`tap.cpp`, from mafia-ragdoll): a link of the hook chain (owner: the host) whose thunk books every call
  of a function (callers, registers, arguments, memory, the result) into fixed tables; `tap` on the bridge, startup
  taps from `<game>\mml\config.json`.

## The MCP server (`mcp/`)

A separate 64-bit process, so it outlives the game: it launches and closes the game, reads the loader's log file
when the game is gone, opens crash dumps (`minidump`, Mozilla's), and deploys builds. It talks to the host through
the bridge only. Tools: `game_status`, `game_launch`, `game_close`, `call` (any method), `commands_list`, `mem_read`,
`mem_write`, `log_tail`, `mods_list`, `mod_reload`, `where`, `tap`, `crash_triage`, `crash_list`, `crash_inspect`,
`deploy`, `kb_search`, `kb_function`, `inspect`, `restore`, `screenshot`, `input`. (Drawing, settings and the car need no tools of their own:
`call draw.text`, `call config.set`, `call car`.) `game_launch` takes `go`, `profile` and the freeride's densities
(the start) and returns once the player exists. `screenshot` asks the loader for the next frame, turns the raw file
into `<n>.jpg` (`shot.rs`: shrunk by a whole factor to `max_width`, the newest 200 kept) and returns it as MCP image
content; `count` and `every_ms` give a short sequence. `input` lays its steps out in time (one after another, or at
`at_ms`), sends them as one `input.seq`, waits for the last to end and returns the player's state (and a
screenshot).

The knowledge base (`kb.rs`, `knowledge/README.md`) is loaded once from `knowledge/<module>/*.csv`: functions sorted
by address (an address finds the function holding it), the call graph both ways, our names; the decompiled code is
read on demand from `reverse_dir` (`mml.config.json`) by the function's line range. `crash_triage`, `crash_inspect`
and `where` pass their text through it, so `Game.exe+0x...` and `LS3DF.dll+0x...` get the function's name.

A thread's calls are read from its stack one way for the sampler and for crashes (host/stack.cpp): walked by the
frame pointers through the system's and the loader's frames (the loader is built /Oy-) up to the first frame of the
game's, then every return address into the game's or our code above it, each with its call's target (a direct call's,
or one through a pointer at a fixed place), followed through jumps, the hook chains' `jmp [head]` and MinHook's
trampolines (a detour's call of the original is the hooked function). MCP keeps a return address only where its
call leads to the function of the frame below (mcp/src/stacks.rs; one that leads to no frame is held, and kept once a
frame above leads to it: a tail call's caller) and names the frames: the game's by the knowledge base, the loader's
and the mods' by their PDBs.

A crash (host/crash.cpp, mcp/src/crash.rs): the host's filter reads the faulting thread's calls so (`calls` in the
report: each with its target, "frame" for the walked ones), logs its rough check of them (a direct call's target
within 32 KiB below a frame kept), writes the minidump (without the ranges around the registers when it fails) and, on a thread
of its own with a time limit (the crashing thread may hold a lock), `Game_<pid>_<time>.json` beside it: what dies
with the process (the stack with the mods named, its calls, the log's last lines, the taps' last calls, the last
events, the mods, the mission). By default `crash_triage` returns the failure site and access kind, the recorded
call stack, mission, mods and up to 12 event timestamps and types. It matches PDB GUIDs to the dump's images
before using their symbols. The known Game.exe and LS3DF.dll image stamps identify the build from the dump
even when the game log is absent. With a dump alone triage reports the fault site and identifies the missing report.
`crash_triage {"details": true}` includes registers, the accessed address, log excerpts, tap captures and full
event data. `crash_inspect` reads the dump's raw diagnostic fields and stack scan. A mod's fault caught by the
host's gates gets the rough stack in its log line and its `MOD_FAULTED` event. The detailed triage view also
includes those stacks for faults in a running game.

## Files in the game folder

```
<game>\MafiaModLoader.asi           the host
<game>\dinput8.dll                  Ultimate ASI Loader (pinned, tools/deps.py)
<game>\mml\config.json              optional: {"bridge_port": 47100, "taps": [...]}
<game>\mml\start.json               a start asked for (one launch; deleted when read)
<game>\mml\bridge.json              written once the bridge listens: port (47100 or the next free), token (new every run), pid
<game>\mml\mods\<id>\mod.json, ...  the mods (config.json: the defaults of a mod's settings)
<game>\mml\data\<id>\               a mod's own files; config.json: its settings that were changed
<game>\mml\live\<id>_<pid>_<n>\     each load of a mod: its DLL and its libraries (deleted as it unloads)
<game>\mml\logs\mml.log             this run's log (mml.prev.log: the previous run's)
<game>\mml\crash\*.dmp              crash dumps
<game>\mml\shots\<n>.jpg            screenshots (the loader's raw <n>.bgra, made a JPEG by the MCP server)
```
