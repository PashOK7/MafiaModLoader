# Requirements of our Mafia mods on MafiaModLoader (for PashOK7; first 2026-10-14, re-marked 2026-10-19)

From: Alex's projects (vr-mod, vr-motion-controls, gog-patcher FFB, mafia-re). Marked against upstream
`4b8e352` (2026-10-19; first marked on `9ef8199`, before the history rewrite). Evidence: our reading of your repo
(`docs/09-topics/001-upstream/findings-*.md`, re-mark 2026-10-19 by file:line at `4b8e352`, the four changed marks
re-checked by hand). HAS = there today; PARTLY = some of it; MISSING = not there.

| # | Need | Why (which mod) | Mark | What exists / what is missing |
|---|---|---|---|---|
| R1 | Our ASIs load beside yours in a defined order (`mafia_vr.asi`, `mafia_re.asi`, FFB; later ragdoll as a mod) | all | HAS | UAL via dinput8 (ARCHITECTURE.md:7) + `load_order` for mods (MODDING.md:19); no stated order against other ASIs |
| R2 | One owner per patched site, or a shared chain with defined order; outside patches coordinated | vr-mod: two writers of one rotation cancel exactly | PARTLY | MinHook chains with an owner per link (hooks.cpp:18), new link at the front (hooks.cpp:97); `hook()` takes no priority, `mem_write` is unowned; patches by outside ASIs are invisible to the chain |
| R3 | Build detection, refusal of unknown builds, per-build tables: 1.0 `EEBD15F7`, GOG/Steam 1.2 | all | PARTLY | per-build tables and 16-byte code signatures (game_build.h:831-860); unknown build = no game hooks, mods still run (game_hooks.cpp:238-241); no md5 |
| R4 | Detours and mid-function hooks for `__thiscall` / `__userpurge`; named points where a mod receives a computed value and may replace it | mafia-re 003-mod-api, all VR | PARTLY | named replace points now: `camera_override` (mml.h:1143-1151), `vehicle_hook` (mml.h:1273), `human_anim_replace` (mml.h:1338); generic `hook()`; no mid-function or userpurge helper |
| R5 | Typed access: player, human (heading, frame, car, seat, inventory, hands, muzzle, aim point), car, I3D frames, actor list | vr-motion-controls, vr-mod | PARTLY | player, facing, frame, car, inventory, hand slot, items, game camera, actor list (game.h, mml.h:406-417, :626, :1181); missing: muzzle, aim point (only a screen pick), seat read-back |
| R6 | Engine calls: ray casts, actor create/destroy, seat a human, spawn a car, inventory, damage, the shot | vr-motion-controls | PARTLY | `world_ray`/`world_sweep`, `actor_spawn`/`actor_remove`, `actor_seat`, `give_item`, `human_take_item` (mml.h:1041-1185); damage only as `human_health_set`; no fire call (SHOT is observe-only) |
| R7 | Per-frame events: game tick, camera update, render begin/end, a second scene pass into our own target, 2D overlay stage, Present | vr-mod (engine camera + FOV from the headset), scope | **HAS** (was MISSING) | RENDER_BEGIN/WORLD/END and PRESENT (mml.h:75-82), VIEW_WORLD with `scene_view` (mml.h:84, :1101), `camera_override` per frame, `gfx_ui` 2D stage (mml.h:1091) |
| R8 | D3D8 device and back buffer for VR submission; HUD-vs-world draw classification | vr-mod | **PARTLY** (was MISSING) | device in RENDER events and `render_device` (mml.h:74, :1075); world vs HUD by event (RENDER_WORLD under the HUD, PRESENT over it); no mod-facing back buffer |
| R9 | Own text and quads over the HUD, 10-14 lines | vr-motion-controls hints | HAS | `draw_text`/`draw_line`/`draw_rect` (mml.h:936-939) |
| R10 | Input injection and interception without focus: DirectInput, keys, mouse deltas, analog driving | vr-bench, vr-motion-controls | PARTLY | keys/actions read, `key_capture`/`action_capture` (mml.h:1262-1268), background mode (start.cpp:145-162); injection only through the agents' `input` tool, no mod-side inject; no joystick/analog |
| R11 | Force feedback data per tick: speed, slip, contacts | gog-patcher FFB | MISSING | car state, CAR_CRASH, wheel on-ground flag (game.h:338, :398; mml.h:106); no slip, no FFB |
| R12 | Ragdoll and physics objects as a service a VR mod can drive (place a part at a controller, hand velocity on release, read contacts) | vr-motion-controls | **PARTLY** (was MISSING) | physics props: `prop_physics`, `prop_push`, `prop_body` (mml.h:516-520, :1389-1391), PhysX 5 sidecar (CMakeLists.txt:362); no ragdoll API yet (ROADMAP.md:974-975) |
| R13 | Categorised logs that cost nothing when off | all | PARTLY | levels only (mml.h:47); `LogV` formats before any check (log.cpp:27-28); no categories |
| R14 | Config per mod with live reload | all | HAS | CONFIG_CHANGED, config.json re-read on change (mml.h:66, :970-979) |
| R15 | Headless test path (background game, virtual input) | vr-bench | **HAS** (was PARTLY) | background mode, MCP default `background: true` (start.cpp:145-162, mcp main.rs:131-136); keys, menu mouse and screenshots work unfocused; the game still opens its own window |
| R16 | Reproducible builds (`-Wl,--no-insert-timestamp` / `/Brepro`), build identified by md5 | all | MISSING | no `/Brepro` in CMakeLists.txt; build identity by code bytes, no md5 |

Since `9ef8199`: R7 MISSING -> HAS, R15 PARTLY -> HAS, R8 and R12 MISSING -> PARTLY; R4, R5, R6, R10 grew inside PARTLY.

What we can give back: the knowledge base (`kb/`), the 1.0 function tables (`functions/`), the three LS3DF 1.0
addresses still 0 in your `LS3D_10`, `catlog.h` (R13), and our VR test bench design (R15).
