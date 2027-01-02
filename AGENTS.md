# MafiaModLoader: guide for AI agents

A mod loader for **Mafia: The City of Lost Heaven** (2002) made for agents first. Its MCP server
gives you the live game (its memory, its objects, the loader's log, its crashes), every mod hot-reloads, and the
game can be started, queried and closed without a human at the keyboard. Read this file, then
`docs/STATUS.md` (current validation, publication and unresolved defects), `docs/PATCHNOTES_2026-11-15.md`
(the update/migration guide), `docs/ARCHITECTURE.md`, `docs/PROTOCOL.md`, `docs/MODDING.md`, `docs/ROADMAP.md` (what is next, what is known to be
missing) and the end of `docs/JOURNAL.md`. Keep the roadmap and the journal current as you work.

`docs/README.md` maps the complete documentation. Dated journals, incident notes and binary hashes are
historical evidence; check current status and the actual installed files before treating them as today's state.
The host/SDK source is shared here; the ragdoll implementation lives in its separate repository.

For native Mafia-RE x64, read [the Hf1 source guide](docs/HF1_QUICKSTART.md) and
[Win32 compatibility](docs/COMPAT32.md). Verify the exact game before staging.
Use `tools/hf1.py`, the `ports/` build and the configured `mafia-re-x64` lab.
The retail ASI instructions below apply to 1.2 and 1.0. Use the x64
[LoadRemover](mods/examples/load_remover/README.md) and
[FPS Unlock](mods/examples/fps_unlock/x64.md) examples for native SDK clients.
A profile or save number in a test receipt belongs to that lab.

**Client setup and complete instructions:** this file exceeds Codex's default 32 KiB instruction limit. Read the
whole file from disk even if its injected copy ends mid-sentence; the later rules still apply. See
`docs/AGENT_SETUP.md` for Codex's MCP configuration, the terminal fallback and Claude-specific hooks. `.mcp.json`
alone does not configure the `mafia` server in Codex.

## Rules

- **Follow an instruction; do not invent a workflow.** Before acting, find the applicable rule in this guide,
  the referenced project documentation or the owner's explicit instructions in the current conversation. If no
  applicable instruction is found, or its meaning is unclear, ask the owner BEFORE taking that action. Explain
  the missing or ambiguous decision and your proposed action. An agent's habits, a client default or a presumed
  "best practice" are not the owner's agreement. Existing explicit authorization remains valid within its scope;
  do not ask again for the same authorized action. The owner's explicit instructions override project defaults.
- **Git: work on `main`.** Do not create or switch to another branch or worktree without the owner's explicit
  authorization. A request to commit/push this project's work means `main` unless the owner names another target;
  publishing only a feature branch does not fulfill that request. Verify the destination remote, branch and
  included changes before pushing; use a normal fast-forward push. Ask before a history rewrite or any different
  publication workflow. Pushing still needs the authorization required below; this default alone grants none.
- **Before every file write**, re-read the target and verify it has not changed since the version used for the edit
  (a hash comparison and an exact patch context); preserve unrelated work. Keep documentation current and make
  periodic backups before broad changes. Edit code with the editor's own tool (`apply_patch` in Codex) or this
  repository's `tools/replace.py`, not shell string literals.
- **Only the game folders in `mml.config.json`** (the user's own file, not in the repository): `game_dir`, the one
  in use, and `labs`, one folder a build (`{"1.2": ..., "1.0": ...}`). Never search the disk for other installs; a
  build with no lab listed: ask the user for its folder. `players` lists copies of testers' own games (their mods,
  textures, wrappers; `what` says whose and what, `stale` the old copies not to use): a player's report is
  reproduced there (`game_launch {"game": "<its dir>"}`), not in the labs. **Both labs run at the same time**: every MCP tool that
  touches a game takes `game` (`"1.2"`, `"1.0"`), so work for both builds is tested in both at once
  (`game_launch {"game": "1.2", ...}` beside `{"game": "1.0", ...}`); `game_dir` is only the default.
  `python tools/lab.py use 1.0` changes that default (then `mode loader` if `status` says so); put `game_dir` back
  where it was when the work is done.
- **The user's own game is no reason to wait**: the loader gives the game's one-at-a-time mutex to each folder, so a
  lab's game starts beside a game the user plays from another folder (with or without the loader). Only a second
  game of the same folder is refused, as the game refuses it. **Owner clarification (2026-11-08): a request to
  develop or fix a game copy authorizes its necessary close/install/restart cycles without another confirmation,
  including the configured player's copy being worked on. Assume the owner is waiting for the work, not playing
  that copy, unless they explicitly say otherwise.** Check the exact folder and current PID first. Never close
  an unrelated game. `game_status` lists every lab's game. The labs' saves are the agent's to use (the user keeps a backup; 1.2's and
  1.0's saves are the same format: one save may be copied to test both labs).
- **Standing permission for the owner's game (2026-11-22).** Install local project updates into the owner's
  configured game copy (currently Mafia10Fixes) without asking for confirmation, including while it is running.
  Use hot reload when supported. Check the folder and PID, back up the replaced files and verify the loaded
  version. Deploy the checked build as part of the fix unless the owner explicitly tells you to hold it.
- **Builds: what the work is for says where it is tested.** The loader, the SDK (`mml.h`, `game_build.h`,
  `game.h`), the MCP server and every shipped mod (`mods/core`, `mods/examples`) are for both builds, 1.2 and 1.0;
  a mod is for the builds its `mod.json` names in `"builds"` (absent: both). Work for both builds is seen working in
  both labs before it is called done: not every small step, but at the end of a block of work (a roadmap item, a
  feature, before a commit), and at once where 1.0's code differs (another address, layout or function: read in
  both builds' code, `docs/VERSIONS.md`). Work for one build stays in that build's lab: no switching, no testing
  in the other. "Not checked in 1.0" is not an end state for work for both builds: it is the next step.
- **The lab may be shared** with other projects (mafia-ragdoll's developer host is the game's `IJoy.dll` there).
  `python tools/lab.py status` tells which mode it is in; `mode loader` / `mode ragdoll` switch, keeping what they
  take out in `<game>\mml_lab\` and the saves in `<game>-backup\savegame-<date>`. Never delete another project's
  files; put the lab back in the mode the user uses when you are done.
- **The game may be driven by agents, from inside**: launch and close it (`game_launch`, `game_close`, by its exact
  pid), query and change its state through the bridge. Never send the user's real mouse or keyboard input.
- **Keep test games windowed and in the background (owner preference, 2027-01-01).** For agent launches
  use `background: true` and `fullscreen: false`. Keep the user's active window in front throughout startup
  and play. Use the managed launch route when a distribution launcher might take focus or open fullscreen.
  Do not run interactive desktop timing tests or directly launch a game that activates its window unless
  the owner explicitly requests that behavior. Preserve the player's saved display settings.
- **Driving measurements show live telemetry in the game window.** The owner watches the game directly.
  On every live Fair Play test, show the owner's 80.090697 s ghost. Keep it hidden during the run-up
  and start it on the timing line when the tested car crosses that line. Verify the shared start tick
  and four animated wheels in the receipt. Use the verified manual reference described in `docs/RACE_STEERING.md`.
  Record a video only when the owner requests one. Run GPU search and capture at separate times.
  For a requested video, show one MP4 of the winning run with the compared runs playing on the same
  clock as ghosts. Use `bolt_fleet.py --ghost` for full-route historical witnesses.
  Record the fleet at native 1920×1080. Use `--future-path` to show four wheel trajectories ahead of the winner
  and the surveyed asphalt edges. For first-drive cold plans, use `--planned-request` with the calibrated scene
  so that the lines and telemetry are drawn in the game before capture. Color the wheel paths by control priority, handbrake, brake, clutch, throttle,
  then grey when no pedal is pressed.
  Reuse `tests/game/record_asphalt_sector.py` for the
  countryside sector and write to `build/sector-measurement.mp4`. Verify the new file before replacing the old
  one. Use the full surveyed route for the main fleet video and keep shorter diagnostic clips separate.
  Show steering direction and measured front-wheel angle alongside the steering command in driving telemetry.
  For a fleet video, use the game's standard behind-car chase camera on the verified winning car.
  Use that same car for all displayed telemetry. Show every control the driver can use in the test,
  including throttle, service brake, steering, clutch pedal, applied handbrake force, and commanded and engaged
  gear. Put engine RPM beside speed. Display an available control even when it stays inactive.
  Use bars for pedal levels and applied handbrake force. Include and verify the followed car's audio.
  Use the native secondary slots for new Bolt sports searches and validation. Preserve the captured input mode
  when replaying an existing measurement, and record it in the receipt and the offline scene.
  Confirm the followed car wins the recorded drive before
  replacing the current video. Keep intermediate frames temporary and link the single video in the handoff.
- **Never commit game files, extracted assets, dumps or decompiles.** `re/` and `*.dmp` are ignored.
- **Correct over quick**: use the engine's own functions and hook points, verify every address in the disassembly,
  say plainly what is a compromise.
- **Rust is required for telemetry and racing computation.** Extend `tools/race_rust` for new or reworked
  trajectory search, physics rollouts, live feedback, and per-frame processing when the engine ABI permits it.
  Python may orchestrate and report. C++ may bridge verified native hooks and game calls. Keep existing
  compatibility paths scoped to their original modes. Do not ship or promote a slower fallback for a Rust mode.
  A new hot path requires observable native correctness and a timing comparison on the same workload.
  If the Rust route is blocked, report the exact blocker before substituting another implementation.
- **Racing improvements apply across cars and routes.** Derive search decisions from surveyed geometry,
  calibrated vehicle behavior and measured state. Keep car names, gate numbers, stations and lap times in
  experiments and receipts. Validate racing and autopilot changes on all three asphalt fixtures: Countryside,
  Forest and Fair Play. Run each live before calling shared behavior qualified, and report each result or
  blocker separately. Reuse the registered route labs. Keep the Forest 32-second pre-bridge split informational.
- **Never tune the autopilot for a single corner, route or car.** A local failure may reproduce a defect or
  serve as a regression for a shared mechanism. Production fixes must derive their decisions from geometry,
  physics and measured state for any applicable car and route. Do not select fixes by fixture identity, gate
  number, world coordinates, station ranges or per-fixture tuning values. Keep the physical corridor, releases,
  scored gates, baseline, metrics and acceptance criteria fixed when comparing algorithms. Require full-route
  results on all asphalt fixtures and evidence from more than one car before qualifying shared racing behavior.
- **Recompute the Fair Play standing run-up.** Do not warm-start search from an existing run-up or resume
  the simulated approach from a checkpoint. Evaluate each trial from its measured release. Re-enable reuse
  only after a fresh run-up from a general optimizer improvement crosses the timing line faster than
  the owner's from a matched release in the native game, with a clean, usable continuation through
  the first section. Rank run-ups by crossing speed. Run-up elapsed time is diagnostic only.
  Use the owner's driving data as a comparison.
- **Replan the continuation when reducing or moving braking.** Never run a brake-removal, brake-reduction
  or later-braking probe with the old downstream line or action sequence. This includes probes that
  remove braking indirectly by raising a target speed or forcing throttle. Generate the new approach,
  apexes, exit line and control sequence together through the affected linked corners. Compare from
  the same measured entry state, through the exit and over the full route before promoting a winner.
  A loss caused by chasing the old line cannot justify retaining a brake or establish that it saves time.
- **Reusable mechanisms belong in the shared MafiaModLoader SDK** (owner decision, 2026-12-22).
  Give any mod a documented, capability-checked interface. Keep hooks, private engine layouts, thread
  affinity, resource lifetime and safety limits in the host and build adapters. Keep individual policies,
  presets and presentation choices in independently selectable mods or settings. Preserve working defaults
  with no consumer. Allow independent consumers to coexist and release requests on unload, reload and fault.
  Keep the ABI append-only and the C, C++ and Rust interfaces usable. Advertise only working capabilities
  on each build. Compare performance-sensitive changes on the same workload against the previous build.
  Keep loading, frame pacing and graphics independently usable. Never require a particular mod to enable
  another mod's access to a shared mechanism.
- **Renderer features are SDK services**: put shared mechanisms and owner-scoped lifecycle in the host/SDK,
  artistic presets and settings in small mods. Do not couple host code to an example's id or config. For fog,
  weather and water/atmosphere integration read `docs/ATMOSPHERE_SDK.md` first; extend the shared contract and
  test C/C++/Rust callers, unload/fault restoration and both game builds.
- **Maintain diagnostics independently (owner decision, 2026-12-23).** Investigate, improve and fix this
  repository's diagnostics, validation tools and tests without asking for confirmation. This includes defects
  introduced during the current task. When a result conflicts with the game or other evidence, find the cause
  in the relevant code and primary evidence (`kb_function`, `tap`, disassembly or the original input).
  Tell the user what was wrong, fix the cause, add a regression test and rerun the affected checks. Preserve
  the checks that catch real failures. Record the evidence in the journal and relevant notes. Track any
  unresolved defects under "Known gaps" in `docs/ROADMAP.md`. The usual scope and publication rules still apply.
- **Language**: everything in the repository is English. Talk to the user in the language they use.
- **Ask the user before**: pushing, publishing, opening PRs, anything outside the game folder and this repository.

## The loop

```bat
cmake --preset x86                       :: once
cmake --build --preset x86-release       :: the loader (build/x86/out/MafiaModLoader.asi) and the mods (build/x86/out/mml/mods/<id>/)
python tests/run_tests.py                :: offline regression; require its actual exit code and final result
cargo build --release --manifest-path mcp/Cargo.toml   :: the MCP server
python tests/mcp_smoke.py                :: the MCP server against the stand-in game
python tools/lab.py mode loader          :: the lab gets the loader (first time: python tools/deps.py)
python tests/game/run.py --profile 1.2=4 --profile 1.0=Run   :: the tests in the real game, both labs at once
```

Then, through MCP (`.mcp.json` registers the server as `mafia`): `game_launch` → `game_status` → `call` /
`mem_read` → edit a mod → build → `deploy` (copies and reloads the mods in the running game) → `call` again →
`log_tail`. The loader itself (`MafiaModLoader.asi`) changes only with the game closed (`game_close`, `deploy`,
`game_launch`).

**Into the game in seconds** (both builds; in the background by default: the game's window is not activated and
comes up under the others, the user keeps working in front): `game_launch {"profile": 4, "go": "freeride", "police": 0}` (or `"go": "menu"`) skips
the logos and takes the game through its own menus; it returns once the player exists. `"police": 0` is the freeride
menu's slider: a city without patrols (the player starts with a Thompson in his hands, and patrols shoot at that).
The other freerides (`"kind": "city-night"`, `"countryside"`... with `"place": "Hoboken"`: the game has no time of day,
night is a kind), a chapter of the story (`"go": "load", "save": "Old Prison"` or its number), `"new"`, `"extreme"`.
`"resolution": [2560, 1080]` runs the game at another size than Setup.exe's (whose choice is the registry's, one for
every game on the machine: left as it is), so each lab can be tried at a wide screen while the player keeps his; `"fullscreen": true` (or false) and `"adapter": 2`
(Direct3D's ordinal: another monitor; DXVK orders its adapters otherwise) the same for Setup's Fullscreen.
The same from a terminal: `python tools/start.py freeride --profile 4 --police 0`. Other menus: `call menu.state`,
`call menu.command {command}`, `call menu.value {id, value}`.
**Eyes and hands**: `screenshot` returns the game's own frame as a picture (`call camera.game {"follow": car}` first:
the game's own camera behind any car, a driven one watched as the player sees his own; `call camera.set {"eye", "at",
"ms"}`: from any place; the window may be hidden or behind others); `input` plays a timed sequence inside the game: the game's actions by name, whatever they are bound to
(`{"action": "Forwards", "ms": 2000}`, `"Accelerate"`, `"Fire"`, `"Action"`), an exact turn on foot
(`{"turn": 90}`), keys for the menus (`{"key": "Esc"}`), the menus' mouse (`{"click": [x, y]}`, `{"wheel": -3}`);
`"screenshot": true` shows the result. `call menu.click {"id": 102}` clicks a menu's control by its id (safer than
coordinates), `call input.text {"text": "Tommy"}` types. **In the world**: `spawn {"car": "Bolt-Thrower"}` or
`{"human": "Paulie", "in": "car"}` makes a car or a person of any model (the game's own functions), `teleport {actor,
to}` moves one, `give {actor, item: "Thompson 1928"}` arms by name (`call world.cars`, `world.items` list the names;
`world.seat`, `world.remove`). **Orders for people** (spawn's, the missions' NPCs: the game's AI does it): `call
human.go {actor, to, run}`, `human.follow {actor, target}`, `human.attack`, `human.flee {actor, from}`, `human.enter
{actor, car, seat}`, `human.drive {actor, car, to}` (the game's own drive by the road network; a car facing away is
backed round first, `speed` caps it), `human.stop`, any
`human.order {actor, code}` of the people's `enemy_*` commands (docs/SCRIPTS.md "Orders"); `wait {"types":
"ORDER_ENDED"}` tells the outcome (`arrived`, `seated`; `retries` gives an order again when it ended short);
`world.road {at}` is the road network's nearest node, `world.web {at, radius}` the pedestrians' web (check.bin). **Ask the world**: `call world.ray {"from": "camera"}` (what the crosshair looks at),
`world.ground {"at"}`, `world.water {"at"}`, `world.near {"radius"}`, `world.shapes` (the game's own collision tests and grids), `world.materials` (the surfaces' names).
**The game's state**: `call state.money {"set": 500}` (the freeride's money, the HUD shows it), `human.health
{"set"}`, `human.items`, `human.ammo {"slot", "loaded", "reserve"}`, `human.take {"item"}`, `human.invulnerable {"on"}` (the game's harm not run for him), `hud.game {"show"}` (the game's HUD hidden), a mod's own items `items.define {"name", "label", "like"}`, `stats.state`, `profile.progress`. **People**:
`humans.list`, `human.skeleton {actor}`, `human.pose {actor, bones, ms}`, `human.anim {actor, play | stop | replace}`, `human.anim_state`, `human.get_up {actor, blend_ms}`, `human.anims {query}`. **The scene's lights**: `lights.list`,
`light.set {light, color, power}`. **Props** (models that are not actors): `prop.create {"model": "2bbat1", "parent":
"player", "bone": "back3"}` or `{"model", "at": [x, y, z]}`, `prop.place`, `prop.attach`, `props.list`, `prop.anim
{prop, "play": "walk1", "loop"}`, `prop.physics {prop, mass}` (it falls when pushed: `prop.push {prop, impulse}`). **Sound**: `sound.play {"file": "menuopen.wav"}` (2D), `{"file":
"th_1.wav", "on": "car", "loop": true}` (3D on a car), `sound.set {sound, volume, pitch}`, `music.play {"file": "13 -
Game Over.ogg"}`, `music.game {"on": false}`; nobody hears them: check `sounds.list` (`playing`, `ms`). **Control**: `input.capture {"action": "Accelerate"}`
(the game reads 0), `player.lock {"on": true}`, `vehicle.body {"car"}` (a car or an airplane), `vehicle.move {"car", "velocity", "turn", "ms"}`, `control.state`. **Interaction**: `use.add {"label": "Fish here"}` (at the
player), `zone.add {"at", "radius", "who"}`, `timer.add {"ms"}`, then `wait {"types": "USED,ZONE_ENTERED,TIMER"}`.
**The HUD**: `hud.marker {"on": "car", "label": "Taxi", "compass": true}` (on the screen, at its edge when off it, the
compass pointing; `"at"` a place), `hud.console {"text"}`, `hud.help {"text"}`, `draw.picture {"file": "2sight.bmp",
"alpha": "2sight+.bmp"}` (the game's `maps\` or a mod's `files\Maps\`), `hud.list`. **Saves**: `save.state`,
`save.put {"key", "value"}` (written beside the game's next save; `"scope": "profile"` at once), `save.get`; `wait
{"types": "GAME_LOADED"}`. **Restore points**: `restore {"save": "before"}` keeps the game as it is (the game's own
save, whole: every actor, the mission's programs, the mods' state; in `mml\restore`, the profile's saves untouched),
`restore {"load": "before"}` puts it back by the game's own load and returns once loaded: an experiment repeated
from the same moment. Never call SaveGameSave by hand: its `quick` 0 (the scripts' AUTOSAVEGAME) keeps only the
temporary actors, the save that once loaded into a Game Over; `restore` saves whole and leaves the game's slots alone.
`script {code, act, flt, owner}` runs a
program on the game's own script machine (the missions' language: teleport, spawn copies, weapons, deaths, cars,
weather, traffic, camera; docs/SCRIPTS.md has the recipes), `script_commands {query}` tells a command's arguments. It returns the
player's state when the last step has ended. `call input.actions` lists every action and its binding.
**Finding a method**: `commands_list {"query": "world."}` lists the host's methods with their params, their result
and the thread that answers them (and the mods' commands with their help); docs/PROTOCOL.md is where they are
written, and `host/methods.inc` is made from it (`python tools/gen_methods.py`: a new bridge method gets its row in
PROTOCOL.md and the tool run, or the tests fail).
**Watch any function** with `tap` (`"5409D0 n=4 ptr=1:32"`, let the game do the thing, `"show 0"`): the fastest way
to learn what the game does. **Wait for what happens** with `wait {"types": "MISSION_LOADED"}` (or `HUMAN_HIT` with
`"filter": {"killed": true}`, `SCRIPT_ENDED`, `MOD_FAULTED`...; `call events.since` lists what came) instead of
sleeping. **Where the time goes**: `profile {seconds}` (each mod's cost by site, the game thread sampled: its functions' self,
calls out and total, the loader's named by its PDB). **Is B faster than A**: `bench {a, b}` (each a list of calls;
they take turns in one run: B less A with a 95 % interval; without `b` the measure's own noise), in a standard
scene alike in both builds (`scene {"name": "near" | "far" | "night" | "crowd", "profile"}`: a street, the whole city
from 120 m up, the night street, 48 people walking; the game started without police, traffic or pedestrians when
needed; measure with one lab running); `render.set {"whole_city": true}` draws the whole city (every block, no
occluders, no LOD distance, far plane 5000 m), `render.set {"batch": true}` draws the static objects in batches (the
whole city 40 to 23 ms); `call state.time
{"scale": 0}` holds the world still while it is drawn; `call prof.counters` counts the device's calls a frame
(`prof.frames`). A server just built: `python tools/mcp_call.py <tool> '<json>'`.
**Who writes a field**: `watch {"set": "0x..."}`, let the game run, `watch {"show": id}` (the code named, its
callers, the values). **Try a hypothesis in one call**: `call native.call {"at": "0x60FB40", "conv": "thiscall", "this": "0x6D8714",
"args": [1403], "ret": "str"}` (the game's text 1403: "Game Over"); the reply's `stack` says whether the convention
and the count of arguments were right.
**Writing a mod**: `python tools/new_mod.py <id>` (`--rust`: in Rust, once `rustup target add i686-pc-windows-msvc`), then `docs/MODDING.md` (the whole way; `mods/examples/telemetry`
is a complete one). The host gives a mod the frame's drawing (text, lines, rectangles in the game's fonts), the
keys and the game's actions, hotkeys, the car by name, the mission as events, a data folder and settings, and the
game's own menus extended (an item in the pause menu, a page of its own made of the game's real controls): a mod
needs no thread, window or Windows hook of its own. Try things without a mod: `call draw.text {"x": 400, "y": 100,
"text": "hello", "size": 30, "ms": 10000}`, `call car`, `call config.set {"mod", "key", "value"}` (or a page in the game's Options > Mods from `mod.json`'s `"settings"`),
`call menu.item {"menu": "gamemenu", "after": 108, "text": "Hello"}` (then `Esc` and `call menu.state`).

## Knowing the game

**Ask the knowledge base first** (`knowledge/README.md`): `kb_search` finds functions of Game.exe and LS3DF.dll
(1.2) by name, class, signature or a string they use, our own names and the notes; `kb_function` gives one function's
facts, callers, callees and its decompiled code (read from a reverse folder of full decompiles, `reverse_dir` in
`mml.config.json`; never committed). **Both builds' code in Ghidra** (`knowledge/README.md` "Ghidra"): `ghidra_read`
`{"op": "decompile" | "asm" | "function" | "callers" | "callees" | "xrefs" | "vtable" | "twin", "at", "build": "1.0"}`
(1.2 by default; both builds at once), `ghidra_find` (`"imm"`: who reads or writes a field's offset, `"string"`,
`"find"` a pointer or bytes, `"functions"` by name), `ghidra_write` (`"rename"`, `"comment"`, `"proto"`: saved into
the project and into `knowledge/` at once; `"forget"` takes ours back). The projects are made by `python tools/deps.py
ghidra` then `python tools/ghidra_cli.py setup` (about 12 minutes, once) and carry the knowledge base's names (1.0's
through the twins) and the decompile's prototypes: the place for cross-references and for 1.0's code.
**After a crash, `crash_triage` first**. The summary shows the failure site, the named stack, the mission,
loaded mods and recent event types. Request `{"details": true}` when the task needs the raw log, taps, event
payloads or registers. `crash_inspect` opens a dump on its own. `crash_triage` and
`where` name the functions they show. **An object by its
structure**: `inspect {"at": "player"}` (or `"car.vehicle"`, `"game.camera"`, `"player.inventory"`, an address) tells
its class by its vtable and gives every field named, typed and valued for the build running, pointers named and
followed (`depth`), `gaps` the dwords no field covers yet; `inspect {"as": "C_human"}` a layout with both builds'
offsets and no game (knowledge/structs: the SDK's fields, the classes read from both builds' constructors, st0rm94's
1.0 fields carried to 1.2 through the paired code; `tools/kb_structs.py` makes them again). Then check in the
running game (`mem_read`, `call`), and write what you learned back: `knowledge/<module>/names.csv`,
`knowledge/notes/`, addresses code uses in `game_build.h`. **Others have reversed much of the game** (multiplayer
mods for 1.2, a 1.0 reverse with 114 class documents, LS3D's interfaces): their names are in the knowledge base
(`external.csv`, st0rm94's; `external.local.csv`, the rest, made on this machine from their clones and never
committed: their terms forbid it), the functions' strings in `strings.local.csv` (`tools/kb_strings.py`, from this
machine's own game: the game's text is never committed), the scripts' commands in `knowledge/game.exe/script_commands.csv`, and
`knowledge/notes/external.md` says where to read what, by topic (`re/ext/<project>/...`): read there before
reversing a system anew.

## Map

| Path | What |
|---|---|
| `host/` | `MafiaModLoader.asi`: the never-unloaded host: game hooks → events (the mission's too), hook chains, mods, bridge, crash dumps, `tap`, the start (`start.cpp`: logos, profile, menus), input (`input.cpp`: actions, keys, the mods' keys and hotkeys), screenshots (`screenshot.cpp`), drawing (`draw.cpp`: the game's own 2D drawing for mods and `draw.*`), the game's menus extended (`menus.cpp`: items and pages for mods, `menu.item`, `menu.page`; 1.0's screens: `menus10.cpp`), a mod's data folder and settings (`config.cpp`), the game's script machine for agents and mods (`script.cpp`: `script.run`, `script_run`), the world (`world.cpp`: actors made new, moved, seated, armed; the car list and the items), the other parts' logs read into mml.log as they grow (`gather.cpp`: DXVK's, NGX's, LS3D's log.txt, other ASI mods' `*.log`; a player sends mml.log alone), Setup's full screen made a borderless window while a mod has `"gfx": true` (`fullscreen.cpp`: the bridge's showing needs a window), the frame's drawing as events (`render.cpp`: `I3D_driver::Render`, stage 1, Present; `render.state`), the graphics bridge (`gfx.cpp`: Direct3D 11 passes of mods over the frame; `gfx.state`; on DXVK's Direct3D 9 the textures copied on its Vulkan queue: `gfx_vk.cpp`; each pixel's motion for the passes, the moving objects drawn again: `motion.cpp`, `gfx_motion`), the scene drawn again from mods' cameras (`view.cpp`: reflections, mirrors, a headset's eyes; `view.state`, `view.show`), the game's own geometry hidden, surveyed and captured by its textures' names (`geom.cpp`: `geom.survey`, `geom.hide`, `geom.capture`), the frame measured (`prof.cpp`: each mod's time by site, each frame's record, the game thread sampled; `prof.state`, `prof.frames`, `prof.mark`, `prof.sample`, MCP `profile`, `bench`; the device's calls counted and the GPU's time: `d3dstats.cpp`, `prof.counters`; the game's vertex and index buffers renamed, its locks never waiting for the GPU: `vbrename.cpp`, `vb.state`, `vb.check`), what happened kept for agents (`events.cpp`: `events.since`, MCP `wait`) and as events (`happen.cpp`: shots, explosions, deaths, vehicles), any game function called (`native.call`, `native.cpp`), hardware watchpoints (`watch.cpp`), a thread's calls read from its stack (`stack.cpp`: the sampler's and the crash report's), people, skeletons and poses (`humans.cpp`), orders for people (`orders.cpp`: a person's own program given the people's commands, `human.order`, `human.go`...), the frame's camera (in `view.cpp`: `camera_override`, `camera.set`), questions to the world (`collide.cpp`: rays, sweeps, shapes, the surfaces' names), the game's state (`state.cpp`: money, health, inventory, a person kept from harm), the scene's lights (`lights.cpp`), the car exhaust, particles and weather (`effects.cpp`), props: models that are not actors (`props.cpp`), sound and music (`sound.cpp`), the game's videos played with FFmpeg (`video.cpp`: the logos and the intro in 32-bit colour, any format FFmpeg reads, a mod's `files/logo1.mp4` over the game's; `video.state`, `video.find`, `video.play`, `video.skip`; FFmpeg built from source by `third_party/ffmpeg/build.py` into `mml/ffmpeg`), interaction (`interact.cpp`: zones, use-points in the game's own Action menu, timers), the HUD (`hud.cpp`: pictures by the game's texture loader, its console and help lines, markers on the screen, the radar and the compass, the game's own HUD hidden), a mod's state in the game's saves (`saves.cpp`), a mod's own items in the game's table (`items.cpp`), the statistics and the profile's progress (`stats.cpp`), people's animations, getting up and the pedestrians' hits (`anims.cpp`), control handed to mods (`control.cpp`: the player locked, a car's physics replaced, the game's airplane flown, `vehicle.move`; keys and actions captured in `input.cpp`), the methods' help (`methods.inc`, made from docs/PROTOCOL.md), a mod's own files in the game (`files.cpp`: the game's `dtaOpen` answered from the mods' `files\`; `files.list`, `files.which`, `files.read`), the game's files and models (`models.cpp`: the archives' names, a model frame's file, `.4ds` read; `files.game`, `model.file`, `model.info`), the meshes the game draws (`meshes.cpp`: the scenery around a box, an actor's parts posed; `scene.focus`, `scene.pieces`, `actor.meshes`), shaders on the game's own drawing (`shaders.cpp`: a mod's Direct3D 9 shaders on the draws a rule picks; `shader.add` with HLSL, `shader.survey`; the contract `sdk/include/mml/shaders/game.hlsli`, the game's picture `reference.hlsl`), the sun's shadow map and the game's lights near a draw (`shadows.cpp`: `shader.shadows`; the map also in the graphics passes, t2), the mods' settings in the game's Options > Mods (`panel.cpp`: pages made from the manifests' `settings`; `panel.state`, `panel.open`), the loader's own settings there (`settings.cpp`: Rendering: the batches, the buffers renamed, the whole city; `config.get {"mod": "loader"}`), the size actors are drawn at (`scale.cpp`: a model frame scaled for the world's Render alone, its physics its own; `actor.scale`, `actors.scaled`), the x87 at 53 bits around every call into a mod, the game's own 24 given back (`fpu.cpp`: `fpu.state`), bugs of the game itself fixed always (`fixes.cpp`: 1.2's options written where it reads them, 1.2's Sniper Mode key kept at a profile's load, the controls' key and joystick names the font cannot draw in English; knowledge/notes/game.md "The game's own bugs"), an old ASI mod's writes into Game.exe's or LS3DF's code and
constants without VirtualProtect let through, a page at a time, logged (`asi_compat.cpp`: libMafiaCountrysideMap 2.0) |
| `sdk/include/mml/mml.h` | **the C ABI** every native mod uses (C, C++, Rust, Zig...): read it whole |
| `sdk/include/mml/side.h`, `sidecar/` | a mod's **64-bit half** (`"entry64"`: PhysX 5 and other 64-bit-only libraries): its ABI, and `mml-sidecar64.exe` that runs the halves beside the game (the `x64` preset; the loader's side: `host/sidecar.cpp`); the halves share channels and Direct3D 12 textures (`channel_open`, `gfx_shared_texture`; docs/MODDING.md "64-bit halves") |
| `sdk/rust/mml/` | **the Rust crate**: `sys` (all of mml.h, made by `tools/rust_sys` with bindgen), a safe layer over the whole host table (closures, panics as faults; by area: `gfx.rs`, `people.rs`, `world.rs`, `media.rs`, `control.rs`, `data.rs`), `mml::game` (the C++ game headers in Rust: `game/tables.rs` made by `tools/gen_rust_game.py`), the feature `windows` (typed Direct3D 11 and 9), `mml::entry!`; `sdk/rust/mml-build` (a mod's HLSL in its build.rs); docs/MODDING.md "Mods in Rust" |
| `sdk/include/mml/game/` | what code uses: `game_build.h` (every address, per build, `game::Detect`), `game.h` (layouts, calls: actors, frames, the player's car `game::Car` with its rigid body and wheels, a car's state, the mission's name), `mathx.h`, `racing.h` (the race of mission 6: C_racing, its circuit's gates, the racers, per build) |
| `knowledge/` | the knowledge base: every function of the 1.2 game (from MafiaReverse), our names (1.0's: `names_10.csv`), annotations, notes (`tools/kb_import.py`), the structures of both builds (`structs/`, `tools/kb_structs.py`; MCP `inspect`); the source of the Ghidra projects in `re/ghidra/` (MCP `ghidra_*`) |
| `mods/fusion_fix/` | ThirteenAG's Mafia Fusion Fix as a mod of the loader (both builds; off by default): its modules as written against `ff.h` (patterns at run time, `code_patch`, `hook_mid`, `hook`), its ini as live settings; `fusion_fix.status`; `tools/check_sites.py` lists what its patterns find in the labs' files |
| `mods/core/` | the core mod: the game's live state as commands (`game`, `player`, `car`, `car.save`, `car.restore`, `humans`, `actors`, `frame`, `frames.find`) |
| `mods/examples/` | `telemetry` (C++: the mod kit's complete example: an overlay, a hotkey, the car, saved files, settings), `hello_c` (plain C, the smallest), `fps_unlock` (code patched and put back, a game function fixed by a hook: the frame rate freed), `boxes` (a heavy mod: Jolt Physics from `tools/deps.py`, its own HLSL compiled by the build, a Direct3D 11 device, a clean hot reload), `depth_pulse` and `hud_panel` (graphics passes), `sun_shafts` (god rays from the sun's shadow map; its settings on the game's Options > Mods page), `rear_mirror` (scene views: mirrors, reflections, a headset's eyes), `river_water` (the game's water hidden and drawn anew), `puppet` (poses), `tally` (events), `orbit_cam` (the camera), `probe` (questions to the world), `bounty` (the game's state), `dusk` (the scene's lights), `exhaust_fx`, `wind`, `storm` (the effects), `props_demo` (props), `engine_note` (sound), `hover` (control), `debug_views` (what the game does, drawn where it does it, for mission and mod authors: six views in one mod, a file and a settings tab each, a key each: `routes` F6, the route each person (`ai_path::Tick`) and each mission car (`C_driver::Tick`; the traffic's off) follows, where it is sent now and its way; `triggers` F7, the mission scripts' detectors, areas and the distances they test (GETACTORSDIST); `race` F8, the race of mission 6 painted on the world as a graphics pass, its layouts per build in `racing.h`, and in the race the walls nothing draws (material 33, a graphics pass: walls.cpp); `collision` Shift+F9, the world's whole collision as solids (static by surface with the surfaces' names, the moving objects'), a graphics pass with a depth buffer of its own, an ambient occlusion and outlines; `web` Shift+F6, the pedestrians' web (check.bin); `names` Shift+F8, the actors' names and kinds: the last three after pet1kk's developer tools, PR 2), `bounce` (everything near the player pulsing in size to a beat: actor_scale), `devtools` (the developer's switches: the player kept from harm, endless ammunition, flying, a free camera, the field of view, the HUD hidden; a page in Options > Mods); `hello_side` (a 64-bit half alone), `side_picture` (two halves: a picture drawn by Direct3D 12 in the sidecar, shown by the 32-bit half's pass, the frame's round trip measured), `physx_crates` (two halves: crates stepped by PhysX 5 in the sidecar on the game's own static collision, pushed by people and cars, shown as props in the same frame), `flow_smoke` (two halves: NVIDIA Flow 2's smoke and fire simulated and ray-marched on the GPU through Vulkan in the sidecar over the same frame's colour and depth, pushed by people and cars: `emit`, `move`, `tune`, F5 moves the fire where the crosshair looks, F10), `dlss_nr` (two halves: NVIDIA's DLSS 5 Neural
Rendering over the game's frame, NGX through Vulkan in the sidecar; a GeForce RTX 50 only, NVIDIA's DLL checks the GPU;
`nvngx_dlssnr.dll` beside its mod.json, `tools/deps.py ngx` pins it; its settings in Options > Mods, F12,
`dlss_nr.state`; docs/MODDING.md "64-bit halves"); every example is off by default (`mod.load`; only `core` is on); `hello_rust` (Rust, through `sdk/rust/mml`), `depth_pulse_rs` (a graphics pass in Rust: the `windows` crate's Direct3D 11, its HLSL through mml-build) |
| `mcp/` | the MCP server (Rust, `rmcp`): bridge client, game process, crash dumps, deploy, the knowledge base (`kb.rs`), screenshots (`shot.rs`) |
| `tests/` | `harness/` (the stand-in game), `mods/` (test mods: `hook_a`, `hook_b`, `kit`, `kit_rs` in Rust), `run_tests.py`, `mcp_smoke.py`, `game/` (tests in the real game: `run.py`, `mml_game.py`, `test_*.py`) |
| `docs/SCRIPTS.md` | the game's script machine: the language, the registers, tested recipes |
| `tools/` | `lab.py` (the lab's modes, install: the loader, the mods with the lab's own `enabled` kept, our dxwrapper), `pack.py` (a player's archive: the loader, a pack's mods and what they need, its README from `tools/pack/`), `deps.py` (pinned downloads), `check_builds.py` (the address tables against the game's files), `kb_import.py` (the knowledge base from MafiaReverse), `kb_external.py` (other projects' names, checked), `kb_demo.py` (the Mafia demo's own LS3D names, from its LS3D.dll's CodeView publics, found in both builds' LS3DF: kept on this machine), `kb_structs.py` (the structures: classes, fields, vtables of both builds), `start.py` (launch into a profile and the freeride), `new_mod.py` (a new mod: its folder, manifest, settings, CMake line; `--rust` one in Rust), `rust_sys` (sdk/rust/mml/src/sys.rs from mml.h), `gen_rust_game.py` (the Rust crate's game tables from game_build.h, racing.h, game.h), `ghidra_cli.py` (both builds' Ghidra projects: `setup`, every op from a terminal; its server `ghidra_server.py`, the names it is given `ghidra_names.py`), `replace.py` (exact text edits), `gen_methods.py` (`host/methods.inc` from docs/PROTOCOL.md), `mcp_call.py` (a tool of the MCP server just built, from a terminal) |
| `third_party/` | MinHook, nlohmann/json (vendored); `flow/premake5.lua` (NVIDIA Flow's own build under the newest premake); `dxwrapper/` (`patch.py`: dxwrapper built from its sources by the x86 preset, its hooks safe on threads without TLS; `dxwrapper.ini`, the game's settings: Direct3D 8 on 9Ex); `_deps/` (downloaded: Ultimate ASI Loader, dxwrapper, Jolt Physics, PhysX 5, CUDA's build parts and NVIDIA Flow 2 for the 64-bit halves: the build fetches what it builds) |

## Facts that cost time to find

- **1.0's menus have no command handler**: each screen's Tick switches on the id the base `gui_menu_tick` returns.
  The loader's `menu.command` there is that tick's answer at the screen's next frame, so what it did shows in the
  next `menu.state`, not in its own reply. Screens are built from one table (`tables\menu.def`, `menu.def {name}`)
  and named by their vtables; the kinds have other tags (`docs/VERSIONS.md`).
- **Scripts: the player in a car is the car's child** (his frame is in its space): a teleport moves the car.
  `findnearactor` and `weather_setparam` take bare keywords (`Car`, `ON`), not quoted ones: quoted, they find or set
  nothing. Programs step in the mission's tick: they wait while the game is paused.
- **The real mouse reaches the game** whenever the game reads it: the user moving theirs during a test moves the
  menus' cursor (a click once missed so). In the background the loader keeps LS3D from clipping or moving the
  user's cursor; whether DirectInput still hands the game the user's moves there was not measured.

- **The intro videos** (Bink) run before the game's frame loop: no frames, so mods load and game-thread commands
  answer only after them (or once they are skipped). `where` shows `binkw32.dll` meanwhile. Bridge-thread methods
  (`ping`, `mem.read`, `log.tail`, `where`) answer at once.
- **An actor's position is in its model's parent's space**: the world in the street, a tram's frame for someone in
  a tram. Read the model frame's world matrix (`+0x10`, translation at `+0x40`) for the world position.
- **`game_build.h` is shared with mafia-ragdoll** (copied from it): after changing a table run
  `python tools/check_builds.py <1.2 Game.exe> <1.2 LS3DF.dll> <1.0 Game.exe> <1.0 LS3DF.dll>` (ALL PASSED), and
  `python tools/gen_rust_game.py` (the Rust crate's copy of the tables: the offline tests fail until it is run;
  the same after a change to game.h's or racing.h's constants). A new member of `MmlHost`: `cargo run --release
  --manifest-path tools/rust_sys/Cargo.toml` (sys.rs), and its safe method in sdk/rust/mml by hand.
- **Edit code with the editor's own tool or `tools/replace.py`**, never through string literals in a shell
  (backslashes get eaten: `\n` in C strings, `\\` in Windows paths). `replace.py` resolves paths from its own
  repository's root: run this repository's copy.
- A mod's callback that faults is unloaded at the next frame; the game goes on (`log_tail` tells which and where).
- **The game's 2D things are drawn in one callback** (0x5BD8D0, LS3D's render calls it with stage 2: the HUD, the
  open menu, the console), in pixels through `IGraph`; the HUD and the menus are laid out in 800x600 units times
  the scale at `hud + 0x40C0`. The loader's drawing for mods hangs there (`host/draw.cpp`,
  `knowledge/notes/interface.md`).
- **The game's menus are objects built from definitions** (`tables\menu\<name>.mnu`, 32-byte records, one factory
  a control kind: 38 kinds, `wind`, `stxt`, `butt`, `item`, `slid`, `pbar`, `chck`, `edit`, `wins`...); a click or
  Enter sends the control's id to the menu's vtable slot 9. `call menu.def {"name": "optionsa"}` shows any of the
  game's own definitions. A control's colour bits (0x100..0x400 of its flags) mean something else in each kind (a
  text's 0x100 is white, a button's red): read the kind's Draw before trusting a flag. In a definition `"end"`
  returns to the topmost window, not one level up; a scrolled list (`wins`) leaves its clip set for what is drawn
  after it (`knowledge/notes/interface.md`).
- **`menu.state`'s `x`, `y` are inside the parent; `screen` is where the control is.** A click at the parent-relative
  place once landed on another button and started a mission: click by id (`menu.click`).
- **A car's speed is `C_Vehicle + 0x59C`, metres a second** (the HUD's number at 0x6C3AF4 is the same in km/h; the
  dial shows mph). TrackMafia's "speed" offset (`car + 0x594`) holds the engine's idle turns in 1.2, not a speed:
  an older tool's offsets are leads, checked before use (`knowledge/notes/game.md`, "Cars").
- **The pause menu does not tick the mission; the main menu does** (its mission `00menu` runs under it): "paused"
  is a frame without the mission's tick while a menu is open.
- **`Action` in a car is three things** (0x594FA0): nothing while the car moves (speed 0.5 and more), the engine
  stopped when it runs, and only then the player gets out. Getting out of a car that was driven: wait for it to
  stop, `Action`, `Action`.
- **The freeride's player holds a Thompson** (two long weapons: `Hide Weapon` has nowhere to put it); a patrol that
  sees it shoots. Start with `"police": 0`.
- **A mouse axis is not in counts**: `Aim X` 1.0 for a frame is 400 counts, several turns of the player. Use
  `turn` (degrees), or values around 0.01 (docs/PROTOCOL.md).
- **Tool calls sent in one message may run at the same time**: a `screenshot` or a `call` beside an `input` is not
  after it (it cost two false "the hotkey did not fire" here). To see what a step did, let one tool do both
  (`input` with `"screenshot": true`; `no_wait` and then `screenshot` with `count` and `every_ms` for a key that
  is still held), or send the second call in the next message.
- **Claude Code's Bash tool turns every doubled backslash into a single one** before bash runs the command (measured
  2026-10-14 with `od -c`: in a quoted here-document, in single quotes, in an echo alike; one before a double quote
  survived). It corrupted files written through `cat <<'EOF'` and `python -` three times, so a hook now refuses any
  Bash command with a doubled backslash (`.claude/settings.json`, `tools/bash_guard.py`): write such text with the
  editor's tool, keep Python with escapes in a `.py` file, use single backslashes or forward slashes in commands.
- **A mod's files reach the game when it next opens them**: every mission's load opens its textures, models and
  sounds again, a menu its pictures at each opening; what the running mission has loaded stays. A texture also has
  presaved copies in the archives (`<name>_1.565`...) that LS3D takes over the picture: the loader hides them for a
  mod's picture (`knowledge/notes/rw_data.md`). `call files.which {"name"}` tells who answers a name.
- **Windows refuses a rename over an open file**, even one opened sharing deletion: delete it, then rename the new
  one into its place (the reader goes on reading the old one). `deploy` replaces files so.
- **`tools/replace.py` takes one OLD/NEW pair per `=== FILE` block**: a second `--- OLD` in the same block is taken
  as text of the first NEW.
- **The city's river** is one plane of 54 triangles at y -9.99 under the whole city, its texture `00TEST01..20.BMP`
  (animated): `call geom.survey` finds such names. A car teleported onto the river drowns Tommy (Game Over: `call
  menu.click {"id": 1000}` retries). A safe place to look at it, both builds: the city freeride (`"kind": "city"`),
  `teleport {"to": [-1598.48, -6.2, -30.8], "dir": [-0.38, 0, -0.92]}`, the embankment by Little Italy's bridge.
- **Every path in the loader is UTF-8** (players keep the game in `C:\Игры\Mafia`): files through `host/paths.cpp`
  (`FileOpen`, `ListDir`, `PathMove`... the wide functions), never `fopen` or an `...A` function on a path; a mod
  uses `mml/path.h`'s `mml_fopen`. The game's own names are in the system's code page (`AcpPath`, `AcpToUtf8`), its
  texts in its language's (`game::TextUtf8` before a reply, a log line, `draw_text`); json is dumped with
  `error_handler_t::replace`. An ANSI path once threw in json's dump and crashed every start in a Cyrillic folder:
  `tools/check_paths.py` (in the offline tests) refuses an ANSI path function or a strict dump anywhere; a line that
  must keep one says why with `ansi-ok:`.
- **A mod with graphics passes (`"gfx": true`) works only if it is on when the game starts**: the loader then has
  the game make its device without multisampling; one loaded later (`mod.load`) finds the bridge off (`gfx: off`
  in the log, `gfx.state`). Switch it on in the lab's copy of its mod.json (`"enabled": true`) and start the game
  again: `deploy` keeps a lab's own `enabled` (its reply's `kept`), whatever the build's manifest says.
- **Code that any thread may run keeps off thread-local storage** (a hook on a Windows function, the crash filter, a
  tap's thunk): a thread made with NtCreateThreadEx's SkipThreadAttach (injectors, overlays, mod packs make theirs
  so) has no TLS vector, and a `thread_local` or a function's static with a dynamic initializer (MSVC checks an epoch
  kept in TLS) read on it faults at null + 4 * the TLS index. It killed a player's game twice over (2026-10-19):
  dxwrapper's DDrawCompat hooks (now built from source with `third_party/dxwrapper/patch.py`) and then the loader's
  crash filter, so no dump either. Ask `ThreadHasTls()` (host.h); `tests/run_tests.py` crashes such a thread.
- **A player's Direct3D 9 may be DXVK's** (its `d3d9.dll` beside the game, for ReShade on Vulkan: dxwrapper loads the
  game folder's `d3d9.dll` first). Its shared handles are Vulkan's, which Direct3D 11 cannot open (0x80070057): the
  bridge copies on DXVK's queue there (`host/gfx_vk.cpp`). Players put DXVK's `dxgi.dll` and `d3d11.dll` there too:
  the bridge loads Windows' own by full path (a bare name found DXVK's dxgi, and Windows' d3d11 faulted on its
  adapter). Test it with `python tools/deps.py dxvk` and `third_party/_deps/dxvk/x32/*.dll` copied into a lab (and
  taken out after).
- **Two layouts of the game's Direct3D**: the labs run dxwrapper as d3d8.dll (Direct3D 8 on 9Ex) with Ultimate ASI
  Loader as dinput8.dll; the dlss_nr pack the same over DXVK's d3d9.dll (dxwrapper's `D3d9to9Ex = 0`: DXVK's plain
  Direct3D 9; there the bridge orders the devices on the GPU). Mafia Fusion Fix's own layout is Ultimate ASI Loader 10
  as d3d8.dll with its d3d8to9 (`d3d8.ini`), no dxwrapper: the loader makes the process DPI aware there and stays out
  of Setup.exe, which loads d3d8.dll too, and so the player's ASI mods, which stopped it (a tester's, 2026-10-25: the
  pack left that layout). In a window the loader draws the game's gamma ramp (the brightness) on any Direct3D 9 unless
  dxwrapper.ini has dxwrapper draw it (host/gamma.cpp). Test the pack's layout by swapping a lab's files
  (`third_party/_deps/dxvk`, dxwrapper.ini's D3d9to9Ex) and put them back.
- **Downloads go through `tools/fetch.py`** (WinHTTP: Windows checks the certificate), never `urllib`: Python's ssl
  trusts a copy of Windows' stores, expired intermediates included, and a stale ISRG Root X2 cross-sign there failed
  a player's every Let's Encrypt download as "certificate has expired" (2026-10-26).
- **The MCP server's own binary is locked while your session runs it**: to build a new one, rename
  `mcp/target/release/mml-mcp.exe` first (Windows allows that), build, and test the new one with a client of your
  own (`tests/mcp_smoke.py` shows how); the session gets it at its next start.
