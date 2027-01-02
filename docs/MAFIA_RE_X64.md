# Mafia-RE and Toiko's Windows x64 build

For a fresh checkout, follow the [Hf1 source guide](HF1_QUICKSTART.md).
It covers exact file identification, build dependencies, staging, playing
and writing a native mod. This page records the underlying evidence.

Both native ports are experimental. The retail hosts for 1.2 and 1.0
remain supported. The original installer was never run. See
[engine discovery](DISCOVERY.md) for additional x64 installations.

For the current Hf1 runtime, see [native SDK and Win32 mod coverage](COMPAT32.md#coverage).
Hf1 supplies all 333 functions and 43 events. The Win32 compatibility worker
supplies 309 functions. Counts below describe the builds at the time of each
experiment. The reconstructed source comparison has its own scope.

## Source coverage for the current SDK

[Marvisak/mafia-re at 14886eba](https://github.com/Marvisak/mafia-re/tree/14886ebaaf749c2330ed6742c48dbcf425942357)
targets x86 1.2. Its progress files give 4,566 of 4,573 game functions and 1,361 of 1,361
engine functions. The comparison targets reconstructed retail game code. The engine build
also uses information about the original linker choices. The 1.0 target covers Setup only.
The x86 code includes inline assembly, fixed layouts and callbacks carrying pointers in
32-bit integers. This snapshot does not identify the changes used to build Toiko's port.
No explicit license file was found in the snapshot. Keep source and reference indexes local
under the existing [external reference policy](../knowledge/notes/external.md).

The local, ignored `build/toiko-review-20261220/sdk-crosswalk.csv` links each MML field to
a pinned source line. All 220 destinations were checked against the address at that line.
Reproduce the join with the following inputs.

1. Use `tools/check_builds.py`'s struct and table readers on `sdk/include/mml/game/game_build.h`.
   Take nonzero 1.2 values at starts in each module's `knowledge/<module>/bounds.csv`.
   Game addresses are absolute. Add 0x10000000 to engine RVAs. This excludes data fields,
   interior hooks and addresses outside those bounds.
2. Match addresses in upstream `docs/progress/Game.txt` and `LS3DF.txt` with numeric scores,
   excluding vtables. Find the corresponding GAME or LS3DF source markers. The remaining
   two entries are library markers in `game/library_msvc.h` (gameNew and frameBounds).
3. Compare each nonzero 1.0 field against the module's `twins_10.csv` where available.

| Module | Starts selected | Scored | Library | SDK 1.0 and twin agree | SDK 1.0 only | Twin only | Neither |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Game.exe | 165 | 163 | 2 | 143 | 12 | 0 | 10 |
| LS3DF.dll | 55 | 55 | 0 | 46 | 4 | 4 | 1 |

All 189 comparable addresses agree. Twin-only leads are emitorSetParam, ibAlloc, drvClose
and lockAppend. Address equality gives a lookup key. Verify signatures, object layout and
call sites in the target binary before using any new entry. The ignored local checkout in
`re/ext/mafia-re` now matches this revision. `tools/kb_mafia_re.py` indexes both modules,
source markers, scores and the retail twins. `tools/audit_mafia_re.py` checks symbols,
retail returns and layouts. Run both with `--check` to validate the local indexes.
MCP `kb_search` and `kb_function` expose the matching local source references.

## What the source explains

- [Block updates](https://github.com/Marvisak/mafia-re/blob/14886ebaaf749c2330ed6742c48dbcf425942357/game/mission/m_cache.cpp#L289-L400).
  The normal load/unload pair is 200/230 m. Far blocks use 550/580 m. A camera move
  over 100 m bypasses the 100 ms interval. Deactivation switches visuals off and hides
  instances. The pool separately releases unused copies. A block going inactive cannot
  establish that all of its textures are unused or freed on the GPU. MML's
  `host/render.cpp` custom distance uses projection-aware coverage and a 30 m margin,
  also accounting for camera overrides and explicit residency. Preserve a single owner
  of these decisions on any new target.
- The cache tick has the signature `void(unsigned)` in source. Its five direct callers
  in each lab ignore a return value. The SDK and hook now reflect this, with the
  same retail targets and argument. The driver close comment now names IGraph,
  consistent with the [definition](https://github.com/Marvisak/mafia-re/blob/14886ebaaf749c2330ed6742c48dbcf425942357/ls3df/IGraph/IGraph.cpp#L2171).
- [Traffic pedestrian collision](https://github.com/Marvisak/mafia-re/blob/14886ebaaf749c2330ed6742c48dbcf425942357/game/ai/C_person_traffic.cpp#L169-L217)
  selects the hit path for a visible pedestrian or one closer than 20 m to the camera.
  Otherwise it deactivates that traffic element. Test this boundary when auditing camera
  overrides and ragdoll event coverage. The 1.0 pedCarHit entry has no twin in this table.
- [Vehicle tick](https://github.com/Marvisak/mafia-re/blob/14886ebaaf749c2330ed6742c48dbcf425942357/game/vehicles/C_Vehicle_kernel.cpp#L10)
  makes clutch, gearbox and wheel updates traceable. Its upstream score is 89.90%.
  Use both games' actual telemetry as the reference for the Rust simulation.

## Windows x64 package evidence

[Toiko's ModDB listing](https://www.moddb.com/mods/mafia-the-city-of-lost-heaven-remastered/downloads/mafia-the-city-of-lost-heaven-64-bit-community-patch)
is mutable. The Windows package identifies itself as
`Mafia-RE x64 | Ultra 600 m Music / Steam Hotfix 1`.
The reviewed download was `Mafia-RE-Ultra-Hf1.exe`, 5,578,752 bytes,
MD5 4d87cc79f70425b060aa5237b08d922d matching the download page, SHA-256
`dcb54954a62a17532417744692316ae6f3462103515f109910f7ba0002b778eb`.
The embedded ZIP passed CRC checks. Applied four deltas in memory to matching original
1.2 files. Checked each input and output SHA-256 against the delta metadata.

| PE32+ AMD64 output | Bytes | Export count | SHA-256 prefix |
| --- | ---: | ---: | --- |
| Game.exe | 2652160 | 0 | 2332f9324961a084 |
| LS3DF.dll | 841728 | 52 | 7071855e854eef57 |
| IJoy.dll | 45056 | 1 | abd0cc04c8c78725 |
| rw_data.dll | 37888 | 12 | 479d791c345671d8 |

The active 1.2 lab Game.exe differs from the expected input (303eb95ee2de3433).
Clearing the LAA bit alone in memory still gives a different hash. The original lab
backup matched. Do not overwrite a working executable for this test.
The launcher points to a separate Mafia-RE-x64 folder and uses the parent as asset root.
The bundled x64 D3D8 imports D3D9. The package includes DXVK and a city override of
600 m, LOD factor 3 and 550/580 m block radii. Matching the x86 far-block numbers
does not establish the exact x64 implementation or any GPU eviction policy.

All five game and four engine detection signatures were present in the x86 inputs.
Zero were present anywhere in the corresponding x64 outputs. The package supplies
no MML host or documented mod callback interface. The x64 address space helps with
CPU virtual address pressure. GPU budgets, texture lifetime, frame generation and
MML's graphics interop still need independent validation.

### Mafia 2027 archive comparison

The December 22 read-only review covers `Mafia 2027 64-bit.zip` with
SHA-256 `6935e2c1ae2c43633a53fffb23272c2ddf4db0cd3d5f49d8f472dd21bf23e188`.
All three AMD64 launchers contain the Mafia-RE x64 Ultra 600 m Music /
Steam Hotfix 1 label. The four output digests in each embedded delta set
match the corresponding game and DLLs supplied alongside it. The ZIP
contains no MML runtime. The following comparisons use the 11 images in
[the Hf1 profile](../ports/toiko-hf1.json) and five mission entry checks
at the original Hf1 locations.

| Launcher | Game | Renderer / file layer | Matching executable sections by image | Mission entries |
| --- | --- | --- | ---: | ---: |
| `Mafia64.exe` | `Mafia64Game.exe` | `lsm64.dll` / `rw_64re.dll` | 11/11 | 5/5 |
| `Mafia64-Mods.exe` | `Mafia64ModsGame.exe` | `lsv73.dll` / `rw_mod3.dll` | 7/11 | 0/5 |
| `mafia64-deluxe7.exe` | `Mafia64Deluxe7Game.exe` | `lsv74.dll` / `rw_mod4.dll` | 7/11 | 0/5 |

Only three files match the complete Hf1 hashes in each set. In the
standard variant all executable sections match in address, virtual
size and bytes. After accounting for module names, the 1252 imports
match in symbol and slot, and all exports match in symbol, ordinal
and address. The game differs in 46 bytes including timestamps, DLL
names and nine save paths. All three variants use `save64re` in place
of `savegame`. The two modified file layers reference `MAFIA_RE_MODS`
and `LOOSE`. The included log records 295 loose file entries.

The original checks required a full Hf1 image match. The standard
variant failed the old archive reader check and both modified games
failed the original mission Open check. The December 22 review used
only local files.

On December 23 [the runtime resolver](DISCOVERY.md) identified 842
locations on all three games. Standard kept the same reference addresses.
Mods and Deluxe7 moved 648 each. Deluxe7 also changed the stack slot used
for a traffic filename. The two changed renderers already provide native
Vorbis playback. The adapter verifies the worker's close and join paths
and leaves that decoder active.

A separate registered lab used only the verified EXEs and their engine
libraries from the ZIP with a private copy of game resources and saves.
All three reached the main menu, loaded save 490 and passed the native and
Win32 mod, save-dialog, free-ride collision and audio checks. The supplied
third-party launchers and their mod collections were outside these runs.

### Automatic recognition experiment

On December 22 an offline comparison used the PE import relationships
to identify the scene, archive and controller libraries. It matched
`I3DGetDriver`, `ISndGetDriver` and `GetIGraph` as one group, the DTA
open, read, close and seek exports as another, and `CreateJoyBase`
as the third. Allow for Win32 symbol decoration during discovery.
Check the actual imported symbols against the exports, require the
same machine type and check that the game and scene library agree on
the archive provider. This located all three libraries on retail 1.0,
retail 1.2, both Mafia-RE labs and the three games above. It excluded
the three launchers and rejected mixed scene/archive and mixed-width
inputs in memory. Identifying a module's role alone does not establish
its internal layouts.

For the x64 comparison, select distinct address and byte pairs of
at least eight bytes from the Hf1 profile that match the reference
images. Of 715 pairs, 661 lie entirely within 355 x64 unwind ranges
across the game, scene, archive and input modules. For each range,
compare all same-size ranges in the corresponding module. Require
complete instruction decoding. Ignore the displacements of external
relative branches and RIP-relative data references during candidate
selection. Keep only a unique match in both images.

| Package | Unique candidates out of 355 | At a different address | Mission entry candidates |
| --- | ---: | ---: | ---: |
| Hf1 self-comparison | 334 | 0 | 5/5 |
| Standard | 334 | 0 | 5/5 |
| Mods | 321 | 215 | 5/5 |
| Deluxe7 | 320 | 214 | 5/5 |

The control excluded 19 incompletely decoded ranges and two duplicates.
The two modified games fail all five original location checks, yet
the method identifies candidates for all five. The short UnInit
prefix alone matched 147 range starts in each game. A candidate still
needs validation of reference targets, calling conventions, object
layouts, lifetimes and behavior. These counts do not measure SDK
coverage. This was an offline study. The runtime work followed on December 23.

## Native adapters and verification

- Configure `ports` separately for Win32 and x64. Both compile MmlEngine.dll against the same
  SDK, mod lifecycle, settings, events, mod files, drawing queue, input names and MCP bridge.
  Use `engine.state` and `sdk.capabilities` in the running process. Check mandatory functions
  and events in the manifest and optional functions at the call site. On x64 a PE32 DLL
  in `entry` can run under [Win32 compatibility](COMPAT32.md). Build the Win32 target
  `EngineCompat32` alongside the x64 host. The `entry64` field denotes a separate sidecar.
- `tools/build_mafia_re.py --pristine` produces x86 reference images and symbols. The ordinary
  build adds the engine callbacks in a temporary source overlay. The original checkout stays
  clean. Its VC6 game uses /Gr, so the C ABI requires explicit __cdecl function definitions.
  The compiler and resource compiler are selected separately.
- The x64 launch uses Hf1's own `MAFIA_RE_D3D8_X64` override with an absolute path.
  Build the private pair with `tools/build_engine_dxvk.py`. The two DLLs must come from the
  same toolchain. The private import names and ordinal 37 prevent accidental selection of a
  preloaded system d3d9. No wrapper replaces the port's own files.
- `ports/toiko-hf1.json` pins the package, DLLs and executable. `tools/engine_lab.py`
  can review the archive in memory with `--review-hf1`. Its `--build` targets are
  `mafia-re-x86` and `mafia-re-x64`. Bundles contain MML components and redistributable
  dependencies only. `--stage` requires a matching, isolated registered lab. It checks
  ownership and changed files and keeps the previous deployment for rollback.
- Hf1 checks image identity and function entries at runtime. The mission observer accounts for
  Close inside Open, failed loads and menus that tick the game. World access checks the active
  registry before using an actor. The HUD uses the game's own indicators, scale and fonts.
  Both readers of dtaOpen and the loose-file path are bound together. A partial failure rolls
  back the file layer. The adapters sample the game's keyboard and both C_controls lists.
  Input filters run just after the native keyboard and controls updates. Both
  widths share the retail key, action, camera action and timing rules. The
  player reads a filtered sample, while mods retain their own unfiltered
  snapshot. The aim scale is five times the current horizontal sensitivity.
  Engine commands include input.actions, input.state, input.capture, input.key,
  input.act, input.text, input.seq and input.release. Menu mouse input still
  requires its own adapter.
- The sidecar uses the same protocol and lifetime rules on both hosts. A
  native mod may also have an x64 worker. Include the separate worker
  executable for either architecture when using entry64.
- Render callbacks use the outer scene and its first post-world callback.
  Hf1 uses the mission's scene pointer at +0x10. The Win32 build asks
  GetScene() directly. The shared camera serves camera_project and
  camera_ray. render_device(9) requires a device backed by Direct3D 9.
  The source build can also use native Direct3D 8 state blocks. A failed
  device reset suspends drawing until recovery. The graphics bridge for
  Direct3D 11 passes remains separate.
- The actor adapter reads the parent's world matrix, native state, clip
  clock, previous speed decay and the separate fall term. The marker uses
  the player's vehicle when seated. Scene queries combine the mission and
  temporary lists, active traffic and the player's vehicle. Only world_near
  adds the radar's last car. Both queries deduplicate and check membership
  against the current registry, including after a mission change. The
  human list follows lifetime as it does on the retail host.
- The item table keeps its 188-byte on-disk records. The VC6 integration
  uses the native getters, Insert, Remove and ChangeWeaponModel. The Hf1
  profile verifies the same operations at the add and remove script commands,
  the 24-byte slot stride, the extra-item count and the slot displacements.
  The SDK and bridge share name resolution and state events with retail.
  Bridge methods include world.items, world.give, human.items, human.ammo
  and human.take. No script interpreter is required to edit the inventory.
- Frame traversal and transformation use the source's native types and
  verified Hf1 frame slots. The retail and engine hosts share bone names
  and pelvis lookup. The engine batches pose writes and refreshes the
  owning model before the world is drawn. Held poses resolve their joints
  again on each frame and end when the model changes. Only actors have
  skeleton access here so far. Traffic pedestrians require separate bindings.
- The engine hosts share the retail provider, bridge and legacy camera arbitration
  and projection math. Each adapter supplies camera setters, the active scene,
  sector lookup and geometry invalidation. The Hf1 camera capability requires
  both world render callbacks and the sector site. camera.set supports following
  an actor. A hold ends at mission close. Frame-end subscribers see the restored
  camera. On Hf1, request additional streaming with `scene_residency_camera`
  or `scene_residency`. Inspect the result with `scene_residency_state`.
  Each mod owns its requests and the host removes them on unload.

Run `tests/test_engine_port.py`, `tests/test_engine_dxvk.py` and `tests/test_engine_lab.py`
after building the hosts and example mods. Fixtures include real mod DLLs on synthetic game
objects and a simulated D3D9 device. The x86 reader check uses the self-built rw_data.
The registered labs run side by side. The original media check looks for
game data under the drive's MafiaGame directory. The labs used the owner's
authorized copy of the game archives. The source host uses a separate data
folder beside Game.exe and Hf1 uses the parent of its binary folder. The
bundles contain no game data. Each host loaded native C and Rust modules,
reloaded both and initialized the six other examples. The shared screenshot
path reads the back buffer before Present. Win32 displayed the profile
picker and main menu with the Rust HUD. Hf1 rendered black until the client
size and the implicit backbuffer agreed with the 1024×768 LS3D viewport.
The former 1014×758 client caused a viewport failure before stage 1. Match
the graph window and desired size at device creation. Both labs then rendered
freeitaly with a player, inventory and scripted internal input.

### Hf1 pedestrian path crash

In freeitaly, firing the Thompson after leaving the taxi triggered a read
at Game.exe+1075FE in isInNextConn. The web had 13,868 nodes. The six-point
path held indices 3093, 3091, 3070, 3040, 2968 and 2972 at +0x38, overwriting
the turn type. Both first indices read from +0x34 were 0x3F325600. The next
node address is the web base plus 34 times the index. The vector length and
current waypoint were valid.

Compare GetOptimalPath with the local source and the retail calls at
4FA771, 4FADD2 and 4FAE65 (1.2) and 404A7E, 4050F0 and 40517A (1.0).
All six callers write the ID at +0x34 after adjusting for stack pushes.
Hf1 places the temporary 60-byte node at RSP+0x68 with RBP = RSP+0x100.
Its three assignments at RVAs FFF71, 10063E and 10071A use RBP-0x60.
The turn generated by GetPathNode belongs there. The index belongs at
RBP-0x64, as both sentinel writes and the consumers confirm. The adapter
corrects these three displacements in memory for the reviewed executable.
It rechecks the image hashes and surrounding instructions first and restores
the group on shutdown. Turn types and the original -1 sentinel are preserved.
Repeated live pursuits reached death, arrest and Retry without recurrence.

### Garage single-waypoint crash

On December 21, Hf1 profile 4 loaded slot 290, mise12-garage.
GAME_LOADED at 86.224 s and MISSION_LOADED at 86.305 s preceded a
main-thread read fault at Game.exe+103FB4. The dump for PID 3180
contains one 60-byte waypoint with width 0.5, web_node -1 and type 0.
The web base in the dump plus 34 times the unsigned index 4294967295
plus 16 exactly reproduces the reported fault address.

The local source counterpart is ai_path::UpdateSpec calling GetSpecNodeC
for one waypoint, then consulting the first web node while choosing an
obstacle bypass (game/ai/jp_ai_checkpoints.cpp, lines 2084 and 1941).
The Hf1 caller at 105897 calls 103530. The read uses the index at +0x34.
The retail GetLR label in the rough stack is misleading for this image.
The earlier three store corrections preserve -1 as a valid marker for
a point without a web node. For a direct point the two avoidance tests
now take the waypoint's own centre and width in metres. Both native
collision and side decisions still run. A missing web or an index past
its end uses the same path. The synthetic Hf1 owner exercises the two
actual detours with direct, zero, last and out-of-bounds indices.

### Harbour combat during restore

Profile 4 slot 385 (mise15-pristav) faulted at Game.exe+112AF4 both
with native and indexed loading. SaveGameLoad assigns GUIDs by frame
name, then the state pass writes the number again. Two valid 641-byte
player records named Tommy (63 and 253) mapped to the same player.
While its number was 63, LoadActionMan used a null result for 253 to
find the Back2 frame. The first state pass alone was not a sufficient
test. A null guard stopped the crash but left two unresolved aims.

The adapter records the engine's own decoded GUID bindings only inside
SaveGameLoad. A native hit always wins. On a miss, the requested ID
must be unambiguous and a second validated player record must identify
the same object with its current number. The live global list must have
one player with that exact frame name and pointer. A duplicate number
on a non-player cannot itself qualify a match. Both aim jobs also use
their native failure branch for a genuinely absent actor or frame.
No save bytes, actor numbers or AI commands are rewritten by the adapter.

Use `python -B tests/game/hf1_restore.py --save 290 --save 385 --seconds 8`.
In separate native-reader and fast processes both scenes advanced at
least 476 ticks. Both Harbour runs used 30 restored references and had
zero unresolved aims. MML_HF1_STATE also reports the first actual use
of a direct waypoint during a tick.

The original path starts at Paulie's actual spawn in the Garage.
Run `python -B tests/game/hf1_restore.py --save 290 --obstacle`.
Place an extra person midway along the segment from the dump, order
the mission's Paulie to the original target and require both the first
use of the direct-point branch and ORDER_ENDED with arrival. Check
his final position, remove the extra person and keep the game running.
On the unobstructed route he arrived without using this branch.

### Saved chase routes

The version 10 game record in profile 4 save 200 contains a version 6
chase with 28 car nodes. Hf1 expected 136 bytes per node and received
112. It advanced 672 bytes past the decoded data and interpreted
unrelated memory as a list of 8,609,674 dropped items. Both reader
modes failed in C_using_object::SaveGameLoad at Game.exe+16695a.

At the verified call from the save manager, use the decoded block's
own size and the validated player width. If no player has established
a width, check the candidate layouts against the whole record. Bound
the chase arrays, movie names, fades, stacks and weapon list before
passing any of them to the native reader. Copy the path arrays in file
order, retaining the road index and fixed flag. Leave pointers clear
for the native lane rebuild. Expand a dropped item from 48 to 56 bytes
using the inventory conversion rules. Stack inventories still pass
through their dedicated reader. Check the returned cursor against the
scratch allocation. The source bytes and save files remain unchanged.

Run `python -B tests/game/hf1_scenes.py --save 200 --seconds 8` and
repeat with `--mode off`. Both runs on 6294320b3d9f read 3,395 bytes
including all 28 nodes. The game ran for 482 and 483 further ticks.
The menu test also covers scenes that start without a controllable
character. Match the menu row to a unique profile title and require
the requested save event before accepting the scene.

### Save and crash records

The optional engine_saves.h callbacks bind the game's own save manager.
Win32 uses a private overlay with slot accessors and no layout change.
Hf1 uses the x64 manager (profile +38, selected slot +8C) and its own
savegame folder beside Game.exe. Its F6/F9 save needs a separate sidecar.
Observe GAME_LOADED before reading a restored player. Retry of the current
mission can reload its state without opening a new mission. Restore points
share the retail save transaction, including recovery of the previous slot
files and the profile header. Saving and loading through the bridge restored
money and a mod value at both widths. Save interchange between different
games is a separate question.

The native crash reporter and MCP preserve pointer width. Both fixtures
produce a real exception, reopen the crash report and verify registers and
the exception address. Raw retail layout lookups remain build-specific.

### Typed menu access and launch

`game_launch` accepts a profile number or name, `go: menu`, `go: load`
with a slot or save title, and the shared mission startup options. The
engine request travels in the child process environment. The two adapters
implement engine_menus.h with native control sizes and menu data.
Inspect `menu.state` before using `menu.command` or `menu.value`. A failed
profile selection leaves the game's picker open. The background Hf1
launcher checks the local helper image before using its window guard.
Its scope is the initial game window on the new process's GUI thread.

The optional cursor callback reports the native menu position. The
adapter supplies the DirectInput mouse sample to the shared input queue.
`menu.click` checks the current menu, visible and enabled flags and
activation bit before targeting a control. A click on 990104 opened
Load Game at both widths. These commands do not send desktop input.

### Windowed Hf1 mouse ownership

The x64 adapter uses the window of the primary D3D9 swap chain on the
game thread. Only a focused, visible LS3D client in windowed mode owns
the pointer. Keep the desktop cursor inside that client, excluding the
caption and borders, and hide its shape while the game draws its own
pointer. DirectInput sensitivity and menu coordinates stay native.
Alt+Tab releases the pointer. Alt+Space opens the system menu for
moving the window. Focus loss, move/size and menu loops release the clip
in the window procedure even when rendering stops. The adapter detaches
before device reset and checks the new swap chain after success.
Exclusive presentation keeps its own input handling.

Run `python -B tests/game/hf1_cursor.py` with the Hf1 lab closed for
the interactive check. It uses profile 4 and slot 375 and exercises
background launch, foreground activation, nested modal loops, minimize,
restore and shutdown. If Windows leaves a launch behind another window,
select the game within 30 seconds. No mouse or keyboard events are sent.

### Reading legacy saves

The Hf1 adapter scopes detection to one SaveGameLoad call. Its GUID pass
sees bounded actor records before loading their contents. The actor,
human and player versions, two counted references and fixed player
tail identify an inventory of 196 or 292 bytes. If the record is
unrecognized, leave the game's reader unchanged. For the 196-byte
layout, preserve the four flag bytes and 12 item payloads in native
storage, dropping serialized process addresses. The native reader still
applies the inventory. Advance the source by the disk length. This
keeps the following script aligned even on NPCs loaded before Tommy.
The host logs the detected stride and conversion count once per load.
Tested with the 1.2 Railway Crossing and Hotel Corleone saves and
an Hf1-native Free Ride restore. Hf1 still writes its native format.
This does not convert Hf1 saves for use in retail.

### AI segment records on Hf1

The mission reader uses a shared import thunk for dtaRead. The adapter
identifies two calls by the return RVAs 145131 and 1450F3 after checking
the caller instructions, thunk, import target and file identities.
Only 64-byte special reads there are translated. The 56-byte actor entry
keeps its position and name, receives a null aligned actor pointer at +30
and moves its radius and last field to +38. A 56-byte cover corner keeps
its shape and starts with its timer and owner clear. Other records, the
Win32 reader and the game files are unchanged. The two variants were
checked against the same 13,536-byte Old Prison file with 80 segments,
58 actor links and 112 corners. A wrong stride there allocates gigabytes
for an invalid index count even though the file itself is small.

Remaining work is tracked in [ROADMAP](ROADMAP.md).

### Repeat the paired comparison

With both staged labs closed and the same retail profile 4 saves, run
`python -B tests/game/engine_ports.py --profile 4`. Use `--case menu`,
`--case load`, `--case scene` or `--case restore` for one block. Repeat `--save` to
choose other stationary checkpoints. The runner compares player state,
records mission elapsed times and verifies the temporary slot and the
mod's saved value. It closes only the game processes it started.

Timers use the mission clock and preserve fractional ticks. Zones
follow native actor and bone matrices and update from the mission and
traffic rosters. Both are removed on mod unload, mission close and
reloading a save. Use `events.since` with TIMER or ZONE_ENTERED and
ZONE_LEFT. A zone ID belongs to one mod or the bridge.

Both ports resolve model names in the engine and parse .4ds files through
the same active file layer and parser as retail. Metadata for Tommy (24
nodes, five materials) and the taxi (67 nodes, 28 materials) matched in
Free Ride. This checks model metadata. Posed in-memory vertices are a
separate service, needed for skinned objects in other renderers.

`lights.list` and `light.set` use the active scene's primary and
backdrop trees. Both ports use the same sun and ambient selection as
retail and LS3D's setters. Keep the sky flare direction separate from
the direction of illumination. For traffic, enumerate lights at most
once per frame when a caller requests their list or a write. Sun-only
clients reuse directional and ambient candidates, avoiding the moving
headlight list. Request `rescan` to rediscover sky flares after edits.

### Object lifetime and posed geometry

`frame_watch` is available only when LS3D destruction callbacks are live.
The Win32 overlay observes final Release and destruction in the source.
Hf1 observes frame, level and mesh releases, the base destructor and its
inlined deleting form. Watches are removed before callbacks run. The
bridge can count observations with `frames.watched {"limit":0}` or restrict
them to its own watches with `bridge:true`. A borrowed pointer is never
kept alive by registering a watch.

Both ports expose `actor_meshes`, `actor_meshes_ex`, `frame_meshes`,
`scene_focus`, `scene_pieces` and `scene_ready`. The loader reads LS3D's
finest rigid OBJ_ and LMAP buffers in their current transforms, like retail.
A mod must check readiness before relying on an incremental scene scan.
The x64 layout is checked by tools/engine_lab.py against LS3DF instructions
for bounds, transforms, LODs, group links, materials and both buffers.
The embedded version compiles offsets from the LS3D classes. A mesh release
invalidates its cache key immediately and retains borrowed arrays to the
next frame. Animated SNGM skinning remains a different service. The scene
query does not replace LS3D rendering or provide RTX Remix output.

### Collision queries

The optional collision adapter binds the game's line and sphere tests and
its next-contact exclusion state. Static and moving grids keep their native
pointer alignment. The VC6 vector has an allocator field. Hf1 uses a pair
of full-width begin and end pointers. Mod calls save and restore the
existing owner list and callback even if the native test raises a fault.
`world.ray`, `world.sweep`, `world.ground`, `world.shapes`, `world.water`
and `world.materials` share the retail implementation. Flags and classes
remain 32-bit numbers. The actor and primitive addresses use native width.
Static sphere data starts with X, Y, Z and radius. An upright pole
stores X, Z and radius. The shared decoder stores both radii in
`MmlShape::half[0]` and keeps the pole's unused centre Y at zero.
An actor and a static surface may overlap. See the [slot 490 shot
tests](../knowledge/notes/hf1_scene_findings.md) for a moving can
that leaves a separate static surface behind.
The paired scene test checks the static grid independently of the changing
traffic, then checks current dynamic ownership and contact distances.
Probe can be reloaded in both lab builds.

## Models, sound and music

The optional MmlEngineResources table connects the native frame factory,
model and animation caches, mission animation list and sector updates.
Props use the same host ownership and animation logic as retail. The game
keeps animating a model while it is registered. Remove the model from that
list before releasing it. The paired test attaches a bat to Tommy, detaches
it without moving it, runs a walking animation and checks ownership through
two generations of props_demo. Physics providers remain a separate capability.

The same table creates LS3D sounds, opens IShow streams and controls the
native city fade. A sound attached to a retired frame stops on the next
audio tick. Hf1 imports six Vorbis functions from a DLL whose exports all
return immediately. The bundled libvorbisfile64 decoder writes through
0x347 while LS3D allocates only 0x2d0 bytes. A file swap would overrun
that buffer. The Hf1 adapter checks the identities, import jumps and target
slots and uses a separate aligned stream allocation. Unprepared plays
retain the original archive callbacks. Prepared plays use individual
memory cursors with the same byte-count and seek semantics. Both close
the original game handle exactly once. The original files stay untouched. Joining each worker
before releasing the stream is required for archive safety. Hf1 uses the
same cooperative refill loop as retail for both Close and destruction.
The Win32 source overlay wakes the decoder and waits for it on Close.

Use `sounds.list` to check availability, `sound.compat` for the worker
implementation and `tests/game/engine_ports.py --case scene` for muted
playback, attachment, disposal, city pause and repeated immediate close.

## Vehicle state

Read car_drive_state for gear, coupling, rpm, steering, fuel and engine
health. The function is appended to MmlHost. Engine Note uses it with
human_motion_state and actor_frame and no longer needs retail game headers.
vehicle_body uses the solver's turn convention. car_dynamics reports the
opposite angular sign for omega cross offset. car_add_velocity converts
back. The SDK accepts only a current car in the engine's actor roster.

Win32 takes MmlEngineCars offsets from C_car, C_Vehicle and S_wheel.
Hf1's second base starts at +0x98. tools/engine_lab.py checks each field
against a machine instruction. The array of wheels holds native pointers.
When a restored wheel has no valid direct material, the selected tyre
surface supplies it. Hf1 reads 48-byte type and 92-byte surface records,
Win32 uses the native containers. Run tests/game/engine_ports.py --case
drive to verify each contact independently against a ray, compare both
taxis, and test pitch, reloading and release under acceleration.

### Controlled physics steps

The Win32 overlay calls mml_engine_vehicle at C_Vehicle::Engine. Hf1
supplies the same callback at Game+0xe4ac0. Control is opt-in. The hook
may supply a finite replacement body or leave the original step to the
engine. Retain the previous transform and inverse, preserve the offset
of the visible model, and wake only the chosen car. A sleeping car
can return from Tick before Engine. Call vehicle_wake on activation if
the first step has to arrive without pedal input. The combined drive
test starts at rest, checks the lift against a static ray, and requires
four grounded wheels after reload and unload. Player locking uses the
same LockControls and Do_Breath calls as PLAYER_LOCKCONTROLS. Airplane
steps and support overrides are separate capabilities.

### Native HUD and text

Bind MmlEngineHud before loading HUD-dependent mods. Resolve text IDs
through mml_engine_text, use mml_engine_hide_hud around the native
indicators and keep the mod draw callback active. Radar markers own
stable collision bounds and a transform just for the minimap. They
never enter the world's collision grids. Hf1 uses the indicator instance
at Game+2f59d0, flags +40d8, target +42b8, SetCompass +2058b0 and the
two radar calls +20f030/+20f140. Console text has 64-byte slots.
The shared indicators.native check also runs in the paired scene case.
It covers moving a marker, hiding the HUD, restoring the previous
target and loading an alpha picture with the native texture API.

### Wheel solves and collisions

Use the optional solver fields in MmlEngineCars and the synchronous
callbacks in engine_telemetry.h. The engine step can run several tyre
solves. A step replaced through vehicle_hook has no native tyre forces.
Within a native solve, begin once, run Move unmodified and finish a
recorded call with its actual result. The host drops a failed solve or
a sample whose wheel identities changed. It publishes only the driven
car and honours a separate contact threshold per subscriber. A 1 m/s
crash stays on the ordinary event path for any car. Exercise both paths
with the drive case, which includes two landings and an SDK client reload.
Force feedback has its own capability checks.

### Mission programs

Bind engine_scripts.h before startup. Every native program uses the
engine allocator and decoder. Opcodes and PCs remain 32-bit. Operand,
actor, frame and register-array addresses follow the executable width.
Win32 compiles through C_program in the private overlay. Hf1 constructs
a 168-byte object using Game+69840 and initializes it via Game+71e80.
Its compiler usually skips bad instructions. Observe the first decoder
failure for the program being compiled and reject a partial result.
The mission compiler keeps its own error policy. The debug_text extension
checks both the default advance site and the actual opcode on Hf1.

Use script.run through the bridge or script_run from a mod on the game
thread. Programs stop on mission close, restore or mod unload. The
scripts case in tests/game/engine_ports.py checks malformed commands,
line numbers, full-width registers, asynchronous waits, debug messages,
callbacks, explicit stop and a reload while the program waits.

## Temporary people and cars

The optional MmlEngineActors section of MmlEngineWorld provides the
vehicle catalogue, creation and destruction callbacks. Use world.spawn,
world.seat, world.teleport and world.remove. The world service owns
the registry, model validation, pose handling and occupied seat checks.
Both adapters use native Init, AddTemporaryActor and deferred removal.

A vehicle holds its own model reference. See the release before the
two cleared pointers at Hf1 Game+23ce9, retail 1.2 0041F757 and 1.0
004667F7. A human returns its model to the scene before destruction.
Remove its scene reference only if that scene owns it. Scene slot 24
is DeleteFrame on all four builds, verified at LS3DF+4b370 on Hf1
(owner +128), 10049400 and 10046F40 on retail (owner +10c). The native
frame watch checks actual destruction independently of actor removal.

### Roads, footpaths and orders

MmlEngineNavigation supplies a road query and read-only footpath records.
Hf1 uses the mission's road graph at +48, the web at +40 and a packed
34-byte node with a native pointer at +18. Win32 uses 30 bytes. Hf1
Game+161c60 finds the nearest road. In the small city the nearest roads
at the three test points are 199, 189 and 987. In the full map they are
216, 204 and 1143. Compare the same mission before comparing node indices.

MmlEngineOrders supplies the actor's own interpreter, ForceScript and a
short-lived view of the matching C_driver. Hf1 Game+10fd20 takes an entity
with its program at +d08. The chase list at game +4118 uses 60-hex-byte
elements and a driver pointer at +8. Validate that pointer against the
current entry before touching speed or turning state. Orders share the
retail code. The loader retains a copy of the owner's id, forgets dead
actor registers and cancels a pending retry when its car disappears.
Run engine_ports.py --case actors --case orders for both native builds.

### Native action choices

The new use-point binding registers a host-owned S_using_object. Win32
checks the compiled layout. Hf1 uses C_game +3f50, AddObject at 164be0
and DelObject at 1651a0. Native FindNearObjects orders the records.
The selected item lives in the player's 24-byte S_GameItem vector on
Hf1. Read the vector pointer from the pickup menu before ExecuteMenu,
then use the caller's vector at return 1a3f3d. The menu itself is gone.
Report only a matching action record. Hold removed records until the next
mission tick since C_player inspects the chosen item after the callback.
Test with --case actions and the retail use_points.native_actions case.

### Traffic pedestrian slots and damage

Use the generator pool and C_traffic_generator::array. They can name the
same slot. The generator is an actor, each element inside it is separate.
On Hf1 the generator starts its pool at +a8, count +b4, stride 280 hex.
The global roster lives at Game+2739b8. Observe C_traffic_element::Hit
at Game+59460 around the native damage calculation. On Win32 use typed
fields and the same before/after callback. Verify with --case walkers.
This covers Hit and its filter. The earlier bullet callback and taking
over movement remain separate capabilities.

### Drawing scale and rail transport

Bounce uses the same actor_scale implementation on all four builds. A
model's local box is valid with flag 0x40. LS3DF UpdateHRBoundVol tests
it at +1cce3 on 1.2 and +1ca83 on 1.0. Hf1 sets it at +1ce04. The bit
0x100 only validates the world box. Ask for the local box lazily before
scaling from the ground. Keep and restore the local matrix across the
outer scene. Frames that inherit another scaled frame are skipped.

C_railway uses a separate frame and a native collision grid per wagon.
Hf1 GetVagon (+92650) looks up the main frame for index zero. For other
indices it reads the array at +110 with a 1-based selector. Use
GetNearestVagon (+90530), TestLineInVehicle (+1d88c0) and the human's
Intern_UseRailway (+18ba40). The collision vector stride is 24 on Hf1,
16 on Win32. Query physics in the requested carriage's space.
The --case transport fixture uses the public SDK for all six rail
operations and samples both RENDER_WORLD and RENDER_END.

### Graphics devices and debugging lines

Build the two private DXVK runtimes with
`python -B tools/build_engine_dxvk.py --arch x86` and
`python -B tools/build_engine_dxvk.py --arch x64`. Repackage after a host
change. The runtime belongs in mml/runtime/<build>. Hf1 obtains callbacks
from the adapter. The Win32 source build owns the callbacks and only
borrows the D3D9 device from its own factory. The original factory remains
usable when its private runtime is absent. No system DLL is replaced.
Both interfaces use the same scene, camera and tessellation for draw_world.
Keep state, targets and viewport through the draw. Clear one-frame requests
only after processing both depth-tested lines and the on-top group.

The paired scene test requires Pillow and counts marked pixels in the
middle of a native screenshot before, during and after a draw. For a
standalone Win32 system-device check, pass expect_d9=False to world_lines.
Ragdoll grip clients and providers use the common host ownership rules.
Actual grip interaction requires a compatible physics provider.

### Native camera and Developer Tools

The shared camera manager uses the same four native-width fields on retail,
source Win32 and Hf1. Bind G_Camera from the game instance, the 17 parameter
records and the engine methods through MmlEngineGameCamera. Hf1 Game+79983
calls SetCar (+1fe370) and +18d846 calls SetMode (+1fe440). The manager starts
at game+78. At +8, +18 and +20 it stores the camera, selected car and mode.
The table at +26c840 has 68-byte records. The lens starts at LS3DF camera+180
(+140 on Win32). Vtable entries 20 and 21 update the world and near FOV.
Keep the original values and restore them on release. Detach a selected car
before its destruction. The player_car SDK call resolves the current or last
car independently of the camera.

The kinematic owner replaces only the on-foot movement operation and jump.
Win32 uses the native human methods. For Hf1 the two movement calls at
+18c941 and +18ca46 target +18d560. Calls +1a1fcf and +128aab target
Do_Jump (+182a50). Keep actor placement and sector updates inside the engine.
Release the request on mission close, actor removal, unload or fault.
Generic entry hooks and code patches use full-width addresses. Native
Hf1 `hook_mid` supplies the register state in `MmlMidContext64`. Its prefix
preserves the Win32 field layout. The [hook contract](MODDING.md)
describes which fields a callback can change. A Win32 DLL in another
process cannot install an instruction hook in the game.

Use --case tools to check the native camera, script callbacks, wireframe,
ammo and flight on both ports. As on retail, player.vehicle contains actor
and type when seated and is null on foot. humans.list keeps the short form.
G_Inventory::Insert can report a remainder after merging spare rounds.
Use human_addweapon through the mission VM when available, just as on retail.

### Frame processing and atmospheric fog

The optional source adapter and the checked Hf1 adapter hand the shared
host a borrowed D3D9 device and a single Present continuation from private
DXVK. The x86 system D3D8 route keeps its original fallbacks. On the
private renderer, enforce shader model 1 at the D3D8 API boundary. Applying
it to the underlying D3D9 device rejected the bridge's own VS 3.0 quad.
Guard against both regressions in tests/test_engine_dxvk.py and the
live graphics case. Neither adapter runs a second Present after a shared
presenter has already used the continuation.

The optional surface contract in mml/engine_surface.h brackets the engine's
post-render callback and lets LS3DF hand software vertex fog to the same
owner as hardware fog. Hf1 validates the software entry and its callers.
The D3D9 adapter saves the hardware fog enable requested during the world
pass and restores it at its end. Only a ready atmosphere request with the
host's depth surface active can take over. The paired-44 city frames used
hardware fog. No software fog invocation was seen in this run.

At this stage both ports reported 37/43 events. The x64 host exposed
209/322 calls and Win32 210/322. Only Win32 had mid hooks at the time.
The engine bundles
include Atmosphere and Depth Pulse. In a 1024 x 768 city frame their
effects were measured from the displayed image across owner changes
and hot reloads. Temporal object motion and secondary cameras are separate
capabilities.

### Temporal graphics and local Upscaler test

Both runtimes can bind face-group callbacks and the main-thread stream
of CPU-deformed positions. They feed the same history, camera motion
and object-motion passes as the retail host. Capability reporting for
gfx_motion requires the complete group interface. Hf1 checks all four
renderers, the skin update and their data layout before activation.
Nested group draws stay with their outer owner. The prior pose is
captured before the stream is written again.

Use `tools/engine_lab.py --build <lab> --stage --local-upscaler` for
a private lab with the graphics dependencies. Build the x64 sidecar
and both frontends first. The option checks the local AMD and NVIDIA
files and amends only that lab's installation, outside the reproducible
archive. A subsequent plain stage retains their previous ownership
records. F12 switches providers. Use `config.set` or the mod panel
under Options to adjust the other settings.

Run `python -B tests/game/engine_ports.py --case upscaler --case graphics`
on a machine with NVIDIA SR. Check real frame counters and the bounds
of a projected sphere in the final display across both providers,
DLAA, hot reload and release. The world stays native and unjittered
through FSR's first GPU submission. Its cropped warm-up is discarded,
and the first displayed result starts a fresh history. Real NVIDIA
Frame Generation and Neural Rendering require separate hardware tests.
The upscaler checkpoint exposed 210/322 functions on x64 and 211/322
on Win32. The later Hf1 [skinning work](../knowledge/notes/skinning.md)
added CPU weight replacement and GPU palette skinning.

### Deformed CPU mesh queries

`MML_ACTOR_MESH_SKINNED` selects LOD 0 in the actor and frame mesh queries.
Native GetVertexPos updates the bone-dependent cache, including rigid
vertices. The cache for each visual keeps a separate copy of the positions
and normals until the next frame, even on a second pose change or destruction.
Hf1 validates slot 37 on both the SNGM and SMMR tables. The embedded
Win32 build also uses slot 37. The older retail 1.0 uses slot 36.
The optional layout tail is accepted only if its size covers the field.
Check with `actor.meshes {"actor":"player","skinned":true}`.
Paired-48 compared two copies of Paulie. This validates the single mesh.
A morph-specific animated face and a GPU palette remain to check.

### Native pages and settings (paired-49)

Use the same page registry, owner cleanup and Options > Mods controls
as on retail. The optional menu binding supplies the engine's allocator,
component factories, base page lifecycle, text lookup, keyboard navigation
and parent menus. Older bindings without the tail keep their stock menus.
Both ports handled mouse focus on inserted entries, keyboard selection,
a live Developer Tools reload, restoring settings and the seven control
types on a temporary bridge page. The local Upscaler page also changed
the SR preset from Default to J and back. This build reported 218/322
on Hf1 and 219/322 on Win32 with the private graphics backend.

### Profiles, statistics and Telemetry

The save adapter has an optional progress callback. Hf1 uses the header
and live bitfields observed in ProfileSave, ProfileLoad and SaveGameLoad.
Garage entries are 16 bytes on Hf1 and 8 in the source build. The host
reads numeric saves through its usual path and looks up the chapter names
in the engine's database. Statistics use the same event counters and
persistence as retail. Sampling starts only when a mod calls stats_get.

Paired-51 checked 105 profile saves, chapter 20, slot 561, the masks,
story_reset menu insertion and reload, a cancelled confirmation with
unchanged file hashes, and a live SDK statistics consumer in each engine.
Paired-53 loaded the public SDK Telemetry example, timed a lap, reloaded,
reset it and compared speed with the game under real accelerator input.
The seated car comes from human_motion_state. player_car also remembers
the last car for refuelling information and the repair hotkey on foot.
Paired-53 reported 220/322 functions on Hf1, 221/322 on Win32 and 37/43 events.

### Native item registration

The inventory adapter can supply two additional callbacks to allocate and
publish a table using the engine's allocator. An older reader is still
accepted. The shared item registry reserves IDs in mml/items.json, keeps
the native records and fills gaps without shifting stock entries. When a
mission reload replaces the native table the host registers its entries
again. Only the complete binding advertises item_define and item_find.

Paired-54 and -55 defined, gave and took a key, reloaded its mod, then
reopened both games with ID 35 still reserved. The original 1.0 and 1.2
labs assigned ID 37 after two existing reservations. All four item files
were restored to their pre-test state. Paired-55 also matched all eleven
garage entries and steal_cars in story slot 375.

### Native animation controls and handover

MmlEngineAnims supplies the game catalog, replacement, simple clip,
control and clock functions. MmlEngineRecovery describes the actor and
traffic element layouts independently. The ports and retail hosts share
the handover, get-up orientation, root fitting, joint-local interpolation,
filter ordering, car contact scope and ownership cleanup. Poses are saved
after the last model update and checked against the current owner. On Hf1
only the two calls in the traffic tick are eligible for a shortened sweep.
The Win32 overlay calls the same service at the two source expressions.

Paired-57 and the two retail labs selected a real stance-dependent idle,
replaced its 2880 ms clip with a 1000 ms clip and restored the original
on mod reload. The native catalog had 576 entries. Paired-58 ran the new
recovery case via sdk_interop_probe. It exercises rider and stale-frame
rejection, native knockdown, an explicit pose, cancellation and unload,
car impact phases and an obstacle behind a rising walker. With no other
motion provider loaded the first measured advances were 20.7 mm on
Win32, 22.3 mm on Hf1, 23.1 mm on 1.2 and 19.9 mm on 1.0. All four
reported zero horizontal model-to-element error on that step. This test
does not require or qualify a port of the separate ragdoll plug-in.

### Recovery contact and query exclusions

Paired-61 also verifies an individual walker's dynamic collision exclusion,
a second query with the original object restored, and ray and sphere
ground hits with the walker ignored. The same probe passed retail 1.0 and
1.2. A moving primitive has a traffic manager as its owner. Excluding one
walker by that owner would also remove its neighbours. Use the individual
embedded primitive at the reviewed recovery layout and never interpret
the walker's position as an actor frame. The first get-up steps on Win32,
Hf1, 1.2 and 1.0 were 20.5, 22.2, 28.5 and 19.8 mm with zero measured
horizontal model mismatch in these samples.

### Secondary camera and view ownership, 2026-12-21

Both ports use the same camera save, projection, sector, lens list, visibility
scope and scene-view callbacks as retail. The embedded Win32 bridge obtains
the viewport, callbacks and globals from its build. Hf1 validates the layout
and uses the original scene renderer with two scoped gates for sound and
lens collection. The private DXVK adapter validates a viewport against the
bound D3D9 surface. Its D3D8 cache can still describe the game window.
Previously the 840 x 880 stereo sample in a 1024 x 768 window lost both
eyes on Hf1 and the first on Win32. A view cannot allocate a target after
removing itself during placement. Retirement during a draw or graphics
pass keeps the current frame's borrowed textures valid.

Paired-62 checked independent asymmetric eyes (63.97 mm), opt-in view
passes, per-view visibility, the daylight backdrop without foreground
callbacks, audio counts, self-removal and unload. The side-by-side run
then drew 542 pairs on Win32 and 522 on Hf1 without skips or faults.
The 8x absolute difference image for the left half-frustum measured 0.26
and 0.09 mean 8-bit levels in the unobstructed region. Retail 1.2 and
1.0 measured 0.60 and 0.22, with the 1.2 lab's DLAA provider unloaded
for the comparison. The rear_mirror example now uses the public SDK for
its anchor. This tests view rendering, not headset hardware or a VR mod.
The paired graphics regression passed on both ports.

### Submitted geometry and buffers

The engine face-group contract carries the texture and billboard fields.
Win32 obtains them from the checked source overlay. The Hf1 profile
checks the material copy, texture creation and billboard accesses. An
incomplete group leaves the corresponding services unadvertised. Both
reuse the host's draw interception, texture survey, hide rules, capture,
draw observation, billboard and indexed vertex services. The disabled
draw_probe example walks SDK frame parents, keeps pointer-sized model
identities at submission time and still accepts retail D3D8 CPU draws.

Paired-63 exercised graphics, views, geometry and upscaler switching.
Paired-64 used the active D3D9 parent for vb.selftest. The DXWrapper
lab requires that factory to produce a matching device. The two ports and
retail 1.0 read 626 triangles in eight submitted groups of the taxi. The
modified retail 1.2 car submitted 59,952 in 24 groups. The test locates
the largest exterior material by world bounds and confirms both removal
and restoration in actual frames. Each build returned an indexed 199
vertex sample for Tommy and no buffer-page mismatches. Available SDK
functions with the private renderer reached 242 on Hf1 and 243 on Win32
of 322, with 38 of 43 events. Scene collection followed in a later build.

### Native shaders and shadows on both ports

The eight shader and shadow functions use the shared renderer. Pass
`--case shaders` to `tests/game/engine_ports.py`. The test draws an
override on actual car materials, checks the normal stream, restores
the original drawing, then requests maps from a camera and fitted
bounds. It also checks the shadow surface through the SDK, exercises
invalid requests, unloads its owner and runs the sun shafts example.
The example ships disabled. The shadow tail of `MmlEngineViews` is
optional. An earlier ABI can still render auxiliary views without
advertising the shadow functions.

The driver renders scene casters with an orthographic camera. Save
its viewport, property cache, camera and listener bindings as well
as D3D state. On Hf1 the auxiliary dispatch copies the orthographic
planes at LS3DF+452B5 and bypasses distance LOD selection only for
this draw. Both ports isolate the lens list and listener. The lights
cache keys on the game frame, including when multiple requests run
in one frame, and clears on mission close.

For embedded Win32 the generated LS3DF sources now pass to CMake as
one list. Prior shadow runs returned 2,980 triangles at every radius
because an independent list still selected the original portal code.
The same discrepancy affected morphs and particles. Check every
generated source against the target's actual build input before
compilation, including sources creating their own PCH.

Private runs on 21 December (paired-66 and the same tests in both
retail labs) gave these native caster counts in a small city scene.

| build | 25 m | 60 m | 90 m | pixels changed, then restored |
|---|---:|---:|---:|---:|
| Win32 | 3,574 | 6,804 | 12,148 | 76,114 |
| Hf1 | 3,572 | 6,802 | 12,418 | 74,898 |
| retail 1.0 | 3,574 | 6,804 | 12,132 | 62,814 |
| retail 1.2 with replacement car | 220,764 | 223,994 | 229,594 | 61,100 |

Counts are samples, not fixed thresholds. The 1.2 lab has a high
detail car and the labs have different far planes. The tests also
check fit, alpha cutouts, mesh rendering and lifecycle restoration.
The shadow checkpoint exposed 250/322 SDK calls on Hf1 and 251 on Win32
with the private renderer and 38/43 events. For Hf1 scene collection,
see the [current coverage](COMPAT32.md#coverage).

### FSR submission and delayed startup

A concurrent four-lab run exposed two distinct deadlines. A fixed
5 ms reply budget let a reduced frame through the fallback (paired-65).
Time submission separately from the GPU fence. The budget tracks one
frame interval from 5 to 33 ms and an unrelated reply cannot renew it.
The state command reports both wait and worker maxima. On Hf1 a reply
took 8,527 µs in paired-67 with no fallback.

Retail 1.2 unloaded the legacy DLSS foreground library at 10:43:24.054
and finished unloading its worker at 10:43:37.578. The new FSR request
had already cancelled itself at 10:43:34.937. After ten seconds a cold
request now gives up the render slot while retaining the current setup
ID. A matching reply can resume it. Switching away cancels it.

For a reproducible check, load the side test fixture before the upscaler,
start its `write_later` for 14,500 ms and immediately unload that fixture.
It joins the worker on the sidecar thread. During the wait both retail
builds reported 1024×768 native output, no upscale or jitter owner.
Both then ran FSR Quality, DLSS Quality, DLAA, FSR and a reload with
zero stretched frames. Both ports passed the same provider transitions
in parallel (paired-68). Removed the temporary retail fixtures.

### Mission loading, December 21

The relevant interval is MISSION_OPEN through MISSION_LOADED, ending
on the first mission tick. Process startup, profile selection, scripted
cutscenes and the time until a player can move are separate. On a
warm run of save 375 the Hf1 process requested 93.8 MiB while the
entire NVMe drive read just 12 KiB. Its busiest thread used 3.67 CPU
seconds in 4.34 seconds elapsed. These observations concern cached
loads on one machine. They say little about an uncached texture pack.

The source path is C_mission::Open, LS3DF's LoadHierarchy for the
scene, the mission data and base cache, then game initialization and
saved actor state. LoadHierarchy has a loading flag and shared frame,
material and image state. A worker cannot safely invoke a second copy.
The first acceleration targets repeated work on the game thread.

* The cache reader resolves visuals against the primary sector. The
  Hf1 collision reader first tries the driver's exact fast search.
  Only its fallback traverses the primary and backdrop sectors. The
  stock collision reader has no such fallback. Preserve this distinction.
* Each program restores its own frame registers. The first two searches
  take the native route. For longer batches build an index on demand
  and release it before the next actor. No index survives the reader.
  Preserve sector order, first matching name, type filtering and the
  original-name requirement of retail LS3DF 1.0. Other callers, non-ASCII
  queries and allocation failures delegate to the native implementation.
* Win32 uses source callbacks. Retail and Hf1 match reader and caller
  signatures. Hf1 also checks the LS3DF offsets in the reviewed image.
  On Hf1 only, coalesce intermediate loading screen repaints
  within 50 ms. Keep native bar updates, initial and final paints,
  capture mode on Hf1 and normal gameplay presentation. The 1.0 retail
  paint routine can also dispatch a menu event. Leave retail timing alone.
  Win32 initially used the same cadence as Hf1. The Old Prison median
  increased from 796 to 813 ms in that experiment, with no meaningful
  benefit at the hotel. Retain the native Win32 display schedule.

Run these from the repository with the matching labs closed. The default
profiles here are 4 for the ports and 1.2, and 0 for 1.0.

```
python -B tests/game/mission_load.py --ports
python -B tests/game/mission_load.py --retail
```

The runner launches each pair concurrently in new processes. The warm-up
uses process-local MML_LOAD_INDEX=verify to compare actual pointers and
return the original answer. On a difference the reader falls back and
the test fails. Then alternate off (native lookup and presentation) and
fast (default). The log arrays count calls, indexed answers, indexed
misses and total lookup milliseconds, including index construction.
Script rows are logged only during verification. Compare the same
profile's slot, mission, health, position, inventory, garage and car
permissions across modes. Wait for the rifle in Old Prison before
comparing the player. Compare ports with each other too. The two retail
profiles contain different saves.

On the railway checkpoint, all four builds matched the native pointers
for 331 block lookups and 125 indexed script references out of 207.
Hf1 also agreed on all 5,160 collision misses. None of those misses
was converted to a hit. For example, one Hf1 fast run spent 2.39 ms
in those collision searches. All four versions reported 80 people.

The measurements are end-to-end times for the interval above. Run
each pair in isolation from the other pair. Each timed mode runs three
times with fresh processes and warm OS caches. Small differences inside
the run-to-run spread are inconclusive. Keep the two retail saves
separate since the profiles differ. MML_LOAD_INDEX=off leaves the
instrumentation installed while selecting the original implementation.

The following are warm medians in seconds for native → fast. Retail
rows combine the first pair and the two additional pairs. The final
port run overlapped the offline regression, which copied 10.1 GiB of
old live64 files per fixture. Use these as observed timings only.

| Build | Railway 375 | Hotel 155 | Old Prison 465 |
| --- | --- | --- | --- |
| Hf1 x64 | 4.215 → 2.389 | 1.403 → 0.420 | 1.626 → 0.647 |
| Embedded Win32 | 3.219 → 3.010 | 0.614 → 0.616 | 1.035 → 0.859 |
| Retail 1.2 | 4.643 → 4.296 | 0.694 → 0.710 | 0.960 → 1.016 |
| Retail 1.0 | 4.549 → 4.301 | 0.731 → 0.808 | 1.016 → 1.052 |

Neither small checkpoint requested an indexed lookup during verification.
There is no evidence for a loading time improvement on these two
missions on the three 32-bit builds. The fast mode timings include
slower samples. Do not treat the Win32 prison difference as a win.
Hf1's gain on those two checkpoints comes from the presentation change.

One additional isolated pair after the file copies finished recorded
Hf1 times of 3.980 → 2.170, 1.363 → 0.367 and 1.500 → 0.672 in the
same order. Win32 measured 2.984 → 2.826, 0.530 → 0.556 and
0.767 → 0.895. The last two pairs do not exercise the index in
verification and use the native display path in both modes.
Local receipts in `build/engine-labs` are `load-ports-final.log`,
`load-ports-quiet.log`, `load-retail-01.log`, `load-retail-other.log`
and `load-retail-other2.log`. No cold disk test or parallel scene
loading claim is implied.

### Hf1 load path on x64

The next pass is exclusive to Toiko Hf1. Run
`python -B tests/game/mission_load.py --x64 --save 375 --repeats 3`
for a native verification pass followed by alternating runs against the
first index (`MML_HF1_LOAD=previous`). `MML_LOAD_INDEX=off` remains the
fully native comparison for the reader, placement and progress changes.
Time starts at MISSION_OPEN. The seconds field ends on the first
mission tick and excludes the menu. The x64 harness also records the
first render callback after that tick, the fourth update and the longest
of those first three update intervals. These are elapsed times since
open and a gap in milliseconds. They do not measure screen presentation
or the end of a scripted cutscene. Use fresh processes and an unchanged
file cache policy. Do not mix stack sampling with wall time comparisons.

* Search only the literal name scan of C_I3D_cache::Open after it removes
  the destination. Preserve first-match order, wildcards, non-ASCII queries,
  directory search, reference counts and eviction. Compare byte offsets
  and misses at both exits in verification mode.
* Track world and backdrop names across initialization and script
  restoration. Observe links, unlinks, name changes, duplication, image
  reads and frame release. A second table indexed by frame address makes
  removal independent of the number of frames with identical names.
  Leave ambiguous matches in the selected sector to LS3DF. Rebuild on
  owner or root changes. Losing a required hook disables that reuse.
* For the reverse child loop keep the last cursor for each parent in
  a bounded table. Invalidate all cursors on a hierarchy edit. Resolve
  only existing model slots in the cache block reader. The original code
  creates missing models. Compare both optimizations against native
  answers in verification mode.
* Index the reverse texture scan by folded ASCII name. Match the native
  flags and alpha name on candidates, leave creation and references in
  LS3DF, and invalidate on close or a changed pointer prefix. Compare
  both native exits in verification. In moving272, Hf1 took 22.386 ms
  for 6,257 scans, and the index took 4.302 ms with identical results.
  Use `MML_HF1_LOAD=textures-native` to isolate the scan.
* Snapshot the local and data-root Maps directories while loading.
  Track changes to both the directories and their parents. Only supply
  negative results for eligible names. Existing files, mod priority and
  the selection of texture formats stay with the original readers.
  The same directory guards apply to flat ANIMS, MODELS, SOUNDS and
  TABLES lookups after the mod override check. Only handle the two
  read-only CreateFileA call shapes verified in rw_data. Use
  `MML_HF1_LOAD=native-open` to omit this second probe.
* The first pass collects byte ranges read through the game's own API
  from read-only DTA entries. A background writer creates a local
  machine cache in mml/cache-hf1. Never distribute it. Match open archive
  identity, volume, size, last write and change time, then entry offset,
  length and byte range. No paths, save state, pointers or loose files
  are cached. Read and verify independent 64 KiB chunks on up to six
  workers. Discard unavailable ranges and use the native reader immediately.
  Only the owner thread sees the engine handles, logical positions and
  output buffers. Compare bytes in verify mode and return the native read.
  Cap a mission at 192 MiB and the local store at 1 GiB. Keep game code,
  the live scene and all Direct3D calls on the game thread.
* Share archive ranges across missions. Store only new bytes and the
  order of pages first requested, including borrowed pages. The plan
  contains 96-bit file identifiers and page indices. Accept just one
  level of dependencies. A new mission may inspect existing indices
  and schedule limited lookahead. On repeat, read only pages on the
  plan. A page is usable only after its stored hash and decoded size
  match. Do not copy late bytes back into a second file. Open each source
  at most once during a load, including an unavailable one. The native
  reader also handles changed archives, missing pages and loose overrides.
  The local cache is optional and can be removed with the game closed.
* A restore in the current scene can skip the open entirely. Retain up
  to 16 MiB of complete archive entries at least 2 MiB each, qualified
  by the same archive identity and entry boundaries. Forget them at
  scene close. Use `MML_HF1_LOAD=no-resident` for comparison. Nine
  city restores in rep30 had a median 141 ms versus 156 ms without it.
* A change file loaded after initialization runs its own synchronous
  reader scope at C_game::LoadDiffData. A nested call reuses its parent.
  The independent read plan uses the change name and a separate key
  prefix. Leave live script scheduling and the scene's retained entries
  alone. Use `MML_HF1_LOAD=native-diff` to isolate the scripted reader.
* For native misses and first visits, map read-only DTA files in
  rw_data. Recognize an archive in its own open path and scope cursor
  reuse to absolute reads in the two reviewed functions. Flush the
  logical file position before unlocking, on other operations and on
  exit. Verification checks bytes and the real file position. DTA
  decoding and file selection remain native. A trial with 32 KiB logical
  read windows cost more than it saved and was removed.
* For a bounded archive cache hit under the original lock, advance both
  the logical and the in-block cursor exactly as the pinned absolute
  seek does. `MML_HF1_LOAD=seek` keeps native seeks and checks those
  fields (468,608 matches in cursor24). Handle closure invalidates
  mappings and identity lookups even when another thread did the close.
  Report blocks outside the plan separately from pages still in flight.
* A direct menu entry calls Open and reads collisions before SaveGameNew.
  Start this scope after the internal Close and finish at the end of
  C_game::Init. An unsuccessful Open, a Close or entry into normal ticks
  also ends it. SaveGameLoad owns its whole scope including the restore
  after Init. Observing an already active mission starts no reads.
* GameInit calls CalmVehicle(20) per vehicle. The wake request survives
  every Tick until the final Update, preventing the solver's own rest
  path. Allow native settling after one simulated second of continuous
  vertical motion at or below 0.01 m/s. Keep the original deadline.
  In a mixed parked-car scene, ending the wake too soon let the solver
  settle during a suspension oscillation. The Old Prison sample now
  differs from the native timed loop by up to 16.6 mm at restore, down
  from 27.5 mm. Native runs also differ. This is not bit-exact.
  SaveGameLoad
  also adds missing garage actors with placeholder transforms, then
  restores their vehicle states after GameInit. For those exact insertions
  still in their garage slots use the native zero-budget Update and reset.
  Apply the wake acknowledgment at two script call sites only inside
  initialization. Leave live driving, spawning, other settling calls and
  scene placement to the engine. `MML_HF1_LOAD=lookup` excludes this change.

The first Hf1 verification at the crossing matched 16,956 resource
searches, with seven delegated to the engine. All 23 cars exhausted the
20 ms budget in the original loop. Twelve scene vehicles subsequently
reached rest in 7–25 steps, and the other eleven were saved garage cars.
The first isolated pair after both changes measured 2.071 → 1.253 s
(`build/engine-labs/fast64/garage-*.json`). This is one warm observation.

The x64 benchmark samples position, health and vehicle velocity and
origin when SaveGameLoad returns, before the next simulation step
(`MML_HF1_STATE=1`). The player's position in a car is local. For a
moving start compare both that and the vehicle's world position at the
same boundary. Keep the live position check for stationary starts.
With `MML_HF1_POSES=1` the adapter logs each vehicle too. In save 497 the
car was travelling at 20.8 m/s. Comparing the first remote queries gave
different positions even on two native runs. All 53 vehicle poses and
velocities agreed at the return boundary in moving28, including two fast
loads and one native verification.

The mapped-file check (mapview2-verify-mapped) agreed on 28,845 reads
and 10,954 cursor commits. For an isolated layer comparison use
`MML_HF1_LOAD=files` for the directory snapshot without mapping or a
pack, `mapped` for mapping alone on top of it, or `pack` for just the
pack on top of it. One crossing sequence took 1.007, 0.936 and 0.772 s
respectively, then 0.735 s with both. The first loads of the hotel and
prison took 0.293 and 0.332 s while building their packs. The native
comparison for this block used `--x64 --baseline off`.

The initial city Free Ride (Hoboken, no traffic, pedestrians or police)
comparison was 2.601 s native, 1.020 s with the previous loader and 0.472 s
with a pack (metro17). One first visit including capture of the same
city took 0.666 s. Night city, Little Italy and countryside subsequently
reached the first tick in 0.512, 0.431 and 0.178 s with their own packs.
These are individual measurements, not cold storage timings.

In the shared-cache experiment (23), each row starts a fresh process.
Capture includes existing shared pages from earlier rows and the menu.
The first railway capture had no other mission in the cache. Verify
uses the native bytes and compares the available fast answers. Time
is in seconds to the first mission tick, with warm Windows files.

| Hf1 load | Capture | Repeat | Reads compared |
|---|---:|---:|---:|
| Railway Crossing, 375 | 0.992 | 0.734 | 461218 |
| City, Hoboken | 0.588 | 0.469 | 404125 |
| Hotel, 155 | 0.315 | 0.229 | 140294 |
| Old Prison, 465 | 0.349 | 0.263 | 187622 |
| Night city | 0.599 | 0.482 | 439741 |
| Countryside | 0.262 | 0.195 | 110496 |
| Little Italy | 0.594 | 0.468 | 344054 |
| Night countryside | 0.267 | 0.191 | 106011 |

All 2,193,561 comparisons matched. The first eight images including
the menu used 216 MiB of compressed data in format 2, down from 458 MiB
in separate images. Format 3 switched to smaller pages. For the hotel
that reduced the prepared bytes from 120.7 to 56.6 MiB and the reads
falling back due to late pages from 39,504 to 544. To compare direct
entry use `--x64 --baseline off --ride city --ride city-night --ride city-small
--ride countryside --ride countryside-night`. Lab Free Ride autosaves normally.

### Hf1 archive resources in RAM

The x64 loader starts a background pass at the first indexed load.
The main menu and mission selection never wait for the full pass.
Use `MML_HF1_LOAD=no-preload` on a development launch to keep the
previous per-mission page reader. The normal desktop launcher enables
preloading. The existing page packs and their disk budget are unchanged.

The worker enumerates candidate names with the host's archive catalog
under the configured asset root. It opens its own read-only entries
through the pinned rw_data API, starting with block lists, model
geometry and the maps used by those models. It copies at most 128 KiB
per read and closes its own handles. Its read-only mapping uses the
same validated rw_data imports as the foreground, with separate
per-thread cursors. Both threads observe handle retirement. The worker
releases these views before announcing readiness. Compare startup with
`MML_HF1_LOAD=native-stream` to use the original file reads.
The worker can fill immutable DirectSound sources through its retained
device reference. Only the owner calls LS3DF or creates GPU objects.
The foreground reader signals demand before acquiring the gate. The
worker waits at the next chunk or file boundary until all scoped imports
have been retired. A mutex without this signal allowed the worker to
repeatedly reacquire the gate. The transitions test reports each handoff
in milliseconds. During partial preparation the first mission tick
also signals demand. This second signal pauses the producer at a
chunk boundary but holds no mutex across the tick. It covers the
music decoder's ordinary archive callback after the restore reader
returns. A nested change reader still takes its own lock. Release
the signal on tick exit and cancel it before shutdown. Compare with
`no-tick-priority`. No rw_data record address survives an unlock.
Engine shutdown cancels and
joins the worker before releasing the library or removing the adapter.

Each completed file is keyed by archive identity, offset and length.
Mission reads still open through the game's file selection and the mod
chain. Only archive reads with a matching current stamp and range can
hit RAM. This holds for scripted change files too. Closing or recycling
an archive handle invalidates the per-load association. The version of
the city, scene hierarchy, scripts and mutable state are mission-owned.
These decompressed bytes also back the parsed resource catalog.

During preparation an existing page plan fills gaps. Classify each
source once under the foreground gate. A page may be omitted only if
every range on it belongs to a complete library file with the same
archive stamp, offset and size. A single missing range keeps the page,
including on borrowed pages. Compare with `no-page-trim`. Cold capture
uses the original reader to avoid permanently recording a partial plan.
After preparation, no page jobs are scheduled for the load. A miss goes
to the native reader. Startup requires over 8 GiB available physical
memory and 6 GiB available commit. Stop and discard the library if the
next allocation would exceed 6 GiB of payload or leave less than 4 GiB
physical or 2 GiB commit during preparation. Entries over 256 MiB and
unsupported or incomplete reads stay native. No new disk image is written.

Use `python -B tests/game/hf1_scenes.py --preload --mode verify --save 375`
to check actual RAM hits against the original reader. This intentionally
performs both reads. For timing use fast mode and compare the same slots
with preloading disabled. Add `--preload` to the six-city Maps session
below for a warm library. Omit it to test immediate selection and
cancellation. Log lines starting with `Hf1 RAM` distinguish partial
hits, skipped entries, elapsed preparation time, and full-library reads.
Measure time to the first submission with no artificial minimum.

### Prepared Hf1 resources

The archive worker publishes three inventories under the foreground
gate. The owner can begin a load at any stage. It never waits for a
specific model, a complete inventory or a minimum display time.
Before scanning unrelated models, use the union of the block model
names to select the first geometry batch. Publish the exact per-entry
placements as soon as the block pass has finished. Prepare the map
for the indicators at the first opportunity. Compare the earlier
order with `no-priority` and the map and allocation order with
`no-early-ui`. None of these hints selects a city or replaces the
live file lookup.

After the block model publication, read each scene2.bin early so
the owner can use the scene cursor and lighting data while the other
models are still warming. Collect table and change references and
prepare the highest-ranked effects on the retained audio device.
Finish Models and publish the scene models before the first block
materials. Read remaining mission BIN files before the mission
geometry and its material dependencies. Use `no-early-effects` for
the former sound order, or `no-world-order` for the order before
both changes. Once this group is ready, the
loader can skip the disk plan while other files are still warming.
Native dtaRead handles every miss. Compare the order with `no-core`
or keep it and disable the early switch with `no-early-direct`.

1. Read each version 1 `cache.bin` independently. Collect the block
   models, parse v29 4DS material tables and prioritize the colour,
   opacity and environment maps of those models. Prepare a placement
   vector per block. Accept it only at its exact immutable archive
   cursor and chunk end. The native slot order, alias substitution and
   block index must agree. Hf1 allocates the destination storage, then
   applies the transforms, visibility, lights and sector links. The
   verification path compares every defined record field after the
   original reader has run.
2. Read the other maps, tables and scene object lists. Accept a model
   reference only if its object type, name, following model chunk,
   intervening fields and end position are unambiguous. Rank first
   requests by distinct scene, since later copies use the game cache.
   The names in `carindex.def` and `playerindex.def` nominate additional
   vehicle and pedestrian models. They never decide which actors exist.
   The traffic, garage, save, police and two pedestrian creation sites
   must supply exactly the name passed to the game's model cache.
3. Rank ordinary opaque colour images from model and mission material
   tables. Ask the original material code for the graph flags. Include
   the map that the indicators request on their first enabled tick.
   Keep up to 1,536 distinct requests. Only retain newly created,
   verified DXT1 images or the indicators' exact 1024 by 1024 RGB565
   map with zero flags. Stop issuing requests at 48 Mi pixels or 3,456
   graph entries. The original texture winner takes precedence. The
   short-lived scene handover remains limited to opaque DXT1 images.

LS3DF prepares detached, unopened-in-game instances on the owner
thread after successful submissions. Disable fast name registration
only while opening this stock. Each static model is freshly opened
at most once per slot and is handed off once, only on an actual
native cache miss. The cache receives a separate private duplicate,
with native naming, ownership and eviction. Keep the filename spelling even if the
cache matched a different case. Only the private, unshared filename
of a freshly opened model can be adjusted. Refill each slot directly
from its resource. No frame returns from a mission. Allow 1,024 block and scene
slots together and up to 384 additional actor slots. After the change
models, a further 1,024 less frequent scene models can use the same
handoff on machines with over 8 GiB of physical and 4 GiB of commit
headroom. Check again at each batch and stop opening these models
at 4,096 graph entries. Compare with `no-extra-scenery`. Batch targets are
3.2 ms in menus and 1.25 ms during play. A single native open cannot
be interrupted. Short batches share watched directory listings.

Retire stock on changed resource roots, loose file membership,
archive identity, material settings, device, capture, mod overrides
or mutations of a tracked image. Exclude both loose trees and their
presaved variants. Release stock before either driver or graph
shutdown. The Windows close path can drain the graph directly.
At the WM_CLOSE call returning to LS3DF+75186, a live Hf1 mission
needs both Close and UnInit before the device goes away. This includes
the scene's last reference even after Game::Done. Preserve the native
driver and device reset paths. The menu-entry harness checks the
process exit code after the adapter stops logging.
Unsupported assets, live frames and changing state stay with Hf1.

**Window close during loading.** The 2027 Mods LS3D progress code also
pumps window messages from inside scene loading. A WM_CLOSE there took
the graph shutdown path while the loader still owned the scene. The
process recorded an orderly host stop, then failed at lsv73+5e31c in a
late scene release during C runtime shutdown. The local stack contained
the graph close return at +75186 and the game scene release at +1468e5.

The x64 adapter subclasses the game's own top-level window on its owner
thread. Store one request while scene work or rendering is in progress.
Resume by posting the original WM_CLOSE at a safe outer boundary. Retry
on a full message queue. Keep ordinary exits synchronous and leave
destroy and session messages alone. The graph path still calls the
engine's own Close and UnInit. Check both the load trace and the actual
process exit code. The bridge can vanish before a late fault. For long
loads the MCP close grace period defaults to 120 seconds on this port.
An explicit wait_s still controls the deadline.

For static block copies at Game+373a the call to Duplicate immediately
precedes formatting the new instance name and SetName. Keep the copied
hierarchy out of the name tree until then. Reuse an inherited name only
when the entire prefix and relative suffix pointer agree. Leave the
final registration to LS3DF. Compare the number of copies with the
number of final root registrations, and stop applying the optimization
if a rename or registration fails. Other Duplicate calls stay native.

The PCM index holds complete mono WAV descriptions pointing into the
immutable byte library. Prepare up to 384 masters. Count distinct scene
and change files using an effect, with extra weight for the vehicle table.
The device limit including on-demand masters is 512
buffers and 96 MiB of sample data. The live reader chooses the file.
Match its exact descriptor and current PCM, check 3D duplication with
the actual device and keep every playback voice independent. The
sound source search checks the driver's live list in reverse order,
using the native string lengths before case-insensitive comparison.

The archive worker also opens a private Vorbis stream for each eligible
track in `sounds\music`, up to 256. Decode exactly 0x84000 bytes per
stream with the game's bundled decoder. Save packet lengths and leave
the decoder at the next sample. Require one logical link, a complete
buffer and the original IShow open site. Resolve the real archive entry
and cursor again before taking the stream. While a track plays, only
its own decoder reads the immutable data. The background worker replaces
consumed streams, sleeping on a change counter when there is no work.
Incomplete, short, loose or unavailable tracks open normally. Seeking
discards any remaining prefix and uses the decoder's normal time seek.

Run `python -B tests/game/hf1_scenes.py --music --mode verify` to compare
the original playback with the prepared stream through the first refill.
Use `--music` for a fast playback test. Both exercise simultaneous
independent cursors and immediate close. Neither changes system volume.

Use `python -B tests/game/hf1_scenes.py --prepared --save 375` to wait
for the byte library and the first complete stock. `--prepared` also
works with `--transitions`, `--session` and `--all`. Only the harness
waits. For a paired measurement run
`python -B tests/game/hf1_scenes.py --compare-ready 5 --seconds .7 --save 375 --save 460 --save 515 --save 155 --save 385 --save 460 --save 375 --save 515 --save 165`.
It alternates fresh processes, keeps the preceding scene fixed and
compares the synchronous restored player and vehicle state. It times
from the restore request through the first submitted frame. The RAM
control uses `MML_HF1_LOAD=no-ready`. To isolate one component choose
`no-placements`, `no-props`, `no-scenery`, `no-actors`, `no-materials`,
`no-samples`, `no-music`, `native-copy` or `native-sources`. The sample switch also disables the
sound source search. Verification reads the original data too, so use
fast mode for wall times.

### Hf1 desktop startup

Place the built launcher beside `A1.dta` under a free name such as
`PlayMML.exe`. The optional `mml/launcher.json` stores the local numeric
profile. Without it a plain launch leaves profile selection to the game.
Use `--profile N` for an existing numbered profile at the main menu.
The launcher resolves the asset root from its own path and starts the original
`Mafia-RE-x64\Game.exe` with the private x64 runtime and data root.
Opening the outer launcher again requests focus for an existing LS3D
window after matching the executable path. The game runs without Python
or the MCP server. Opening the inner executable directly omits that setup.

Build with `cmake --build build/ports-x64 --config Release --target Hf1Launcher`.
The launcher is separate from the staged runtime package. Follow the
[installation steps](HF1_QUICKSTART.md#install-and-play) for a first install.
Verify and back up a previous launcher before updating it. Never overwrite
an unknown executable or the inner game. `PlayMML.exe --check` silently
checks the data location, the pinned Hf1 images and all three runtime DLLs
against the installed manifest. Zero means success. The normal start waits
for the same parallel checks. The [development shortcut](../tools/play_hf1.cmd)
uses the MCP test lab and its profile 4 and supports `--background`.

The first x64 D3D8 factory starts a TSC and performance counter sample.
LS3DF's sole speed query at RVA 0x6f112 consumes that sample for its CPU
log line. The native routine at 0x6b770 otherwise spins for a second.
The adapter checks both images and both sites, falls back to native
timing on a short or invalid sample, and removes the early hook before
regular engine attachment. No simulation timer changes. For comparison
set `MML_HF1_NATIVE_CLOCK=1` on a development launch. The desktop entry
point clears this diagnostic override.

With the test lab closed, run
`python -B tests/game/hf1_startup.py --launcher PlayMML.exe --profile 4 --runs 5`.
Use the installed launcher name and an existing profile in your lab.
Add `--use-config` to check a local double-click profile without CLI overrides.
It times the installed launcher from a different working directory
through the new main menu log entry, verifies the live adapter, profile
and menu, and closes each checked game. Report the first run separately
from repeats. These are fresh processes with the OS file cache intact.

### Shared loading service

The [public SDK](MODDING.md#mission-loading-and-prepared-resources) exposes
prepared resources, scheduling and measurements to independently loaded
clients. The acceleration runs with zero clients. The Hf1 build registers
a provider after its hooks install successfully and before host capability
discovery. Only verified groups enter the supported mask. Uninstall clears
the provider, policy and observations.

`host/loading.h` owns policy arbitration and the camera-based activation
budget. `host/loading_stock.h` provides an exact-size stock template.
The adapter supplies observed size quotas and a matched native allocator.
Heap, archive, mesh, lightmap, model, sound, script and save layouts stay
private. The build adapter still handles native lookups, parsing, duplicate
suppression, asset invalidation and reference transfers. A model that
enters a mission cannot be lent to another mission. No SDK call publishes
a native model, scene pointer, archive cursor or worker-owned map.

A load request snapshots policy once. Existing code reads the snapshot
directly. The two refill loops sample their live budgets between batches.
Inventory counts become readable after the worker publishes completion.
The SDK uses the same validated resident spans as the music reader.
It resolves the current native handle for an explicit query, checks the
requested range and copies the bytes before closing the handle. Reading
state neither waits for the worker nor iterates over the model catalog.

Run `python -B tests/game/hf1_loading_sdk.py` against the staged Hf1 lab.
The disabled-by-default probe takes and releases claims, requests models,
reads resident data and checks both bounds and timing. Three launches
select slot 460 with defaults, three opt-outs and all twelve original opt-outs.
Slot 10 checks the later control dispatch with tracing off. Each process
makes a single selection from the main menu. Use the separate entry
benchmark below with the probe disabled to measure the ordinary path.

The thirteenth group, `MML_LOAD_HIDE_PROGRESS`, is independent of
`MML_LOAD_PRESENT`. The [LoadRemover example](../mods/examples/load_remover/README.md)
uses the same snapshot for artwork creation, progress draws and the first
scene submission. A capture still invokes the original renderer.
Run `python -B tests/game/hf1_examples.py --profile 4 --slot 490` with the
lab closed and FPS Unlock enabled. It checks concurrent owners, release,
reload and actual progress draws in three new processes. Use a valid profile
and a stationary save with a unique menu label in your own copy.

### Hf1 first frame and player control

`python -B tests/game/hf1_entry.py --save 460 --save 515 --pairs 5`
uses one main-menu selection per fresh x64 process and alternates the
prepared control (`MML_HF1_LOAD=no-streaming`) and fast tiers. Add
`--immediate` to select during preparation. Add `--menu-wait 0.8`
for a later selection. The menu may already have been open for part
of a launch poll. To match selection ages use `--immediate --menu-age 2.6`
instead. The harness delays only the final row command until the
requested menu age if there is time left. Compare selection_age_ms
in the receipts. The application adds no delay. Use `--all` instead of
individual slots to cover the visible profile. These tests never
enter the pause menu or advance through a chapter.

The log time of the real Load Game command includes menu dispatch and
close, at millisecond resolution. Also keep the steady-clock interval
from SaveGameLoad to the first successful primary submission. Count
control only when GameLoopSingle has sampled fresh actions and the
current player's unlocked AI dispatches the walking, driving or
passenger path. Keep the first submission following that dispatch,
the gap to frame two and the worst of the first eleven intervals.
A cinematic can submit without ever reaching control during the test.
The measured endpoint excludes physical display scanout.

The per-process JSON records include menu_frame_ms for the first
scene frame, menu_input_ms for the unlocked dispatch, and
menu_controlled_ms for the frame that reflects it. Project the last
two onto the menu clock using their differences from the first
submission. Keep both null until an unlocked update has occurred.
The separate prepared field records the out-of-band wait in the
test harness. The desktop game never waits for this condition.
The summary counts frames inside 83.33 ms assuming a 60 Hz display.
For a restored player still awaiting dispatch, `--wait-control 10`
reads the actual lock byte checked at Game+19f3db and observes up
to ten more seconds of that scene. Stop at the first controlled
submission. Do not send input or alter the lock. `--poses` includes
registered vehicles at the restore boundary and compares their
positions and velocities across pairs.
The geometry counters record non-skipped object and lit groups in
the first and twelfth primary scene submissions. They do not prove
pixel visibility through a scripted overlay. Hold the launched
process handle until exit. A successful entry also requires normal
mission teardown before the graph and an actual zero exit code.

The opponent grid uses the same suspension rest test as parked cars,
only inside the original PlaceCars initialization. Compare with
`no-grid`. When a saved car is absent from the scene the loader may
create a placeholder before applying its saved position. Do not spend
the full physics budget dropping it from the temporary position.
Restrict this to the specific save insertion and the first matching
actor and frame name. Keep the final native update and velocity reset.
Check the matching GUID record. Garage and existing cars keep their
own paths. Compare with `no-placeholders`.

On fast Hf1 the primary render may be shown after the first completed
world tick and input sample. Preserve the native skip counter decrement,
the result check, the camera, simulation and scripted lock. The
presentation decision changes at Game+1cb643. Keep the earlier muted
listener pass in Init and omit its invisible geometry. The driver
draws the full visible pass. `no-early` retains the old decision.

The timer at Game+1cb179 still uses the original 16 and 83 ms simulation
limits. During a scripted lock only, preserve its startup behavior for
the remaining native countdown. After the first successful submission,
read the live lock byte before omitting any lower-bound sleep. Keep the
next render hidden if the previous submission is less than 16 ms old,
up to two consecutive times. The engine executes every update and
render. Always show the first world frame and the first frame with an
unlocked dispatch. Never change the native lock or extend the startup
count. Compare `no-lock-batch` for the clock change alone and
`no-lock-clock` for normal pacing after the first submission. The
entry log counts eligible timer calls, milliseconds below the lower
bound and consecutive renders combined into later presentations.

Skip only the creation of pictures and labels by the untitled
GM_LoadProgress::OnCreate when progress rendering is suppressed in a
load. The base menu, bar, callbacks, input and close still run. Titled
dialogs and capture use the original method. Compare with `no-loading-art`.

Only the inner city activation check at Game+6570 can defer a block.
Keep the original outer check and current visibility. Try 24 m first
and extend the radius by 40 m per batch after submission. The engine
checks the actual camera, activates whole blocks and retries pending
work on the next scan. The 2.2 ms target excludes an indivisible final
block. `no-blocks` retains synchronous activation.

The scene reader at Game+14c56a can retain a bounded slice of the
resident file for a single default lighting. The enclosing chunk
still seeks to its own end. LS3DF+28680 reads the same bytes on the
owner thread, in batches targeting 1.25 ms after submission. A source
needed for duplication loads immediately. Forget pending objects on
clear, final release or mission close. Multi-level lighting and
unavailable data use the original handle. The unlit material can be
cyan until its data arrives. Use `no-lightmaps` to compare.
During partial preparation a complete, ready range from the local
archive cache can supply the same immutable data by copying it into
the queue. Cap these copies at 64 MiB per load. Never keep pointers
into the disk reader after it returns. Use `no-early-data` to turn
off early block and light data.

The vertex buffer search at LS3DF+6a7eb and the index buffer search
at LS3DF+5d4b1 preserve native iterator order within each format and
usage group. The index buffers only compare usage. Invalidate the
load-local tables on size, tree or buffer lifetime changes. Recheck
free space and the largest contiguous range on each allocation. The
original code tests the chosen buffer again. Use `check-vb` and
`check-ib` for a full walk with original allocation, or `no-vb` and
`no-ib` for the original search.

The tyre mark loop at Game+0xc7b0b parses the wheel width and builds
two complete line and join pairs. A wheel creates the next pair when
Slaif approaches the end of its ring. It uses the engine's driver,
model cache, primary sector and vector allocator. Keep the vehicle's
original target count. The wheel owns every created model until
GameDone. The adapter retains no vehicle pointers. Compare
`no-skids` with `check-skids` to exercise the exact growth path
to the full count during initial creation, without driving.

The menu can also prepare exact-size, unused allocations from the
game's allocator. Confirm both modules' private malloc and free
imports use the same UCRT. Only the return address inside each
original operator new can take a block. Keep the ordinary constructors,
destructors, allocation failure path and frees in the engine.
The stock has a fixed limit of 269,312 blocks. Refill after successful
submissions while memory is available. Spend up to 3 ms per menu frame
before the model pool starts, then 0.9 ms in menus and 0.35 ms during
play. Compare `no-stock` and
`check-stock` for alignment and exact usable size.

Cache only a successful script opcode and the length of its initial
word with the same separator. Programs and entity commands have
separate tables. All arguments and instruction bodies are processed
by their own decoder. Use `check-commands` for a second decode.
Keep the load name index while Hf1 counts down its initial ticks,
including after a visible frame. Retain the edit and release hooks.
Only the presentation timer ends on the first world submission.

Warm a private cache template beside a detached model. A template
belongs to one exact filename allocation, layout and hierarchy.
Discard it before adjusting filename case or when a named root
requires native fast-name registration. Compare `check-templates`
with `no-templates`. Up to 512 extra slots use the immutable change
file's model records. Only a model creation inside LoadDiff can use
those hints. Check the chunk cursor and end, keep the actual save's
transforms, parent and existing-frame test, and verify names with
`check-change-models`. The script's native sequence reader may use
the resident byte library for the first twelve submissions. Compare
`no-change-models` and `no-sequence`.

The engine still owns all sound effects. Only idle, rewound copies
of confirmed spatial sources can defer their initial mode settings.
Realize them before playback or an operation requiring a real device
cursor. Compare `no-spatial`. Each copy keeps its own 3D parameters,
play state and position. Share the confirmed sample and its device
reference until the last independent voice closes. Use `no-shared-ref`
for one reference per copy and `no-extra-pcm` for the previous 256
prepared and 384 total device buffers. In the native sector sound
lists search the live array, including a new search after SetOn.
Use `check-sectors` for the first-match comparison and `no-sectors`
for the original loops.

OpenBin also has a temporary, case-sensitive dictionary for scene
objects. Its keys are snapshots. Keep the last assignment, including
the primary, backdrop and omni sectors. Every Hf1 use reads or writes
the frame immediately. A bounded table replaces individual key and
node allocations for up to 24,576 keys and 1 MiB of text. After
overflow, keep looking up existing slots but route every new key to
the original tree. Dispose of the table at OpenBin return. Use
`check-bin` to compare each probe with the live tree and `no-bin`
for the original implementation.

The completed library also has a last-entry shortcut under the
archive lock. Check the descriptor and file generation on every read.
`check-repeat` resolves every hit again through a separate index and
uses the native seek to verify both offsets. `no-repeat` uses normal
indexing. During load, LS3DF enumeration can walk live links with
64 pending siblings. Read the next sibling before the callback and
the child after it. Preserve cancellation and deletion semantics.
The original recursion handles deeper branches. Use `check-walk`
to check callback order against native enumeration, or `no-walk`
to use the original traversal alone.

OpenBin and the 4DS loader each have one private read cursor on
the owner thread. The former starts at the initial six-byte header
read at Game+14947e, the latter at the four-byte signature read at
LS3DF+61ed2. The real open must have returned a readable archive
entry at offset zero, with a matching complete library span. Validate
the outer chunk length or v29 header before accepting it. The model
can load inside the scene. The native parser still decides every
read, all chunk boundaries and when to close. Both consumers' original
read, seek and close imports must be available. The scene and lightmap
lookups use the current logical position. Send a zero-byte request
through the native reader and recheck its position. Commit before
close or an unsupported operation. Discard these cursors at scope
exit, with no change to unrelated handles and other threads.
`check-scene-cursor` runs the real operations and compares payloads,
seek results and the closing position. Use `no-model-cursor` for the
scene alone and `no-scene-cursor` for the ordinary archive path.

The static collision reader has finished fixing its vertex pointers
when Game+1d313a calls GrantCoherence. Its leaf loop only updates
the face flag byte from the normal and the first edge. An adjacent
cell may reference exactly the same face. Scan the live cell lists
once and mark the referenced elements of the current level's triangle
vector. Reject unexpected pointers and other volumes without the
native skip flags. Provide those triangles in memory order to the
same routine through temporary single-cell views, 512 at a time.
Keep the native arithmetic, disabled faces and unreferenced flags.
This operation is synchronous and complete before Init. No collision
objects or addresses survive it. With `check-faces`, restore the
incoming flags, run the original grid, compare every 32-bit field
and return that original result. Use `no-faces` for timings.

#### Profile 4 entry measurements

The [December 22 sweeps](JOURNAL.md#december-22-hf1-final-entry-comparison)
use F773A1F06A56 and the lab's existing saves. For each menu selection
start a fresh process. To repeat the ready and immediate samples run
`python -B tests/game/hf1_entry.py --all --wait-control 10`
and the same command with `--immediate`. Add `--control-only` to
the first command to repeat the prepared baseline. Use `--pairs` for
repeated alternating comparisons. The recorded ready comparison
paired both paths per save and alternated which path ran first.

All times below are medians in milliseconds from the Load Game row
command. Both prepared columns follow the background work. The
control uses `no-streaming` on this same build. The immediate column
selects when the menu can accept the command, at a median menu age
of 626 ms. Only the test harness waits for background work. Files may
already be resident in the operating system in all three cases.

| From menu selection | Saves | Control | Ready | Immediate |
|---|---:|---:|---:|---:|
| First world frame | 103 | 237 | 116 | 234 |
| First frame with streamed city blocks | 55 | 304 | 150 | 313 |
| First frame without streamed blocks | 48 | 110 | 57.5 | 128 |
| Input dispatch on update one | 88 | 202.5 | 109 | 229.5 |
| Frame reflecting that dispatch | 88 | 238 | 116.5 | 235.5 |
| First dispatch including later releases | 95 | 211 | 116 | 233 |
| Controlled frame including later releases | 95 | 242 | 122 | 238 |

At 60 Hz five display intervals are 83.33 ms. With preparation
45 first submissions and 38 controlled frames fit. All 55 saves with
streamed blocks took longer. The world can be sparse or temporarily
unlit. Slot 95 had six object and lit groups in the first frame and
120 in frame twelve. Record the worst of the next eleven intervals
and the end of block activation separately.

The observation ends in the selected scene. Slots 30, 315 and 375
still had no control dispatch after the extra observation. Slots
35, 50, 125, 285 and 300 had no player on return from restore. Do not
count these eight as playable on their first frame. Do not carry
these measurements over to mission changes during play.

### Hf1 transitions to the first presented scene

The loader holds the last submitted frame while the engine works and
submits the next one immediately. There is no compositor layer, sleep
for an animation, or reveal on gameplay, showroom or menu transitions.
Mission-script effects remain intact. The normal fast desktop launch
logs `Hf1 load: first submission` in `mml/logs/mml.log` after the first
successful primary submission. Sample the time before logging and
releasing the startup name index.

The owner's x64 lab hides the Rust sample overlay with
`config.set {"mod":"hello_rust","key":"show","value":false}`.

Run `python -B tests/game/hf1_scenes.py --transitions` to exercise the
car encyclopedia, Hotel and both exits. The showroom enters ExecuteMenu
directly after Init. Use the first successful submission even when
there is no gameplay render. Add `--preload` to repeat after archive
preparation. Hotel must agree with the gameplay measurement below.

The x64 benchmark also reports `transition.present_ms`. With
`MML_HF1_STATE=1` this starts at the native save-load, mission-open
or new-game entry and stops after the primary device successfully
submits a rendered frame following a tick. For saves this includes
closing the previous scene and all changes after MISSION_LOADED.
It excludes menu navigation before the load, display scanout and the
duration of any scripted fade or cinematic. The old tick and render
times above cannot substitute for this measurement. Do not mix
measurements from earlier builds that held submission for an animation.

* The fast path keeps the last submitted frame until the game draws the
  next scene. It leaves progress objects, callbacks and input alone.
  At the verified progress, wait and initial clear sites it preserves
  terminated-sound cleanup and omits the intermediate presentation.
  A capture retains native behavior. Count progress requests, paints
  and earlier submissions separately. Compare the earlier throttled
  behavior with `--baseline progress`.
* Startup ticks still run. The [first-frame path](#hf1-first-frame-and-player-control)
  makes them visible as soon as the engine submits a world frame.
  At the single GameLoopSingle clock site before first submission,
  ask for the actual elapsed time with the same upper bound and supply
  the original minimum simulation step without sleeping. Resume normal
  pacing after submission unless the player is still locked in the
  original startup countdown. On paths that discard startup frames,
  the original timer also paces the interval from the last discarded
  render to the first submitted frame. Mark that render only for a
  countdown of one and consume the mark once on the same mission at
  zero, before any presentation. All visible frames render normally.
  `--baseline native-first` retains this final interval. Use `--baseline no-clock`
  for original pacing throughout.
* Keep the scene-name index across the loader, change files and
  startup ticks. Link, unlink, name and hierarchy changes still
  invalidate it. If the first submission precedes the end of the
  countdown, retain the index until it ends, the game pauses or
  the next transition starts. Otherwise release it at submission.
  `--baseline no-warm-names` restores separate indexes. In intermediate
  hidden frames only, turn off the driver's RS_DRAWVISUALS for the
  verified primary render call, then restore its prior value. The
  listener, callbacks, scene and script ticks continue. The last
  hidden frame and all visible frames use the full render path.
  Use `--baseline full-draw` for all geometry or `--baseline per-tick`
  to disable both changes. `MML_HF1_TRACE=1` adds per-load times for
  Close, Open (including city blocks), collisions and initialization.
  Nested phases overlap, so do not sum them to estimate a transition.
* GarageGameInit's two parking sites have a 40 ms per-car budget.
  Let both newly created and reused cars reach the existing solver's
  rest condition after their suspension settles. These are real poses,
  distinct from pending garage restores. Keep the final update, velocity
  reset and time limit. Compare with `--baseline no-park`. A fixed-time
  loop can drift horizontally as it runs thousands of extra steps.
  On slots 460, 415 and 540 the largest drift from a parking marker was
  146.3 mm with native timing and 8.4 mm with the rest test. All 40
  parked cars reached rest. Compared to the same fast build without
  this change, all non-garage vehicle positions and velocities matched.
  Earlier placement changes can still differ from the native timed loop.
* At LS3DF's mono sound duplication site, the first copy checks the
  real driver's 3D support. For subsequent software voices sharing an
  immutable sample, keep the source and device alive and defer native
  duplication until use. Only the exact initial distance limits, rewind
  and stop can complete on a dormant voice. Real playback, positions,
  gain, pitch and seeks use separate device buffers. A failed allocation
  is reported and may be retried. Hardware and unsupported paths stay
  native. Compare with `--baseline no-voices`.
* C_bridge::GameInit creates a sound frame for each of the two
  steamships. Linking the frame to its model leaves the creator's
  reference intact. GameDone releases the model and optional passengers
  and omits the sound. Retire that specific reference after the matching
  bridge finishes. Verify the sound frame and its parent at creation,
  forget frames on final release or destruction, and check the slot
  before clearing it. This applies with either reader. Only some starts
  actually duplicate bridge_boat.wav, so count the two sound frames
  separately from the DirectSound buffers.
* In a save load that replaces a scene, a native texture list of at
  least 1,024 entries can supply opaque archive textures to the next
  scene. Keep up to 4,096 references and 32 Mi pixels until the end of
  the load. Only retain existing native winners with matching creation
  and actual flags, ordinary flat BMP names and ready DXT1 images.
  Exclude local files and presaved variants in both Maps trees. Require
  matching archive identities, renderer and graph, valid directory
  watches, no file overrides and no capture. Only a verified native
  creation site can nominate a texture. Close, replacement and write
  locks retire it. Check the watches again before using a transfer-only
  hit. The game still requests each resource and owns its references.
  Small scenes, changed sources and unsupported devices use the normal
  lifetime. Set `MML_HF1_LOAD=no-transfer` for a control session in
  the same process. Fresh launches cannot measure this optimization.

Run `python -B tests/game/hf1_scenes.py --all` for one process per
visible profile entry. Use `--session --save 375 --save 290 --save 385`
for repeated loads through the pause menu and an exit to the main menu.
This second test checks that sounds continue playing and all deferred
copies are released. Title-less internal slots are excluded by the
native SaveGameEnumFiles. Run cinematic slots in separate processes.
To exercise both Maps invalidation and recovery, use
`--session --check-maps --save 515 --save 460 --save 415 --save 497 --save 375 --save 515`.
The test holds a temporary, empty file under the lab's Maps directory
for two transitions. Creation and removal must each prevent one
transfer. The following change of scene must allow reuse again.

For starts like slot 200 the player can be on foot at the return from
restore and riding in a moving vehicle when the bridge next reads him.
Check the initial world position as before. Require a matching
`VEHICLE_ENTERED` for the live player and vehicle after `GAME_LOADED`.
Compare the vehicle name and type, local seat and world-space offset
from the vehicle in one tick. Only moving vehicles in both runs can
use those checks in place of comparing two later world positions.
The position tolerance remains 5 cm.
