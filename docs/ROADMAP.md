# Roadmap

What is done, what comes next and later, and what is known to be missing or wrong. Agreed with the owner on
2026-10-13, reordered on 2026-10-14 for the toolkit's goal ("Next"); agents keep it current (move items to Done with the date, add what they find to Known gaps).

Current handoff: [STATUS.md](STATUS.md). Update/migration details: [PATCHNOTES_2026-11-15.md](PATCHNOTES_2026-11-15.md).
Dated acceptance counts below belong to those specific runs, not an aggregate pass for today's complete tree.
Historical owner PIDs and installed hashes are receipts, not instructions to control that process now.

## Decisions (the owner's)

- 2026-12-23. Keep physical shifter discovery, bindings and shifting policy
  in mods. Provide the common [transmission controls](GEARBOX.md) on the
  SDK, including Win32 clients on compatible x64 hosts.

- 2026-12-23. [Maintain diagnostics independently](../AGENTS.md#rules). Agents can improve
  diagnostic tools and repair faulty tests without another approval. Verify the cause, keep
  genuine failures detectable and document the regression check.

- 2026-12-22. Discover the engine functions used by the loader across
  Mafia builds. Keep addresses inside the adapters. Resolve each target
  from the installed modules and reject ambiguous matches. Existing
  mods continue to use the same SDK.

- 2026-12-22. Automatically recognize Win32 SDK DLLs on Mafia-RE x64,
  including older retail manifests. Support them when their required
  calls and events exist. Keep AMD64 mods native and free to use
  x64-only services. No reverse adapter or common lowest feature cap.

- 2026-12-22. Expose reusable engine mechanisms through the shared SDK. Build adapters own the
  implementation and lifetimes. Independent mods choose policies through supported capabilities.
  Keep the measured fast defaults. Apply this to loading and variable-rate simulation, then
  to future worker services. Verify simulation and input separately from the display rate.
  Keep game-thread ownership of mutable engine objects.
- Workflow (2026-10-31): follow the applicable project rule or the owner's explicit instruction. If neither
  covers the proposed action, or the instruction is ambiguous, ask before acting; do not invent an alternative
  workflow. Work and authorized publication use `main`; another branch/worktree needs explicit authorization.
  Existing authorization remains valid within its scope. AGENTS.md contains the full rule.
- The host is a `.asi` loaded by Ultimate ASI Loader (`dinput8.dll`); it never unloads. Mods hot-reload.
- The MCP server is a separate process (Rust), talking to the game over the bridge; it outlives the game.
- Builds: 1.2 and 1.0 (per-build tables in `game_build.h`). The owner, 2026-10-15: the loader and the SDK must
  work on both, so everything for both is tested in both labs (at the end of a block of work, or at once where 1.0's
  code differs; not every small test); a mod made for one build is worked on and tested in that build's lab only
  (`"builds"` in its `mod.json`). The labs are listed in `mml.config.json` (`labs`); agents switch between them.
- Mods in any native language through one C ABI. No script mods: Lua (LuaJIT) was dropped for good (the owner,
  2026-10-17; "Taken out or changed").
- A 64-bit sidecar for what only exists for 64 bits (the owner, 2026-10-14: "what if a user wants a modern
  technology such as the latest PhysX, which runs only on 64 bits?"): the game stays 32-bit, a 64-bit process beside
  it hosts such libraries (PhysX 5, and the like: GPU and ML runtimes), connected to the game by shared memory.
- Agents have full access, and may launch, drive and close the game themselves, from inside (never the owner's
  real mouse or keyboard).
- The repository is English; the GitHub repository is public (verified 2026-11-15; it was private at the
  original 2026-10-13 setup). Pushing,
  publishing and pull requests: ask the owner first.
- The owner's 1.2 lab is shared with mafia-ragdoll (`tools/lab.py mode loader|ragdoll`).
- The loader is measured by how easily another agent writes a mod with it (2026-10-13). Older mods
  (TrackMafia: lap telemetry, a ghost car, an overlay; `knowledge/notes/game.md`, "Cars") are not ported here: they
  show what every such mod had to build for itself, and so what the loader must give instead.
- The toolkit is built for whatever mod a user can think of, written by another agent (2026-10-14); its measuring
  cases: a ragdoll, shader water, realistic smoke, VR, fishing, skateboarding, a working airplane, achievements.
  Those mods are not written here. The ragdoll (the owner, 2026-10-21) becomes a loader mod in a private repository
  of its own, made from mafia-ragdoll: the loader first gets every service it needs to be written and run (item 32);
  mafia-ragdoll's code stays the reference.
- **The stages** (the owner, 2026-10-19): now, the original game: reversed, and made better with its style kept
  (fixes, speed, the toolkit), until neither the game nor the loader can be made better. Only then the next stage:
  **NVIDIA RTX Remix through its own API** (`remix_c.h` in dxvk-remix: the engine hands Remix its meshes, materials,
  skinned people, lights and camera directly, no Direct3D 9 calls intercepted), a stage of its own, not an item of
  this roadmap. What the present work leaves on the way should keep that door open: a scene's clean data (meshes
  uploaded once with their normals, materials, instances, skinning as a bind pose with weights and bones' matrices,
  lights, the camera) is what both a faster renderer for the original look and Remix's API take.

## Done

- **Sidecar working copies (2026-12-25).** The helper now reclaims
  interrupted `live64` loads on the next launch, including legacy DLSS
  copies. Retail and both engine ports verified. See the [test record](JOURNAL.md#2026-12-25-sidecar-working-copy-recovery).

- **Optional Mods renderer (2026-12-24).** The [portable entry point](DISCOVERY.md#switching-the-mafia-2027-mods-renderer)
  chooses the original or MML renderer according to the folder name.
  The [isolated package](JOURNAL.md#portable-x64-coexistence) keeps retail
  mods and the x64 host in independent directories. The vendor launcher
  still selects its own renderer. [Checks](JOURNAL.md#2026-12-24-optional-renderer-by-folder-name).

- **Private x64 package (2026-12-24).** Verified the unpacked Mods
  variant from a clean ZIP install, including a first launch and two
  saves. [Package and checks](JOURNAL.md#2026-12-24-unpacked-x64-drag-and-drop-package).

- **Loading screen and DLSS messages (2026-12-24).** Restored native
  progress in the unpacked x64 lab. The combined Upscaler defaults to
  quiet DLSS notifications. See the [checks](JOURNAL.md#2026-12-24-loading-screens-and-dlss-messages).

- **Large x64 textures (2026-12-24).** The host has a checked parallel
  16-bit pixel converter and a bounded cache for decoded surfaces. Loose
  material overrides also prune speculative archive models. See
  [controls](DISCOVERY.md#high-resolution-texture-loading) and
  [live measurements](JOURNAL.md#2026-12-24-large-texture-loading).

- **Loose x64 assets (2026-12-24).** The desktop launcher and MCP accept
  [per-installation file and preload options](DISCOVERY.md#loose-assets-and-archive-preloading).
  An isolated derivative ran three imported saves with a 4 GiB in-process
  allocation. See the [measurements](JOURNAL.md#2026-12-24-loose-assets-and-x64-memory).

- **Driver transmission (2026-12-23).** [Direct gear selection and clutch
  input](GEARBOX.md) with provider callbacks, per-control priority and
  restoration. C, C++ and Rust clients can read the selected and engaged
  gears separately. Device handling and shift policies belong to the mod.

- **Engine discovery (2026-12-23).** [Inspect a game and install compatible
  x64 derivatives](DISCOVERY.md). The same host resolved 842 locations on
  Standard, Mods and Deluxe7. Both modified games moved 648 bindings.
  Retail 1.2 and 1.0 resolved 399 and 487 locations. Native and Win32
  clients can ask for `save_dir`. The x64 host supplies 333 calls and
  the worker 309. The 24 process-local calls stay native.

- **Hf1 x64 source setup (2026-12-22).** [Build from main](HF1_QUICKSTART.md)
  with the pinned graphics inputs. Check an existing Hf1 installation or
  the original package plus retail files offline. The launcher accepts
  an optional profile. The native [LoadRemover](../mods/examples/load_remover/README.md)
  and [FPS Unlock](../mods/examples/fps_unlock/x64.md) examples use independent SDK
  policies. Loading defaults apply with no client. The live example test
  checks visible and hidden progress, a delayed first frame, conflicts and reload.

- **Native Hf1 SDK coverage (2026-12-22).** [All 329 functions and
  43 events](COMPAT32.md#coverage) are registered on the verified
  x64 build. The Win32 worker supplies 305 functions. Its coverage
  test checks the header order and exact set of native-only calls.

- **GPU skinning fallback (2026-12-22).** The [pose regression](../knowledge/notes/skinning.md#gpu-pose-readiness-on-both-hosts)
  exercises transient vertex lock failures and retries. The old path
  could skip native copies after a failed pose. The two Hf1 client
  architectures and both retail games passed the live CPU comparison,
  GPU rebind, release and reload checks.

- **Offscreen GPU diagnostic (2026-12-22).** The [vertex-buffer
  self-test](../knowledge/notes/vb_selftest.md) verifies completion
  and pixel readback without presenting the private device. Repeated
  live checks and the car geometry test passed on both engine builds.

- **Static collision queries (2026-12-22).** Fixed sphere and pole
  radii and centres in the shared `world.shapes` decoder. The Win32
  and x64 fixtures check the boundary and the paired scene test
  checks the live grid. See [the slot 490 cans](../knowledge/notes/hf1_scene_findings.md)
  for a comparison of native rays, moving contacts and shot responses.

- **Shared loading SDK (2026-12-22).** [Five optional calls](MODDING.md#mission-loading-and-prepared-resources)
  let C, C++ and Rust clients observe entry timings, read resident ranges,
  inspect and prioritize prepared models and own independent loading settings.
  The Hf1 x64 adapter supports thirteen groups. Both retail builds keep
  their prior functionality and report the new calls unavailable.

- **Vehicle substeps and force feedback SDK (2026-12-15).** The occupied car
  reports matched contact geometry and forces, simulation time, drivetrain
  and per-wheel state. Per-mod contact thresholds leave crash events intact.
  Stock driving effects have a single suppression owner and `joy.state`
  reports capabilities and steering gates. See the [SDK guide](MODDING.md#native-wheel-telemetry-for-force-feedback).

- **Upscaler upgrade for the original DLSS pack (2026-12-11).** The
  Renegade patch replaces the existing mod in place and retains its
  configuration and NVIDIA files. Upscaler exposes DLSS, FSR and Off
  through one in-game selector. Both retail builds verified provider
  switching after importing their legacy presets.

- **Frame Generation buffer capacity (2026-12-10).** The graphics
  SDK and DLSS sidecar reserve the configured number of extra images.
  Both retail labs checked changes from one to three outputs and the
  release on Off. [Validation](JOURNAL.md#2026-12-10--frame-generation-buffers-sized-for-the-selected-mode).

- **DLSS hot reload and native fallback (2026-12-10).** Upscaler
  ties GPU requests and replies to the active DLSS worker. Both
  retail builds recovered after hot reload, sidecar restart and a
  deliberate worker stall with the same Ultra Performance preset.
  [Validation](JOURNAL.md#2026-12-10--dlss-recovery-after-hot-reload).

- **Native crates and closed concave props (2026-12-07).** The provider
  admits the shared native crate class as its scenery becomes ready.
  Closed concave models use a volume-checked partition, preserving their
  recesses. Both retail builds verified the mission 11 crate handoff and
  a repeatable impact against the rebuilt barrel.
  [Validation](JOURNAL.md#2026-12-07--native-crates-and-solid-concave-props-in-jolt).

- **Native walking and rigid impact audio (2026-12-07).** Tommy's native walk
  queries the shared Jolt prop colliders for obstruction, support and physical
  pushes. New solver impacts on props and dropped inventory use the original
  sound table. The two casing classes keep their dedicated profiles and pool.
  [Retail validation](JOURNAL.md#2026-12-07--native-walking-and-impact-audio-for-rigid-props).

- **Camera-relative casing cube (2026-12-07).** Ctrl+Shift+F9 creates 50
  cylindrical brass casings at rest. The cube centres three metres along
  the camera's aim. Repeated presses add casings to the scene.
  [Hotkey and retention validation](JOURNAL.md#2026-12-07--three-metre-casing-cube-and-accumulation).

- **Casing contact and projectile geometry (2026-12-07).** The ragdoll provider
  uses a cylinder fitted to each casing for both collision and projectile queries.
  Supported axial rolling loses energy through a bounded opposing torque.
  Both retail builds verified native pellets, casing-to-casing contact and rest.
  [Runtime checks](JOURNAL.md#2026-12-07--cylinder-contacts-and-projectiles-for-casings).

- **Casing retention (2026-12-07).** The loader retains transferred cases
  for the active mission and cleans up on provider unload. Colt and shotgun ejections retained their visual
  and physical bodies past the former timeout on both builds.
  [Retention and shotgun audit](JOURNAL.md#2026-12-07--casing-retention-and-shotgun-input).

- **Casing pool reuse (2026-12-07).** The loader starts ownership at the
  engine's actual ejection. Both builds transferred reused Colt and shotgun slots
  with the original contact audio. With the provider unloaded, the reused
  shotgun slot retained its original model and native motion.
  [Lifecycle and checks](JOURNAL.md#2026-12-07--casing-ownership-follows-native-ejection).

- **Physical reload debris (2026-12-06).** The shared model path takes the
  native detached Colt and Thompson magazines and both casing classes.
  Casings report solid impacts for the original material-specific landing
  sounds. Twelve live checks passed per build at that stage.
  [SDK contract](RAGDOLL_INTEROP.md#physical-model-paths).

- **Mission-placed ragdolls (2026-12-07).** The December 5-derived build gives supported
  stationary rigs a physical body and yields to the scene when its script changes their pose.
  Both builds passed visible projectile response, pose restoration on hide, script control,
  repeat reveal and hot reload on a model with no native human owner.
  [Mission checks](JOURNAL.md#2026-12-07--mission-placed-corpses-restored).

- **Road and loose-body contacts (2026-12-06).** Road impacts use cached convex model
  parts and native wheel identities. Solid props and dropped weapons use model-derived
  convex pieces and precise contacts throughout the solver step. The visible pose follows
  the body's position at sleep and the projectile acts at its actual hit point. The
  grouped-impact replay exercises the bounded solver work after several contacts in one
  native frame interval.
  [Audit and results](JOURNAL.md#2026-12-06--ragdoll-regression-audit).

- **Ground corpse and weapon regressions (2026-12-06).** Ground corpses with model contact
  suppress their duplicate engine collider and keep the player able to walk through. The
  visible pelvis follows the simulation after sleep and wake. Dropped weapons correct shallow
  model penetration and react to downward shots on the ground. Both retail builds passed the
  combined corpse and dropped-item fixture. [Results](JOURNAL.md#2026-12-06--corpse-and-grounded-weapon-regression-fix).

- **Physical inventory drops (2026-12-06).** The SDK follows a native item from its flying actor
  into the pickup registry, with an owner-scoped pose API, a temporary controller grip and exact
  native collection. The ragdoll mod takes the flight into Jolt and tests contact against its own
  bodies. Both retail builds passed the lifecycle fixture for contact, handoff, client reload, save
  restoration, and one-time pickup with the original ammunition.
  [SDK contract and simulation](RAGDOLL_INTEROP.md#physical-dropped-inventory-items).

- **Sniper Lens example (2026-12-05).** Mafia 1.2 and 1.0 get scene-driven scope reflections,
  a rounded, softly blurred glass edge, a circular widescreen aperture and the native reticle.
  The scene-lit bevel, secondary glints and chromatic edge accompany a short scope entry.
  Version 0.6.0 uses the owner-scoped native optics SDK for the whole rendering pass.
  The host owns the build-specific HUD integration and Direct3D 8 resources. The moving
  eyepiece shadow fades into the outer mask, with the world image and reticle moving together.
  [Settings and implementation](../mods/examples/sniper_lens/README.md).

- **Native motion SDK (2026-11-25).** Ragdoll 0.1.71 delegates game-build detection,
  actor and pedestrian state, clip timing, car velocity and wheel mapping, railway
  motion, and owned prop shadow policy to the host. The mod source no longer
  reads its own memory layouts or installs game hooks. C, C++ and Rust builds passed.

- **Frame tree and batched poses (2026-11-25).** Public C and Rust callers can enumerate
  frames, query metadata, set scale and apply grouped local transforms. Ragdoll 0.1.70
  uses the host for live skeletal transforms, headwear, vehicle frames and scene names.

- **Road vehicle seat SDK (2026-11-25).** Ragdoll 0.1.69 uses the shared seat snapshot,
  traffic classification and native ownership operations. Both builds passed the Rust
  transaction fixture, player driver extraction and passenger menu checks.

- **Pedestrian motion SDK (2026-11-25).** Ragdoll 0.1.68 uses shared callbacks for dodge
  sweeps, car collision and pre-hit pose capture. Independent C and Rust filters ran
  in both game builds. The railway projectile regression also checks the native floor grid.

- **Frame poses and per-view visibility (2026-11-25).** The host exposes parent-space poses,
  cache refresh and per-view frame visibility. Two extra views and the main view passed
  the restoration test in both builds, alongside the native railway recovery suite.

- **Dog lifecycle and damage SDK (2026-11-25).** Both builds passed the Motel Clark replay
  for live and dead dogs, nonlethal recovery, car impact and game save/load. Ragdoll 0.1.66
  uses shared AI filters, native damage events, motion reset and collision handles.

- **Shared projectile trace providers (2026-11-25).** Native moving and static hits bound each
  procedural query. The host arbitrates by distance and scopes exclusions to the native cast and
  its retries. An independent C and Rust provider pair passed on both builds, including a faulted
  query. Ragdoll 0.1.65 consumes the service.

- **Correlated transport shot events (2026-11-25).** The loader observes the native car and railway
  shot response, links its simplified occupant event to that response and reports human hits within
  the call. Ragdoll 0.1.64 consumes the C ABI and both game builds passed the transport replay.

- **Native railway cabin SDK (2026-11-25).** The shared functions expose carriage geometry,
  carriage-local walking collision and native passenger attachment. The SDK updates the model's
  descendant pose caches after a railway link changes. The railway and Rust SDK fixtures passed
  32 checks on each build, including recovery, first-person visibility and the rear-car exit.

- **Transport occupant model events (2026-11-25).** Mods can observe the native death posing of
  traffic, tram and train occupants and the traffic driver model handover. A game-thread query
  revalidates the opaque roster identity. Both builds verified these events with ragdoll v0.1.62.

- **Player car interaction SDK (2026-11-25).** C/C++ and Rust mods can filter the passenger-door driver
  choice, resolved entry, front-seat switches and native completion. The host owns the reservation
  and extraction operations. Ragdoll v0.1.61 consumes the shared service. The rest of the migration is
  tracked in [Ragdoll interoperability](RAGDOLL_INTEROP.md).

- **Prioritized main-camera providers and scoped input (2026-11-25).** The C/C++ and Rust SDKs expose
  owner priority, per-frame fallback and input capture only for the applied provider. Both labs verified
  two owners, release, unload, faults and the published ragdoll's legacy camera.

- **Injected menu focus order (2026-11-25).** Added controls follow their placement in keyboard traversal
  on both game builds. Contiguous stock command IDs and existing native navigation remain intact.
  `tests/game/menu_navigation.py` covers the main menu with three controls after one anchor, wraparound and reload.

- **Story Reset example (2026-11-25).** The optional main-menu action archives the selected profile's story
  checkpoints and slot companions. Both builds verified profile and Free Ride preservation, rollback on a
  locked file and the native New Game intro. [Usage and recovery](../mods/examples/story_reset/README.md).

- **Unified ragdoll headwear release (2026-11-21).** The separate port uses a single fitted band for gunfire, vehicle impacts and unforced falls. Version 0.1.35 moves the mounted mesh through the band's slide and starts free motion from its visible world transform and measured velocity. Both labs passed the headwear suite. See the port's journal.

- **Loose-headwear shadow reception (2026-11-22).** Version 0.1.49 applies the native dropped-item receiver policy to every released hat. Both builds verified the loose visual flags, worn visibility and the Phantom's retained ground shadow. [Incident notes](../knowledge/notes/headwear-dark-20261121.md).

- **Railway ragdoll recovery (2026-11-18).** The port uses the carriage's native walkable floor for
  the get-up and the engine's railway exit for a stranded falling passenger. Both labs exercised
  first person, open-air falls and surface recovery. The owner's paused incident was recovered live.

- **Railway passenger motion (2026-11-21).** Physical passengers inherit the signed carrier speed along their
  own carriage's direction. Their physics pose is temporary for rendering, and their bodies can use the cabin
  immediately. Both builds compared native acceleration and braking with physics and with the same passenger
  death handled by the native game. On the tested tram and trailing train carriage, final native speeds
  differed by at most 0.06 m/s in that run. A subsequent 1.0 tram run took different native route braking states
  and differed by 0.56 m/s. See `build/ragdoll-dog-shots-0142/`. [Engine notes](../knowledge/notes/dog-physics-20261121.md).

- **Stock dog ragdoll interactions (2026-11-21).** Heavy nonlethal hits use the physical rig and blend back into
  the native stand animation. Repeat shots produce the native blood effect and blasts act on the segments.
  Save companions carry the rig pose. Both builds exercised wheel contact, and both archive models floated
  near the surface in the Little Italy river.

- **Dog muzzle contact and neck limits (2026-11-22).** The port fits the head collider to both stock skins and
  limits upward extension at both neck joints. Both labs checked muzzle clearance and direct head hits in the
  prison yard. See `build/dog-head-0143/` and the port journal.

- **Human and dog bullet impulse balance (2026-11-22).** Port 0.1.53 restores the earlier human impulse defaults.
  Fatal and repeat shots on dogs share their own stronger impulse curve and bounded shotgun budget. Both builds
  passed the Motel Clark dog fixture and the city comparison on resting human bodies.

- **Station barriers in the shared physics scene (2026-11-22).** The port omits upright pedestrian barriers
  at scenery import for every simulated body. The native game keeps the platform restrictions. Occupied
  carriages use their moving geometry without a static duplicate. See `build/shared-barriers-0146/` and the
  port journal.

- **Elevated-train end panels (2026-11-22).** The trailing `metro` cabin uses solid fixed end panels with the
  model's openings. Both builds confirmed the new collision geometry and station passage. See
  `build/rail-panel-0145/`.

- **Ragdoll player distribution (2026-11-18).** Removed the temporary J testing bind for the
  player release. The mod-only ZIP writes to the ragdoll directory. For a clean game, one extraction
  places both the pinned base and ragdoll beside Game.exe. The full MML runtime and FFmpeg video add-on ship separately. Both game builds
  passed the ragdoll checks on the base. The full runtime also ran a second mod with a 64-bit half.
  The public version number for this base is 0.1. The host hash is recorded in mml/base-version.txt.

- **Ragdoll audit and Clark's Motel (2026-11-18).** The port now leaves mission characters' vehicle hits
  to the game, follows moving car parts, releases disabled physics, and uses consistent time and water
  classification. Both labs passed the 04-03 opening and the settings and driving regressions.
  [Audit and before/after measurements](../knowledge/notes/ragdoll-audit-20261118.md).

- **Final cumulative-update regression (2026-11-15):** fixed SIB absolute-jump call-target traversal
  in the shared crash/profile reader. Corrected the native-index self-test to require proofs only for
  observed writers, with positive default-pool and conservative managed-pool cases. A separate native
  D3D9 probe verified the different Lock/Unlock classes. Complete offline suite and MCP smoke pass;
  both native builds pass 55 checks each. See knowledge/notes/release-validation-20261115.md and STATUS.md.
  Earlier failed logs remain historical evidence. Source published by the owner-authorized normal
  main push in 9d1be1ffa0b22cc66d812c606ea7a303169de208; remote verified. STATUS.md records the artifact boundary.

- **Artificial car-impact launch and missing occupied car (2026-11-15, fixed):** removed the
  port's upwards/forwards fallback impulse and its setting. Car-hit bodies use native-mesh collision
  with animation-driven muscle targets disabled. Nearby discovery and native-contact validation now
  include the player's current/last vehicle outside the general lists. A striking car is registered
  immediately. Both builds pass 29 checks including real hidden-root truck contacts. The initial owner
  installation used host34B23E81... / port5505A21D... . The later lifetime/read follow-up updates its host
  to A795A2FA... with the same port. See knowledge/notes/car-impact-20261115.md and STATUS.md.

- **Unrequested statistics companion files (2026-11-15, fixed):** collection is scoped to requesting
  mods and does no automatic persistence. Explicit save_put records determine whether a .mml exists.
  Legacy host counters are readable and omitted from new writes. Both builds verify empty saves,
  legacy-only saves, consumer unload and actual mod state surviving reload.

- **Soundscape 3D audio visualization** (2026-11-14): source PCM and native gain drive continuous
  spherical fronts. Connected collision faces form a room cutaway with separate reflected pulses.
  Native EAX3 parameters drive the modeled early level and late-envelope graph. Shift+F10 toggles
  the mod. Both builds pass 22 live checks each and 18 offline checks pass. The owner's native D3D8
  retained its 112-byte EAX property packet through the hot load. See mods/examples/soundscape/README.md.

- **Ragdoll ground-readiness starvation** (2026-11-14): placement failures no longer monopolize
  the host scenery scan. In Old Prison, the same lethal hit went from the five-second fallback
  to 0.04–0.05 s with completed ground coverage. Verified in both builds and installed in Owner
  1.0. See knowledge/notes/ragdoll-scenery-20261114.md.

- **Vehicle launch from a misposed compound collider** (2026-11-09): the owner's trace isolated
  the ragdoll contribution. The host now poses rigid actor meshes by the renderer's world-matrix flag,
  and the port measures solver deltas from the actual clamped input. Both labs and Mafia10Fixes have the fix.
- **Bullet world events through the capsule hook** (2026-11-09): restore reporting from the outer
  ray hook after final hit selection. A static impact with capsules active emits once in both builds.
  Installed in Mafia10Fixes with the vehicle fix.

- **Vehicle incident recorder** (2026-11-09): bounded occupied-car history, automatic pre-trigger
  capture on rapid acceleration or upward launch, and attribution across native and mod tick phases.
  Tested in both labs and installed in Mafia10Fixes. `vehicle.trace` reports status and saves on request.

- **Carried player retains the get-up service after mission transfer** (2026-11-09): keep the human
  registry tied to actor lifetime and discard scene-local caches on close. Native blast after transfer
  plays the fitted back get-up and returns control in both builds. Both labs have the fixed host.
  The affected session was repaired live. The persistent owner fix shipped with the vehicle recorder.

- **Ragdoll limb shots and palm contact** (2026-11-09): registered corpse capsules replace native bullet
  volumes while keeping the game's obstruction and shot processing. The actual capsule and surface point
  reach the mod. It applies the local impulse to that segment. The palm follows the wrist pose in both
  bullet tests and Jolt contact. Both builds and native Mafia10Fixes passed actual shots into both palms.
  Also fixed the ragdoll process-detach lifetime crash from Game_14248_20261109_000801.dmp.

- **Ragdoll floor and checkpoint restart** (2026-11-09): Jolt includes the native collision slabs that have
  no visual floor. Same-mission save loads report loading while the game can still render the previous actor.
  The port suspends pose writes and clears physics and camera state on `GAME_LOADED`. The recorded garage blast
  and the native off-map Game Over Retry passed in both builds. Installed in Mafia10Fixes.

- **Native blast severity for Tommy** (2026-11-09): light and medium explosion damage keep their native
  reactions. The ragdoll replaces a heavy fall selected by the engine. Tested in both builds and installed
  in Mafia10Fixes.

- **Ragdoll rest anatomy and finite walking contacts** (2026-11-08): full model rest-skeleton calibration
  supersedes the narrow trunk-sign fix. Head/limb helper axes retain posed bone orientation; joint limits
  are no longer permanently widened to a death pose. Walking contacts use anatomical segment masses and
  one force budget per person for impacts and overlap pushes together. Pre-push assembly energy/work
  attribution prevents self-induced knockdowns while preserving independent incoming impacts. Final port
  ECB39D43... passes 43 assertions per build serially and a physical 9 m/s positive-impact check in each.
  Installed in both labs and native-D3D8 Mafia10Fixes; native anatomy/contact/install checks passed.
  Evidence and limits: docs/RAGDOLL_PORT_REVIEW.md. The owner deprioritized the rare car hard-stop and get-up
  observations on 2026-11-22.

- **Foreground mouse confinement** (2026-11-08): owner-selected fix for wheel input leaking to background
  windows under the hidden system cursor. Windowed primary windows include the resize frame in their clip;
  activation loss, modal sizing/menu loops and destruction release it. Native 1.0 gameplay and 1.2 lab pass
  actual confinement/release checks, and all eight resize arrows remain correct. Existing crash recording
  also reverified through five isolated crash regressions, including a thread without TLS.

- **Original 1.0 fix-only copy** (2026-11-08): W:/Mafia10Fixes contains
  the copied original archives and native Direct3D 8 game with only
  the loader's built-in technical fixes. Initially no mods; the owner
  subsequently requested ragdoll 0.1.0 as its only gameplay mod. It loads
  live in 1.0 with its Jolt world and scenery active. Verified
  native system renderer, gameplay start, crash-fix activation and
  gamepad hotplug watching. A process-owned timer request now also fixes
  the native periodic 30 ms frame waits. Evidence in build/native-frametime-20261108.

- **Native frame wait precision** (2026-11-08): a process-owned
  timeBeginPeriod(1) request precedes the first original limiter call
  and is matched at host teardown. Native 16 ms steps and the 62.5 FPS
  ceiling remain. A controlled request/release reproduces and removes
  periodic 30 ms waits. Fresh 1.0 gameplay and both serial lab checks
  have p95 at most 16.865 ms and no measured interval over 20 ms.

- **Bounded CMake shader builds** (2026-11-03): owner stopped reflection work to fix the compilation loop.
  FXC/DXC now have separate preprocessing/optimization deadlines (10/60 s), per-output non-waiting locks,
  logs and atomic publication. Exact-input timeout records stop identical optimizer retries immediately.
  Compiler-generated active include dependencies replace the all-HLSL glob; individual shader targets
  allow the changed heavy entry to fail before unrelated shaders/C++ build. O3/WX and water quality retained.
  Five focused tool tests pass; real FXC timeout/retry and FXC/DXC success checked. Full reflection builds,
  game tests and deployment were deliberately stopped. This bounds failure, not the underlying heavy shader's
  compilation cost; step20 remains unaccepted. Standalone Rust shader compilation is outside this change.

- **Live window resizing** (2026-10-31): ordinary windows resize/maximize/restore after launch through native
  ResetDevice, root/child synchronization, scene viewport/camera aspect and HUD/menu rebuild. Resize arrows now
  appear on border hover even while the game hides the Windows cursor; borrowed visibility increments are
  restored on client entry/leave, deactivation and sizing transitions. D3D9 resources
  recover while D3D11/sidecar ownership stays alive; SDK reset events and rollback/suspended drawing on failure.
  Fixed dxwrapper's windowed ResetEx forwarding. Native pixel/scene/liveness checks with DLSS: 59/59 passed in
  1.2/1.0; water/reflection/atmosphere images checked after resize. Details: knowledge/notes/window.md.

- **Atmosphere SDK boundary** (2026-10-31): public C ABI and safe Rust owned requests, validation, arbitration,
  frame snapshots and automatic unload/fault restoration; policy-only example with its own native settings page.
  Host code has no dependency on example ids, palette presets or example config. Migration preserves old settings;
  `docs/ATMOSPHERE_SDK.md` is the extension guide. Both builds' native lifecycle/graphics checks passed.
- **Atmospheric height fog** (2026-10-31): Options > Mods > Atmosphere, saved density/height/base/tint/sun controls.
  Shared analytic height integral over city, real displaced water depth, outgoing reflection rays and sky horizon,
  in linear light before DLSS; works without an upscaler too. No extra scene rendering or temporal noise/history.
  WARP tests actual math and water-depth composite; both native builds checked. Evidence build/atmosphere-20261031.

- **Saved rendering controls** (2026-10-31): Options > Mods > Rendering has game/custom/whole-city distance,
  100..10000 m custom range with native cache streaming and independent occluders, plus game/off/custom native
  fog (start and fade distance in metres). Foam's range doubled: old 100% is now 50%, appearance/settings retained.
  Hardware/software fog paths covered; native tests 23 (1.2) and 22 (1.0), restart/load and UI checked in both.
  Offline suite passed; build/render-controls-20261031 and knowledge/notes/render-controls.md.

- **The base** (2026-10-13): the host (game events, hook chains, native mods with hot reload, fault isolation,
  services, state across reloads, the bridge, crash dumps), the core mod (the game's live state), the MCP server
  (status, launch/close, any call, memory, log, mods, `where`, crash dumps, deploy), offline tests (a stand-in game)
  and an MCP smoke test, the lab's modes.
- **The knowledge base** (2026-10-13): every function of the 1.2 game from MafiaReverse, our names, notes;
  `kb_search`, `kb_function`, named addresses in crash reports, `where` and `tap`.
- **`tap`** (2026-10-13): watch any function from the bridge or MCP; startup taps from `mml\config.json`.
- **The start** (2026-10-13): `game_launch {"profile", "go": "freeride"|"menu"}` and `tools/start.py`: the logo
  videos skipped, a profile taken and the default freeride started by the menus' own commands (about 3 s from the
  launch); `menu.state`, `menu.command` for any menu.

- **Eyes and hands** (2026-10-13): `screenshot` (the game's own frame as MCP image content, a short sequence for
  motion) and `input` (a timed sequence of the game's actions, pressed whatever they are bound to; keys as the
  fallback; an exact turn by an angle), both from inside the game: the owner's devices and the window's focus are
  not touched. The start takes the freeride's densities (`"police": 0`); `menu.value` reads and sets a menu's
  components.

- **The mod author's kit** (2026-10-13; the owner's direction: the loader is measured by how easily another agent
  writes a mod). What TrackMafia built for itself (threads, a window over the game, a settings window, hotkeys read
  from Windows, its own memory reads and build detection) the host now gives, each part seen working in the 1.2
  lab:
  - **drawing in the game's frame** (`mml.h` `draw_text`, `draw_text_width`, `draw_line`, `draw_rect`; the
    bridge's `draw.*`): the game's own text and 2D primitives, at the end of its 2D pass, in 800x600 units, in
    `screenshot`; a fault while drawing turns that mod's drawing off (provoked in the lab: the game went on);
  - **keys and actions for mods** (`key_code`, `key_down`, `key_pressed`, `action_slot`, `action_held`,
    `action_pressed`, `hotkey` with modifiers): what the game read, injected keys included;
  - **the car in the SDK** (`game.h` `PlayerCar`, `LastCar`, `Car`: position, velocity, speed, steering, gear,
    engine speed, fuel, engine health; `CarStateSave` / `CarStateLoad`, the game's own vehicle state functions),
    the core commands `car`, `car.save`, `car.restore`; 1.2 seen live, 1.0 checked against its files;
  - **the mission as events** (`MISSION_OPEN` and `MISSION_LOADED` with the name, `GAME_PAUSED`, `GAME_RESUMED`;
    `mission_name`, `mission_state`, `game::MissionName`);
  - **a mod's files and settings** (`mod_data_dir`; `config.json` defaults with the changes merged over them,
    read again a frame or two after a file changes: both folders watched, 2026-10-21; `CONFIG_CHANGED`; `config_*`;
    the bridge's `config.get`, `config.set`);
  - **a complete example and a start**: `mods/examples/telemetry`, `tools/new_mod.py` (its C++ and Rust mods made,
    built, loaded and taken away by the offline tests, 2026-10-21), `docs/MODDING.md`.
- **The game's own menus, extended** (2026-10-13; the owner's direction: an achievements mod, or any like it, must
  put its entry into the game's real interface, not an overlay; the base for such mods, not the mod). `mml.h`
  `menu_item` (an item in one of the game's menus, added by the game's own function for growing its lists),
  `menu_open` (a page of the mod's own, made by the game's factories from control descriptions, over the open menu
  or over the pause menu it opens), `menu_close`, `menu_set_text`, `menu_set_value` / `menu_value` (sliders,
  progress bars); the bridge's `menu.item`, `menu.page`, `menu.page.set`, `menu.items`; `menu.state` shows every
  open menu's controls. Seen in the 1.2 lab: the item in the pause menu (the window grown, walked by the keyboard
  in its place, Enter delivered), the telemetry example's page (texts, a progress bar, buttons that change
  settings, Back), a page opened with no menu open, a mod's reload with its item shown (taken over) and with its
  page open (closed), offline tests for the no-game answers.
- **A constructor of the game's interface, and the menus' mouse** (2026-10-13; the owner: "as complete a
  constructor as the game allows"). Pages take the game's kinds with their values: texts, rows, buttons, lines,
  progress bars, sliders, check boxes, switches and selectors with the mod's own options (the game's text database
  answers a range of the loader's ids), numbers with a range, text fields (typed into), pictures (image files the
  engine loads as textures) and scrolled lists (the game's scroll bar); `menu_set_range`, `menu_text`;
  `menu.def` shows any of the game's own definitions; items fit menus whose rows are closer than their height (the
  main menu). Agents drive menus as a player: `input.mouse` / MCP `input` `click`, `mouse`, `wheel` (the menus'
  cursor put exactly on a point, the game's own hover focus and click), `menu.click {id}`, `input.text`. Seen in the
  1.2 lab: every kind on one page over the main menu, each clicked and read back; items in the main menu, clicked
  with the mouse; the freeride started, a slider dragged and a dialog answered by mouse alone; the telemetry
  example's check box and switch.

- **Other projects' knowledge** (2026-10-14; the owner: "take the most from what others have reversed"): eight
  open projects on Mafia found and cloned into `re/ext/` (MafiaHub's MafiaOnline and Oakwood, reM and mafia-re for
  1.2; st0rm94's 1.0 reverse; mEdit, OpenMF, Insanity3D); `tools/kb_external.py` brings 3146 Game.exe names and
  1141 LS3DF names into the knowledge base, each address checked against our files (st0rm94's 1.0 names carried
  to 1.2 by pairing 2726 functions by their code), and the scripts' 396 commands with their 1.2 handlers.
  `knowledge/notes/external.md`: where to read what, by topic.

- **1.0, checked in the 1.0 lab** (2026-10-14; `docs/VERSIONS.md`): the host, the events, drawing, the car,
  keys, settings and the core mod run on 1.0 as on 1.2; the actions and the texts ported (the controls' arrays sit
  4 bytes lower in 1.0); screenshots on plain Direct3D 8 with antialiasing (the screen copied, only while the game
  is in front).
- **1.0 at 1.2's level: the start and the menus** (2026-10-14; the owner: "full support of 1.0, at the level of
  1.2"). 1.0's screens are other classes with no command handler (`host/menus10.cpp`, `docs/VERSIONS.md`): the
  start (the AVI logos, the profile, the main menu, the freeride and its densities), `menu.state`, `menu.command`,
  `menu.value`, `menu.def`, `menu.click`, the menus' mouse, the mods' items and pages (1.2's kinds asked for get
  1.0's), all seen in the 1.0 lab; the same in 1.2's lab afterwards. `check_builds.py` checks 1.0's menu addresses.
- **The game in the background** (2026-10-14; the owner: "can the game start without taking the focus?"):
  `game_launch` starts it without activating its window (by default), and the loader keeps the game from activating
  it (`start.json`'s `background`: user32's activating calls answered for the game's windows; LS3D's SetFocus,
  ClipCursor and SetCursorPos skipped while it is not in front). Keys, the menus' mouse and screenshots work there;
  the 1.0 lab got dxwrapper's Direct3D 9, as the 1.2 lab has. `game_launch` tells `in_front`.
- **The game's script machine for agents and mods** (2026-10-14; the owner: "pump up the agent's hands, as many
  abilities as there can be", for mods too; docs/SCRIPTS.md): a program in the missions' language compiled by the
  game's own compiler and run by its interpreter (`C_program`), one step a mission tick: every command the missions
  have. MCP `script` (run and wait: the state, the failing line, the registers) and `script_commands` (opcodes and
  handlers of both builds, st0rm94's notes read in place); the bridge's `script.run`, `script.state`,
  `script.stop`, `script.list`; mods' `script_run`, `script_stop`, `script_state` (the telemetry example's F7
  repairs the car). Seen in both labs: registers, waits, loops stopped by their time; a car teleported, a car
  cloned beside the player, rain, the traffic hidden, an explosion at an actor, a weapon given, a compile error
  named by its line.

- **The world without a program** (2026-10-14; the roadmap's "more hands", its first part; docs/SCRIPTS.md "The world
  without a program"): a car or a person of any model made new by the game's own functions (the scripts'
  `ACTOR_DUPLICATE` recipe with the caller's model file; the game's car list by name), taken out again (its model
  with it), moved and turned, seated in a car, armed by an item's name (`tables\predmety.def` read in memory). MCP
  `spawn`, `teleport`, `give`; the bridge's `world.*`; mods' `actor_spawn`, `actor_remove`, `actor_teleport`,
  `actor_seat`, `item_id`, `give_item` (the telemetry example's F6). `ScriptExec`: a program run at once, in the same
  frame. Seen in both labs: a Bolt-Thrower spawned, entered and driven; Paulie spawned with a Thompson, put into the
  player's car and riding in it; Sam armed; removals (the model gone too); refusals (a car's model as a person, no
  such file, a car someone sits in).

- **The start, completed** (2026-10-14): `game_launch` and `tools/start.py` take the game, by its own menus, into any
  freeride (`kind`: city-small, city-night, countryside-night, city, countryside; `place`: the spawn menu's row or
  its text), a chapter of the profile's saves (`"go": "load"`, `save`: its number or a part of its name; several or
  none: the error lists them), a new game, the freeride extreme. Seen in both labs: the night city at Hoboken (1.0),
  the countryside by day at its second place and the city at Hoboken (1.2), the 17th chapter's save by name (1.2) and
  number (1.0). The texts' code page is now the game's language's (the French 1.0's "Piège" was read as "Pičge").

- **A heavy mod's lifecycle, the loader's part** (2026-10-14; "Next" item 1): each load runs from its own folder in
  `mml\live\` with copies of every DLL of the mod's folder (its libraries are found, the mod's folder is never
  locked; a bare-name `LoadLibrary` in `mml_mod_load` finds them too). At an unload every other thread is looked at
  (EIP, the saved-EBP chain, its start): a thread still in the load's code keeps it mapped until it leaves, instead
  of a crash. A library left loaded is named, a reused old copy warned about, and each unload measures the process
  against the load; `mod.reload {times}` measures a reload loop. Offline test mod `heavy` (a library imported, one
  loaded by name, a thread left, a pool work item, leaks); in the 1.2 lab core and telemetry reloaded 20 times each:
  0 MB, 0 handles, 0 threads lost a reload, nothing kept by mistake.

- **The frame rate freed: the example mod `fps_unlock`** (2026-10-14; the owner's request, MafiaD3D11's A132 as
  the base): the limiter's minimum made 1 ms (a hook since 2026-10-25: A132's `jmp` gave a frame of 0 ms, which broke
  the intro's cutscene) and Present's yield patched (both builds' places in `game_build.h`, checked by
  `check_builds.py`; bytes checked before, put back at the unload), a cap of its own on a high-resolution timer, the
  frame rate and the game's clock step shown, `F11` / `enabled` to compare at once. Above 62.5 fps the main menu's
  camera started at full speed (its spring stepped once a call): fixed by a hook on `GM_Menu::TickCamera` that does
  the spring by the time, measured equal to 62.5 fps within 15 ms on one flight at about 1000 fps. The taxi's
  acceleration and running measured the same unlocked (1.2 lab; `knowledge/notes/game.md`, "The frame rate").

- **fps_unlock in 1.0** (2026-10-14): its two LS3D places run in the 1.0 lab (440..1315 fps); 1.0's menu camera,
  inlined into its menu loop and counted in frames (10 substeps a frame, no time), fixed by pointing the loop's 12
  `fmul` operands at the mod's own coefficients (the constants are shared with the rest of the game), measured equal
  to 62.5 fps at 1284 fps. The coefficients live in the process's heap, so a mod that faults leaves no pointer into
  its freed DLL; `fps_unlock.camera` records the scene camera's frame in both builds.

- **fps_unlock: a person's step at curbs** (2026-10-15; the owner's report: above 62.5 fps Tommy walks into a curb
  instead of stepping up; running, at a higher step). The cause: the person's collision sweep and its collide-and-
  slide make four lengths once a call (the sphere's start 5 mm up, the aim 15 mm down, the skin 1 cm off each
  contact, the ground's fall restarted each frame), balanced at 16 ms; at short steps a curb's edge is slid down. Fixed
  there (`fix_walk`): the 22 operands that read them point at the mod's floats, set for each call to the lengths of its
  step's time, the feet kept 1 cm above the ground as the game keeps them. Measured in both labs at 190..730 fps with
  `fps_unlock.path` and `fps_unlock.sweepprobe` (the sweep called from one place at any step): the owner's curb, the
  shop's ledge, stairs, the freeride spawn's curb of growing height climbed exactly where 62.5 fps climbs them, within
  a few cm and 0.02 s (`knowledge/notes/game.md`). A first fix that asked the sweep about a 16 ms step is gone. Both
  builds' functions in `game_build.h` (`humanSlide`, `humanSlideOwner`), the operands checked by `check_builds.py`.

- **fps_unlock: a stopped car at rest, the steering's dead zone** (2026-10-15; the owner's report: above 300 fps a
  stopped car creeps by millimetres for seconds and a mission waiting for it to stop waits). The cause: LS3D's
  `S_quat::RotationMatrix` gives the identity for any turn under 0.00049 rad, so a car's body cannot turn slower than
  0.2 rad/s at 400 fps (0.03 at 62.5): its rocking is never answered and it creeps, its slow yaw is lost. Fixed in
  the engine's function (`fix_rotation`: the export hooked by name, the matrix built for those quaternions); the car
  runs the frame's own steps: at rest 0.23..0.43 s after slowing down (62.5 fps: 0.07..1.47 s), a yaw rate of
  0.161..0.167 rad/s for 0.15 of steering (62.5 fps: 0.161). A first fix that ticked slow cars in 16 ms steps hid
  the cause and is gone. `fps_unlock.path` records the car every frame, `fps_unlock.stepprobe` compares one step with
  several shorter ones from one state; `knowledge/notes/vehicle_physics.md` has the car's step, wheels and rest.

- **The car's physics in the SDK** (2026-10-15): a car's rigid body and wheels for every mod, both builds:
  `game::Car` gives the angular velocity, the body's axes, calm and asleep, the step, the wheels (`kWheel*`: frames,
  load, suspension); `game_build.h` has Tick, Engine, Move and the wheels' collision to hook, and LS3DF's quaternion
  functions (`quatRotationMatrix`...; `mathx.h` `QuatMatrix` is its formula without the loss). Each address and
  offset is checked in both builds' code by `tools/check_builds.py` (wrong values put in by hand fail it); the core's
  `car` lists the body and each wheel, seen the same in the 1.2 and 1.0 labs. `fps_unlock` uses them (its step probe
  now reads 1.0's layout too).

- **`car.restore` with dents** (2026-10-14): a car's state grows with its body's dents, and the restore refused a
  state of the same taxi taken before a crash (its size was the test of the model). `CarStateLoad` now repairs the
  car first (the scripts' `car_repair`: the game's load writes only the vertices a state lists) and checks the model
  by the counts the load walks by (`CarStateFits`: lights, body parts, seats, wheels); `car` tells `state_bytes`, and
  `car.save` survives the core's reload. Seen in the 1.2 lab: a dented state (1285) back into the repaired taxi, a
  whole one (1237) back into a crashed taxi (1437, engine 86 %: back to 1237, 100 %), the state into another taxi of
  the model, a Bolt-Thrower refused.

- **A heavy mod's lifecycle, the build's part** (2026-10-15; "Next" item 1): third-party libraries for mods pinned
  by `tools/deps.py` and built with the loader (Jolt Physics 5.6.0 first: target `Jolt`, x86 SSE2, `/MT`; fetched by
  the first configure, again when its pin changes), shaders compiled in a mod's build (`mml_add_mod(... SHADERS
  <file>:<entry>:<profile>)`: the Windows SDK's fxc for shader model 5 and lower, dxc for 6; a header of bytecode a
  shader), and the first heavy example, `mods/examples/boxes` (a Jolt world on its own job threads, a Direct3D 11
  device drawing it with the mod's HLSL and counting its pixels on the GPU, its world kept across reloads). Built from a
  clean copy of the repository (`cmake --preset x86`, `cmake --build --preset x86-release`); offline tests
  (`boxes_tests`: the world, the device, a BMP of its picture, reloads, 20 in a row, settings); in the 1.2 lab 20
  reloads with frames between and 100 in a row: 143 devices made, each drew, none lost, each released to its last
  reference, 0.0 MB, 0 handles, 0 threads lost a reload (`docs/MODDING.md`, "A heavy mod's build").

- **A mod's own files in the game** (2026-10-15; "Next" item 2): every file under a mod's `files\` is a game file by
  its path there (`rw_data.dll`'s `dtaOpen` answered from the mods first, from the process's start), new or in
  place of the game's; the later mod in load order answers a name two ship; mods of files alone (`"type": "files"`,
  `mml_add_files_mod`); `file_add` (a file of the mod's choosing for a name: a patched copy of a table),
  `file_source`, `file_read` (the game's own under a mod's: `MML_FILE_GAME`), `MML_EVENT_FILE_CHANGED`; changes on
  disk seen; the game's presaved copies of a replaced texture hidden; `files.list`, `files.which`, `files.read`;
  `deploy` copies subfolders and replaces a file the game holds open. Offline tests (`files_tests`: a stand-in
  `rw_data.dll`, 46 checks; `mcp_smoke.py`: deploy); in the 1.2 lab the example `freeride_picture` replaced the
  freeride menu's picture (its presaved copy hidden), a new picture deployed into the running game showed at the
  menu's next opening, the game's own came back at the mod's unload; the same in the 1.0 lab (1.0's LS3DF asks the
  same presaved name), with a mod made for 1.2 only refused there (`"builds"`) (`docs/MODDING.md`, "A mod's own
  files in the game").

- **The render events** (2026-10-15; "Next" item 3, block 3a): `MML_EVENT_RENDER_BEGIN`, `_WORLD` (the 3D world
  drawn, the HUD not yet), `_END`, `MML_EVENT_PRESENT`, with the scene, whether it is the mission's world and the
  game's device; `render_device` (8, or a wrapper's Direct3D 9), `render_camera`; the game's Direct3D 9 state kept
  around the mods' drawing (a state block, the render target, the depth buffer); `render.state`. The example
  `mods/examples/world_marker` drew a diamond and a beam over the player in the 1.2 and the 1.0 labs, hidden by a
  building in front of it, under the HUD. On the way: a mod's fault is logged with where (`<module>+<offset>`),
  what it touched and the event (`docs/MODDING.md`, "Drawing in the 3D world").

- **The graphics bridge** (2026-10-15; "Next" item 3, block 3b): one Direct3D 11 device beside the game's 9Ex shared
  by every mod (`gfx_pass`, `MmlGfxFrame`, `mml/gfx/frame.hlsli`): the readable depth buffer, the frame's colour and
  linear depth, the camera, the world's fog and sun (from the game's draw calls), the passes in order into one
  effects target composited over the frame under the HUD, each pass's CPU and GPU time (`gfx.state`); the game's
  device made without multisampling while a mod says `"gfx": true`; the loader's own shaders and the mods' share
  `mml_shaders`. The example `mods/examples/depth_pulse` (a scanner's wave from the player) in the 1.2 and 1.0
  labs, about 0.65 ms a frame for the bridge; 10 reloads of it: 0 MB, 0 handles, 0 threads.
- **The 2D pass for mods** (2026-10-15; item 3, block 3c): `gfx_ui` takes the HUD and the menus into a shared target
  for the passes (`MmlGfxFrame::ui`), off the screen or also on it; `mods/examples/hud_panel` showed the HUD and the
  pause menu on a panel in the world in the 1.2 and 1.0 labs, and the HUD unchanged on the screen with `take`.
- **The scene from another camera** (2026-10-15; item 4, block 4a): `scene_view` (currently eight per owner, 64 total): LS3D
  draws the mission's scene again before the frame, from a mod's camera (a pose, an asymmetric frustum of four
  tangents, a clip plane, the game camera's room or its own), into targets of the graphics bridge that the passes
  get (`MmlGfxFrame::views`: colour, linear depth, matrices); the game camera, the scene's callback, its listener and
  its lens flares put back; `MML_EVENT_VIEW_WORLD` for mods drawing into the views (`world_marker` does);
  `view.state`, `view.show`. The example `mods/examples/rear_mirror` (mirror, stereo, reflect, check) in the 1.2
  and 1.0 labs: the left half of the frame drawn again equal to the frame, a puddle reflecting the taxi, a lamp post
  and the street with the ground clipped out, two eyes of a headset; a 640x200 mirror 1.5..1.7 ms of CPU, a
  reflection of the frame's size 2.9 ms; reloads: 0 MB, 0 handles, 0 threads once warm. `check_builds.py` checks
  the camera's and the scene's addresses in both builds. The same day, the owner's test: a turning mirror standing
  in the world (`rear_mirror` `spin`) in both labs, the player and the street in it; the sky is no longer cut by a
  view's clip plane (LS3D draws it about the origin: the plane is off while its view is set), and passes run over
  the views when their mod asks (`gfx_pass_views`: `depth_pulse`'s wave in the mirror). `world_marker` and `boxes`
  ship disabled.
- **The game's own geometry hidden or replaced** (2026-10-15; item 4, block 4b): LS3D's face groups chosen by the
  file name of their texture (the animation's frame now), left out of the frame's drawing, the views' or both
  (`geom_hide`; the three m_RenderFGroup functions that draw every mesh hooked, nothing in the game's memory changed,
  no pointer kept between frames), surveyed (`geom.survey`: every texture a frame draws) and captured (`geom_capture`:
  the triangles in the world's space, read from the buffers LS3D hands Direct3D); the passes now laid over each other
  (premultiplied over: a pass's 0 leaves the ones before it). The example `mods/examples/river_water` (the city's
  river hidden and drawn anew with waves, its reflection, the bed seen through it) in the 1.2 and 1.0 labs;
  `check_builds.py` checks the three functions in both builds. With 4a, item 4 is done.
- **Measuring the frame** (2026-10-16; item 5): every entry into a mod timed by its site, the loader's heavy parts,
  the frames (Present to Present: average, median, p95, worst, hitches with what took them) on `prof.state`; the
  game thread sampled every 0.5 ms with its phase, its mod and the game's caller of the driver (`prof.sample`,
  MCP `profile` naming the game's functions); `frame_stats` for mods (`river_water.status` shows it). Seen in the
  1.2 and 1.0 labs (the river's reflection: 41 % of the game thread in 1.2); offline tests and `mcp_smoke.py`.
- **Waiting for what happens** (2026-10-16; item 20): the bridge keeps the last 2000 events with a sequence number
  (every event the host sends mods but each frame's, and the host's own: a mod unloaded or faulted, a script
  ended), answered on its own thread (`events.since {seq, types, filter}`: while the game loads too); MCP `wait`
  (polls it until an event of the types with the filter's fields comes). Seen in the 1.2 lab (a freeride's
  missions opened, loaded and closed; a person spawned; a script ended); offline tests and `mcp_smoke.py`. The
  roadmap's `events.wait` on the bridge is MCP's `wait` (a bridge call that blocked would hold its client's line).
  What item 7 will add (deaths, shots, cars entered) comes through the same way.
- **`native.call`** (2026-10-16; item 21): any function called from the bridge on the game thread by its address and
  convention (stdcall, cdecl, thiscall, fastcall), with integers, addresses, floats, doubles, strings and out-buffers,
  its integer, pointer, float (ST0), 64-bit or string result; ESP measured around the call (a wrong convention or
  count of arguments shows, and the stack is put back), the x87 stack left as found, a fault guarded and named.
  Offline: every convention, floats, a buffer, a wrong convention, a fault (11 checks); in the 1.2 lab the game's
  text 1403 ("Game Over") by its text lookup (thiscall on the text database), in the 1.0 lab the same ("Fin de
  partie").
- **Hardware watchpoints** (2026-10-16; item 22): up to four on the game thread (DR0..DR3), write (changes) or
  access, 1, 2 or 4 bytes; each piece of code recorded once with its count, the game's return addresses on the
  stack and the values; the handler reads nothing in access mode and allocates nothing. `watch.set`, `watch.show`,
  `watch.clear`; MCP `watch` names the code. Offline (a kit field written by a command: found twice, access mode,
  refusals); in both labs it found what writes a person's bone (`C_human::Update` running LS3D's animation).
- **What happens, as events** (2026-10-16; item 7, block 7a): `MML_EVENT_SHOT` (C_game::NewShoot), `EXPLOSION`
  (C_game::NewExplosion), `CAR_EXPLODED` (C_car::CarExplosion), `HUMAN_DIED` (each person's alive flag every frame,
  the killer the last who hit him in 3 s) and `VEHICLE_ENTERED` / `_LEFT` (each person's vehicle every frame); all
  on `events.since` and MCP `wait`. Both builds' addresses checked by `check_builds.py`. The example
  `mods/examples/tally`; seen in the 1.2 and 1.0 labs (the player's shots, his leaving the taxi, a person killed by
  a script, a car blown up with its explosion and the hit it gave the player).
- **What happens, the rest** (2026-10-16; item 7, block 7b): `MML_EVENT_BULLET_HIT` (what a bullet struck that is
  not a person: the moving objects from the bullets' tick's collRayTest, the static world from the impact NewShoot
  kept in the bullet's record, told when the bullet comes to it), `CAR_CRASH` (C_car::Was_Collision: each contact
  with the world or a car changing the car's speed by 1 m/s or more), `HUMAN_FELL` (the state 3 left: the fall's
  speed and height), `ITEM_GAINED` / `_LOST` (each person's items by id and rounds, every frame) and
  `MONEY_CHANGED` (C_game +0x3640, every frame). A car striking a person is his `HUMAN_HIT` (types 5 and 8, the car
  the attacker). Both builds' addresses and offsets checked by `check_builds.py` (Was_Collision paired, its mass and
  surface reads, the shot queue, the static impact's flag, the landing's state and speed). Seen alike in the 1.2
  and 1.0 labs: the taxi driven into a wall (9.5 and 9.9 m/s, 1520 kg, surface 33) with the driver's hit; the
  Thompson's bullets in the wall (the normal toward the shooter), in the taxi (`struck` it, kind 0x40) and in
  Paulie (only his HUMAN_HIT); a fall of 8.44 m at 13 m/s with its hit of type 6 (112 damage) in the same frame;
  the Thompson dropped (lost, -147 rounds), picked up from the ground (1.2: the game's "Pickup/Use" menu, which pauses
  the game; 1.0: taken at once, the only item there), a Colt given to one who had it (rounds only, +14), the Magnum
  taken; the money set.
- **A mod's own items** (2026-10-16; item 10, block 10b): `item_define` adds a record to the game's items (the table
  moved once into the game's own heap, `gameNew`, with room for 128; the count raised), copied from the game's item
  it is made like, with its label (the game's texts 3300, 3400 and 3500 + id answered by the loader, an id given
  only where all three are free in the game's database), model and flags; ids kept by "mod/name" in
  `mml\items.json` (an id whose mod is not loaded is an inert placeholder). `item_find`; `items.define`,
  `items.state`; `world.items`' `mod`. Both builds' table and `gameNew` checked by `check_builds.py`. Seen alike in
  the 1.2 and 1.0 labs: "Fishing rod" (made like the bucket, its model) and "Trout" (like a key) at 35 and 36,
  given, the rod dropped (the bucket's model on the ground) and picked up ("Fishing rod collected", in his hand in
  1.0), the trout taken; ITEM_GAINED and _LOST for each; after a restart the ids kept (placeholders until defined).
- **Statistics, the profile's progress** (2026-10-16; item 10, block 10c): `stats_get` (what the player did, counted
  by the loader from the events: kills, deaths, shots, hits, cars got into, crashes, falls that hurt, items, the
  distance on foot and in vehicles with teleports left out, the time played, money gained and lost;
  as of 2026-11-15 collection is opt-in and in memory, with persistence owned by the requesting mod),
  `profile_progress` (the profile manager's own:
  the chapter of the newest story save, the race, steal and freeride bonus-car letters, the garage, the freeride's
  level word), `profile_saves`; `stats.state`, `profile.progress`. Seen alike in the 1.2 and 1.0 labs: profile 4
  (chapter 20, 105 saves, "ABCDEFGHIJPR" bonus cars) and the 1.0 lab's "Run" (chapter 6, French save names); a kill
  with the Thompson (and its hits and shots), a fall of 8 m, a crash into a wall, items given, money set; the
  profile's totals kept after a restart in the original 2026-10-16 test. That automatic persistence contract
  was replaced on 2026-11-15; explicit save_put records now determine durable state and companion files.
- **The water, zones for everyone** (2026-10-16; items 8 and 15, block 6a of the order): `world_water` (the static
  world's faces of the water's surfaces 31 and 44 under a point, rays going on below what is above them: its
  height, the bed, covered), `zone_watch` (a zone watching every person, every car, or one actor; the crossings with
  the actor, on `events.since` too); `world.water`, `zone.add {who}`. Seen alike in the 1.2 and 1.0 labs: the river
  by Little Italy's bridge at y -9.99 (surface 31, no bed in the collision; covered under the embankment), the taxi
  and the player crossing a zone of cars and people, Paulie entering one and leaving it as he fell into the river,
  a zone watching the taxi alone.
- **A prop's animation and physics** (2026-10-17; item 12, block 6b of the order): `prop_anim_play`,
  `prop_anim_stop`, `prop_anim_state` (the scripts' `model_playanim` and `model_stopanim`: the animation cache's set
  given to the model's SetAnimation, the model on the mission's list of animated models), `prop_physics`,
  `prop_push`, `prop_body` (the scripts' `create_physicalobject`: a C_public_physics on the prop's frame holding its
  own reference to it; its GameDone's placement written before it goes, so the prop stays where it lies, or comes
  out of the scene when removed); `prop.anim`, `prop.physics`, `prop.push`. Both builds' addresses checked by
  `check_builds.py` in the three handlers. Seen alike in the 1.2 and 1.0 labs: a prop of Tommy's model walking in
  place (`walk1`, looped and once), a bat falling, pushed 4 m, moved while physical (made again at its new place),
  left where it lay, removed while physical (gone from the screen), a mission changed with an animated physical prop
  in it.
- **The game's files and models** (2026-10-17; item 8, block 6c of the order): `game_files` (the archives'
  directories read with the game's keys, the same in both builds; the game's folder's and the mods' files over
  them), `model_file` (the name LS3D keeps in every model frame, +0x154: no hook needed), `model_open`,
  `model_nodes`, `model_mesh`, `model_materials`, `model_close` (a .4ds parser after mafia-ragdoll's);
  `files.game`, `model.file`, `model.info`. Seen alike in the 1.2 and 1.0 labs: 3223 models listed, 3220 parsed (two
  scenes of version 27, one model of 58 refused), the player's and the taxi's files named.
- **Shaders on the game's own drawing** (2026-10-17; item 27, blocks 7a and 7b of the order): `shader_add`,
  `shader_remove` (a mod's Direct3D 9 shaders set on the game's draws a rule picks, through geom.cpp's face group
  and DrawIndexedPrimitive hooks, the game's state put back after each; HLSL compiled by d3dcompiler_47 with the
  contract's header answered from the host), `sdk/include/mml/shaders/game.hlsli` (the constants and the fixed
  pipeline's stages, fog, a face's normal), `sdk/include/mml/shaders/reference.hlsl` (the game's picture);
  `shader.add`, `shader.remove`, `shader.state`, `shader.survey`. Measured first: the game's draws carry lit
  colours, no normals, Direct3D's lighting off, a handful of stage set-ups (both builds alike). Seen alike in the 1.2
  and 1.0 labs: the reference on all 362 draws of the freeride's start, the frame the game's (a mean difference of
  0.25 of 255; 0.08 % of the pixels over 8: the car's moving exhaust); no cost seen at the game's 62.5 frames a
  second. The owner found the one difference of a first version: a sign behind a wall showing through it, the
  position computed in another order than the game's (now its order).
- **The sun's shadow and the game's lights for shaders** (2026-10-17; item 27, block 7c of the order):
  `shader_shadows` (a shadow map from the scene's sun, R32F on the game's device, drawn before the mission's world
  from block 6d's meshes around the camera and the cars near it, its texels snapped; every state put back),
  game.hlsli's `mml_ShadowViewProj`, `mml_Shadow`, `mml_SunDir`, `mml_SunColor`, `mml_SunAmbient`, the game's point
  and spot lights near each draw (`mml_GameLights`, `mml_GameLight`); `shader.shadows`, `shader.state`'s `shadows`.
  Seen alike in the 1.2 and 1.0 labs: by day the taxi's shadow on the parking lot and the building's on the pavement
  (the map 0.5 ms a frame, 140 to 250 casters, 8 to 17 thousand triangles); at night a car's headlights (its own
  spots) and the street lamps lighting the street through `mml_GameLight`. Found on the way: `mml_FaceNormal`
  (block 7b) gave the normal pointing away (the street's y down): corrected and measured.
- **The sun's shadow map in the frame's passes; volumetric light** (2026-10-17; item 27 and item 3, after 7c, the
  owner's demonstration): the map made shared (Direct3D 9Ex) and opened by the graphics bridge, bound to t2 of every
  pass with its matrix in `cbuffer MmlFrame` (`MmlGfxFrame::sun_shadow`, frame.hlsli `SunLit`, `SunShadow`); the map
  drawn with a slope-scaled bias, `MmlShadowSettings::bias` in metres. `mods/examples/sun_shafts`: god rays, each
  pixel's ray marched through the map at half size (single scattering, Henyey-Greenstein, Beer-Lambert), a blur and
  an upsample that keep depth edges, about 0.2 ms of GPU at 1280x960. Seen alike in the 1.2 and 1.0 labs (the
  shadows in the air under the trees and behind the buildings; the owner saw the rays from the buildings). Found:
  with only red written to the R32F map, Direct3D 11 saw the map as cleared (knowledge/notes/game.md).
- **Doubles in the mods' code on the game thread** (2026-10-17; a gap the settings panel found, the owner asked to
  fix it): measured in both builds, the game enters the loader's frame with the x87 at 24 bits (`0x007F`: its
  Direct3D made without `D3DCREATE_FPU_PRESERVE`), so 32-bit code's doubles came out as floats wherever the x87
  computed them. Every call into a mod (mods.cpp's Safe* gates: events, commands, posted calls, passes, menus, load,
  unload) and the loader's own pages now run at 53 bits (`0x027F`) and give the game its word back, a fault too;
  `native.call` calls the game with the game's word. `fpu.state`. The stand-in game of the tests keeps 24 bits as the
  game does: a mod's 1/3 on the x87 is the double, and the stand-in gets its 24 bits back after every frame. Seen in
  the 1.2 and 1.0 labs (the panel's values written clean: 0.0152, not 0.015200000256).
- **A tuning panel** (2026-10-17; item 18, the owner put it before the order's 8): Options > Mods (`optionsb`, both
  builds) lists the loaded mods whose `mod.json` has `"settings"`; each opens a page of the game's own controls
  (sliders, check boxes, selectors) made from it, changes made live (config.cpp `ConfigSetLive`: the mod told at the
  next frame, the file written once the changes stop), Defaults and Back; Esc returns to the list as the game's pages
  do. The menus got the loader as an owner (two: the list, a mod's page over it). `panel.state`, `panel.open`.
  `sun_shafts` the first user. Seen alike in the 1.2 and 1.0 labs (the owner moved the sliders and watched the haze).
- **The meshes the game draws** (2026-10-17; item 8, block 6d of the order): `scene_focus`, `scene_pieces` (the
  scene walked a little each frame, scanned every 0.25 s around every mod's box: the objects' meshes read once from
  LS3D's buffers, their space found by the engine's bounding sphere; after mafia-ragdoll's scenery and
  visual_meshes), `actor_meshes` (an actor's visuals posed now, another model hung on it left out); `scene.focus`,
  `scene.pieces`, `actor.meshes`. Seen alike in the 1.2 and 1.0 labs: the freeride's start, 140 m around the player:
  about 100 pieces and 4 400 to 5 600 triangles, none unreadable nor out of place, the walk of 24 000 frames 2 ms in
  all; the taxi's 24 parts (body, four doors and windows, wheels) with Tommy in it left out.
- **Interaction** (2026-10-16; item 15): `zone_add` (spheres the player crosses, on foot or in his car, in the world
  or following a frame), `use_point_add` (a record of the loader's in the game's own using objects, C_game +
  0x29EC: what Action finds on foot, offered alone or in the game's own choice menu with a label that is a text id
  of the loader's in the game's database; the pick read from FindNearObjects' list and ExecuteMenu's result),
  `timer_add` (the mission's clock), `interact_remove`. `interact.list`, `zone.add`, `use.add`, `timer.add`,
  `interact.remove`; ZONE_ENTERED, ZONE_LEFT, USED, TIMER in `events.since`. The HUD's and the using objects'
  functions checked in both builds by `check_builds.py`; seen in both labs: "2. Fish here" under "1. Get in the
  front" beside the taxi, its pick a USED with no car entered, the car's pick entering it; a point alone taken by
  Action at once; one on Paulie's model taken, and gone when he was removed; the mission's close leaving none; a
  zone entered, a timer at 2 s (1.0).
- **The HUD** (2026-10-16; item 16; host/hud.cpp, draw.cpp): pictures opened by the game's own texture loader
  (`picture_load`, IGraph::CreateITexture with the HUD's own flags: a .tga's alpha, a .bmp's "+" twin), drawn turned,
  tinted and cut (`draw_picture`, `draw.picture`); the game's console (`hud_console`, ConsoleAddText) and help line
  (`hud_help`); markers (`hud_marker_add`, `_set`, `_remove`; `hud.marker`, `hud.remove`, `hud.list`) on the screen
  (projected with the camera of the frame being drawn, held at the screen's edge when off it, with the distance), on
  the radar (RadarAddObject) and as the compass' target (CompassSetDestination and the HUD's flag 0x80, as the
  scripts' SETCOMPASS; given back to the mission's target), a place of the world given to them as an LS3D dummy
  frame. The HUD's flags and the compass' target paired in both builds by `check_builds.py` (1.0's target is not
  0x5000 further as the rest: 8 less). Seen in both labs alike: a marker on the taxi held at the screen's left edge
  "Taxi 19 m" while the compass pointed behind, a second one taking the compass (the needle turned to it) and giving
  it back when removed, the compass hidden again and the HUD's flags as they were when the last went; a marker on
  Paulie gone with him; the scope's `2sight.bmp` with its `+` twin (the circle clear), `1numbers.tga` tinted red
  and turned; console and help lines; markers hidden under the pause menu; leaving to the main menu left none.
- **Animations, getting up, the pedestrians' hits** (2026-10-16; item 6, block 6b; host/anims.cpp, humans.cpp):
  `human_anim_play` (C_human::Do_PlayAnim, a file of anims\, its length), `human_anim_stop` (Do_StopAnim),
  `human_anim_replace` (ChangeAnim; given back at the mod's unload), `human_anim_state` (the animations machine's
  time and length by GetActiveAnimTime, his state, the playing number and its file in the game's table, lying on
  the back or the front), `human_get_up` (the pose last drawn, the person put where it lies and turned, the game's
  get-up 111 or 338 queued as Do_ShockDown queues one, the host blending into it); MML_EVENT_PEDESTRIAN_HIT from a
  hook on the traffic walkers' Hit. `human.anim`, `human.anim_state`, `human.get_up`, `human.anims`. 1.0's fields
  for bullets, getting up and trams filled (twins with the same code, offsets read; `check_builds.py`). Seen in both
  labs alike: "boj box kombo" (640 ms) and "x panika drep stativ" (1000 ms) played on Paulie, the machine's time
  moving; the player's standing (`breath05a.i3d`) replaced by the panic crouch and given back; Paulie laid on his
  back and on his front by a held pose, `lying` 1 and -1, and getting up from each at the same place (the back's
  get-up sitting up, the front's pushing up on all fours); a scripted explosion killing two (1.0) and one (1.2)
  traffic pedestrians: PEDESTRIAN_HIT with their place, damage, type 2 and model frame.
- **A mod's state in the saves** (2026-10-16; item 17; host/saves.cpp): `save_put`, `save_get` by scope
  (`MML_SAVE_SLOT`, `MML_SAVE_PROFILE`); MML_EVENT_GAME_SAVING before the game writes a save, MML_EVENT_GAME_LOADED
  after it loads one or starts a new game (slot -1); the slot's state written beside the game's save
  (`savegame\mafia<p>.<s>.mml`) by a hook on SaveGameSave, read back by one on SaveGameLoad, cleared by one on
  SaveGameNewGame; the profile's written at once; ProfileDelete's hook takes a profile's `.mml` files. `save.state`,
  `save.get`, `save.put`. The four functions and the manager's offsets read in both builds by `check_builds.py`.
  Seen in both labs alike: the freeride's start a GAME_LOADED (slot -1) and its autosave a GAME_SAVING (slot 570); a
  chapter (1.0 06-03, 1.2 Old Prison) loaded with no state, a key put, the game's SaveGameSave called, the game
  closed and the chapter loaded again: the key back, and the profile's key across the restarts.
- **Control** (2026-10-16; item 14, block 14a): `key_capture` (a key kept from the game: LS3D's keyboard state
  cleared after mods read it), `action_capture` (an action's slots written 0 after the update, the player's values
  kept for `action_held`), `player_lock` (C_player::LockControls and Do_Breath, as PLAYER_LOCKCONTROLS),
  `vehicle_hook` (C_Vehicle::Engine: a mod steps a car's body; the host writes the body, its matrices and the model
  frame, and keeps the car awake), `vehicle_body`. `input.capture`, `player.lock`, `vehicle.body`, `control.state`.
  Checked in both builds by `check_builds.py` (1.0 keeps the step before's matrices at the C_Vehicle's start); seen
  in both labs: a captured Accelerate or W/Up kept the taxi still (5 m without), the locked player stood, `hover`
  flew the taxi 60 m 1.5 m over the street and turned it, and let go it fell. The primary and secondary bindings
  read in the code (knowledge/notes/game.md, the owner's question). The example `mods/examples/hover`.
- **Sound** (2026-10-16; item 13): `sound_play` (LS3D's I3D_sound: 2D as the menus' own sounds, in the world at a
  place, or following a frame; volume, pitch, range, looped), `sound_set`, `sound_move`, `sound_stop`,
  `sound_state`; music (`music_play`, `music_set`, `music_stop`: LS3D's IShow, the game's own streaming, times the
  options' music volume, looped by its end event) and `music_game` (C_game::CityMusicPaused). `sounds.list`,
  `sound.play`, `sound.set`, `sound.stop`, `music.play`, `music.set`, `music.stop`, `music.game`. Checked in both
  builds by `check_builds.py`; seen in both labs: the pitch and the volume at the DirectSound buffer (22050 Hz times
  0.5 and 1.5: 11025, 33075; volume 0.5: -30.6 dB), a 3D sound on the taxi following it, the world's sounds held by
  the pause, a track played to its end and released, a looped one started again, the city's music paused
  (C_game +0x2FC0). The example `mods/examples/engine_note`.
- **Props** (2026-10-16; item 12, block 12a): `prop_create` (a model by the game's model cache as an LS3D frame with
  no actor: in the world, linked into its room as a spawned actor's model, or attached to any frame: a bone, an
  actor's model, a car, another prop), `prop_place`, `prop_attach` (its world place kept or its local one),
  `prop_show`, `prop_remove`, `actor_frame`, `frame_world`; the host removes a mod's props at its unload and every
  prop at the mission's close, and puts props on a destroyed actor into the world. `props.list`, `prop.create`,
  `prop.place`, `prop.attach`, `prop.show`, `prop.remove`. The example `mods/examples/props_demo`; seen in both
  labs (a bat on a car carried 13 m with it; on Tommy's back through his walk, his arrest and a game over's retry;
  in Paulie's hand, left in the world when he was removed; none left after the mod's unload or the mission's close).
- **The weather** (2026-10-16; item 11, block 11d): `weather_get` / `weather_set` / `weather_reset` (the mission
  scene's LS3D weather: its 15 parameters, read and set through its own getter and setter, a flag, an int, a colour
  or a float's bits each, as the scripts' `weather_setparam`, with `C_game::OsefujPocasi` after `on` and
  `max_count` as they call it); `weather.state`, `weather.set`, `weather.reset`. The scene's vtable slots and the
  game's function checked in both builds. The example `mods/examples/storm` seen in both labs (rain on, slanted,
  everything put back exactly at its unload). With it, item 11 is done.
- **The game's particles** (2026-10-16; item 11, block 11c): `particle_hook` (every move of every particle the game
  shows, the emitters' puffs and the pooled effects: where the game put it, how far it moved it, since when; the mod
  may put it elsewhere, and it goes on from there), the particle visuals' vtables (PRTB, PRTE) patched at Update and
  SetParent in both builds (`check_builds.py`: each written before its type's store, its slots the frame's own);
  `particles.state`. The example `mods/examples/wind` seen in both labs (the taxi's puffs carried 7.5 m downwind in
  their life; about 10 000 moves a second in the city, no fault).
- **The car exhaust and particles.def** (2026-10-16; item 11, block 11b): `car_exhaust` (a car's pipes in the world,
  the way they blow, the jet by the engine's turns, the car's velocity at each, the emitter's additions, as the
  game's `C_Vehicle::UpdateExhaustParticles` reads them), `exhaust_hook` (told before the game puffs, every tick,
  every car; 1 leaves the game's puffs out), `particle_def` / `particle_def_set` (tables\particles.def's 23 records);
  `exhaust.state`, `particles.defs`, `particles.def.set`. 1.0's exhaust found by its code and paired with 1.2's
  instruction by instruction; `check_builds.py` checks every field it reads. The example `mods/examples/exhaust_fx`
  seen in both labs (the taxi's puffs replaced; the game's own exhaust tinted red from the mission's opening).
- **The scene's lights** (2026-10-16; item 11, block 11a): `scene_lights` (the level's I3D_light frames: type,
  colour, power, range, cone, place, direction, sectors), `light_set` (through LS3D's own setters, the vtable checked
  first), `scene_sun` (the brightest directional light and the ambient light beside it); the graphics bridge's
  `g_sun`, `g_sunColor`, `g_ambient` take them when the frame has no Direct3D light (`gfx.state` `sun_from`);
  `lights.list`, `light.set`. I3D_light's vtable in both builds checked by `check_builds.py`. The example
  `mods/examples/dusk` seen in the 1.0 and 1.2 labs (the whole city tinted, put back at its unload).
- **The game's state** (2026-10-16; item 10, block 10a): `money` / `money_set` (the freeride's money, C_game
  +0x3640, through the game's `C_game::SetScore`: the HUD shows it), `human_health` / `human_health_set` (+0x644 of
  +0x604; the player's HUD number told through `G_IndicatorsClass::PlayerSetLives` as a hit tells it),
  `human_items` (the G_Inventory at C_human +0x480 slot by slot), `item_ammo_set`, `human_take_item` (the scripts'
  `human_delweapon`); `state.money`, `human.health`, `human.items`, `human.ammo`, `human.take`. Both builds' setters
  checked by `check_builds.py`. The example `mods/examples/bounty` (money for kills, health back, endless ammo)
  seen in the 1.2 and 1.0 labs: a spawned Paulie shot by the player paid $50 on the HUD.
- **Questions to the world** (2026-10-16; item 8, block 8a): `world_ray` (g_collision::_TestLineH, the bullets'
  and the AI's test: the static world and the moving objects), `world_sweep` (TestSphereB, the moves' sphere test),
  an actor ignored the game's way (its objects on the tests' exclusion list, DynSetNextCollOwnerMult, the list put
  back after), `world_near` (the actors within a radius, nearest first), `world_shapes` (the static grid's
  triangles, boxes, spheres and poles and the moving objects' boxes and spheres in a box); `world.ray` (from the
  camera: what the crosshair looks at), `world.sweep`, `world.ground`, `world.near`, `world.shapes`. Both builds'
  addresses checked by `check_builds.py`. The example `mods/examples/probe`; seen in the 1.2 and 1.0 labs (the
  ground under Tommy, a ray through him hitting him without `ignore` and the taxi with it, a sweep stopping at the
  taxi, the shapes around him); offline tests with no game.
- **The camera** (2026-10-16; item 9, block 9a): `camera_override` (the frame of the mission's world drawn from a
  mod's camera: its pose, an asymmetric frustum, its range, its room; the camera's bytes put back after the frame,
  the scene views starting from it), `camera_project` and `camera_ray` (the last frame's camera, overridden or not,
  800x600 units); `camera.set` (an agent's camera held for a time), `camera.release`, `camera.state`. The example
  `mods/examples/orbit_cam` (an orbit around the player while he is played, a label over his head) seen in the 1.2
  and 1.0 labs; `camera.set` from above the taxi in both; offline tests with no game.
- **Another kind of vehicle: the game's airplane** (2026-10-17; item 14's rest, block 8c of the order): the game's
  `C_airplane` (the freeride Extreme's plane and saucer, two missions' planes) flown by a mod: `vehicle_kinds(mod,
  MML_VEHICLES_AIRPLANES)` and the mod's `vehicle_hook` is told of each airplane's AI step (`kind`
  `MML_VEHICLE_AIRPLANE`); returning 1 the route's flight is left out (its AI runs with its flight state 0: the
  propellers, the sounds and the damage gauge go on) and the body is the plane's: place, rotation, speed and facing;
  the Update after it moves its collision too. `vehicle_body` and `vehicle.body` read and write an airplane's body;
  `vehicle.move {car, velocity, turn, ms}` is the bridge's own driver for a car or an airplane (an agent flies the
  plane somewhere, or tries a vehicle's surroundings). game_build.h `planeAI`, `planeUpdate` (slots 13 and 14 of its
  vtable, read in both builds: the same fields), check_builds.py's checks. Seen in the 1.2 and 1.0 labs alike: the
  Extreme's idle plane lifted 24 m and turned (its model and its collision box there: a ray met it), rolled 70
  degrees (its frame's axes the body's), flown in a climbing circle by a probe mod (cars no longer told once it asked
  for airplanes only).
- **A mod's keys chosen in the game's menus** (2026-10-17; item 14's rest, block 8b of the order): a `"key"` row of the
  tuning panel (Options > Mods): a click waits for the next key with its modifiers (input.cpp's key taken: the game
  gets no key meanwhile, the key taken kept from it until it is let go; Esc keeps the setting) and makes it the mod's
  hotkey setting, live. `sun_shafts`' on-and-off key the first. Found on the way and fixed: 1.2's pages lost a text
  set before the game made them (a page opened with no menu open waits for the pause menu): menus.cpp applies it
  when the page is made. Seen in the 1.2 and 1.0 labs (F9, F10 taken; the new key toggling the effect; Esc).
- **The game's own camera** (2026-10-17; item 9's rest, block 8a of the order): `game_camera` (its mode with the
  game's own name for it, the car it follows, its field of view and range), `game_camera_mode` (the game's
  G_Camera::SetMode, as its camera-change key: on foot behind and from the eyes, in a vehicle its six modes; only what
  the player's state allows), `game_camera_fov` (through the camera's own setters, held and put back whenever the game
  changes it, the game's own value back at 0 or the holder's unload); `camera.game`. game_build.h `cameraSetMode`,
  `cameraModeTable`, `gameCamera`, checked by check_builds.py. Seen in the 1.2 and 1.0 labs: the bonnet's, the driver's
  head's and the eyes' cameras by the game's own code, 103 degrees held through the camera's changes and getting out of
  the car, the game's 70 back.
- **Structures by name** (2026-10-17; item 24, block 9a of the order): `knowledge/structs/` (131 structures, 1412
  fields) made by `tools/kb_structs.py` from the SDK's headers (their fields named once, their offsets read from
  them), both builds' constructors (36 vtables in 1.2, 29 of them in 1.0, the actor kinds, the base classes, the
  members embedded, the sizes) and st0rm94's 1.0 fields carried to 1.2 by aligning the paired functions' memory
  accesses (639 carried, 690 left at 1.0 only); MCP `inspect` (an object's class by its vtable, every field valued
  for the build running, pointers named and followed, paths like `player.inventory` and `game.camera`, the dwords no
  field covers; a layout with no game), `kb_search` finding fields. Seen in the 1.0 and 1.2 labs alike: the player
  told as C_player by its vtable (0x63C908, 0x625878), its weapons (the Thompson's 50 and 100 rounds), its frames by
  name, its car (C_car by its vtable) and the car's C_Vehicle with st0rm94's carried fields reading in 1.2 what they
  read in 1.0 (the speed limiter's 1000.5, the throttle's ramp, the engine's timer), the game's camera and its mode.
- **Crash triage in one call** (2026-10-17; item 25, block 9b of the order): the crash filter's stack is the likely
  calls (code with a call before it, a direct call's target holding a frame above: what finished calls left is
  dropped), and beside each dump a report of what dies with the process (the stack with the mods named, the log's
  last lines, the taps' last calls, the last events, the mods, the mission), written on a thread of its own with a
  time limit; the dump again without the heaps when the full one fails (a partial copy, seen in the stand-in and in
  1.2); since 2026-10-25 a dump of a few MB (the stacks, the globals of the game's and ours, the memory around the
  faulting thread's registers three pointers deep; the heaps whole only with MML_FULL_DUMP=1: a tester's were 0.3 to
  2.3 GB); a mod's fault with its stack (log, `MOD_FAULTED`). MCP `crash_triage` summarizes the failure, named stack,
  mission, mods, recent event types and mod faults in a running game. The `details` option includes the raw diagnostic
  fields. Seen in both labs on a crash made on
  purpose (the player's frame pointer spoiled): `C_game::Tick+0x328` (1.2) and its 1.0 twin `+0x302`, called from
  `C_mission::Tick` under the loader's mission hook; in 1.0 also through `MafiaRagdolls.asi`'s.
- **Restore points** (2026-10-17; "State snapshots" from Later, block 9c of the order): `restore.save` (the game's
  SaveGameSave, whole: every actor and program of the mission and the mods' state, into slot 599, which no save of
  the game uses, then moved to `mml\restore\<name>.*`, the game's slot put back), `restore.load` (copied back, C_game's
  state set to "load": the game loop loads it at its own place; then the slot put back, the one-shot flag that skips
  the next script save cleared, RESTORE_LOADED), `restore.list`, `restore.delete`; MCP `restore` (a load returns once
  loaded, with the player); a save already in slot 599 stops them. Found and fixed on the way: a load in the same
  mission was told as the player's doing (happen.cpp's money and items compared with the frame before the load:
  MONEY_CHANGED of the whole difference, counted as spent by the statistics): `HappenGameLoaded` takes them anew.
  Seen in both labs: the freeride (the car moved back from 90 m away, the money, a spawned car gone, the mods' state,
  0.3 s), a chapter (1.0's Salieri's bar, 1.2's Old Prison: the player put back to the centimetre, the mission going on
  with its objective), another mission's point opening that mission and back; the profiles' saves byte for byte as
  they were.
- **A game folder of any name** (2026-10-17; a speedrunner's report: every start crashed in a Cyrillic folder):
  every path in the host is UTF-8 and Windows is asked through its wide functions (host/paths.cpp); the mods' own
  files reach the game's ANSI file layer through rw_data's CreateFileA link, opened by their wide path (any folder's
  name); json is dumped with the replace handler everywhere in the host (a name in the game's code page threw once);
  `draw_text` takes UTF-8 (turned into the code page of the game's fonts) and `game::TextUtf8` turns the game's texts
  into UTF-8; `mml/path.h` for mods. **Kept so** by `tools/check_paths.py` in the offline tests: no ANSI path
  function, file stream by a narrow path, `std::filesystem` or strict json dump in the host, the SDK, the mods and the
  tests. Seen in both labs through junctions named `Игра` and `Mafia ☃ 試` (the game, the mods, a mod's file read by
  the game's own rw_data); offline in the same two names.
- **Games side by side** (2026-10-17; the owner: "you must always be able to run your own copy, 1.2 and 1.0 in
  one test"): Game.exe quits at its entry when its mutex "Mafia Launcher Super Mutex Shit" exists (one Mafia on the
  machine; MafiaEntryPoint 1.2 0x5BEBE0, 1.0 0x5F99B0); the loader gives it a mutex of its folder (by its volume and
  file index: a junction is the same folder), made first thing, so games of different folders run together and a
  second game of a running one's folder quits without touching its log or bridge.json. The MCP server takes `game`
  on every tool that touches a game (a lab's build or a folder; one bridge connection a game, calls to different
  games at the same time), `game_status` lists every lab's game; `lab.py` tells a lab's game by its process's path
  (not any Game.exe). Seen: the 1.2 and the 1.0 labs launched at once into their freerides (8.7 s), two 3 s waits
  in 3.0 s, trigger_view in both, screenshots of both; offline (two folders, the same folder again, a junction, a
  game holding the game's own mutex) and mcp_smoke (`game` on a second stand-in game).
- **Trigger view** (2026-10-17; now `mods/examples/debug_views`, triggers): the mission scripts' triggers drawn in the world, a
  debug view for mission and mod authors: detectors (their command now, signal, DETECTOR_INRANGE's radii, a use
  point's reach as the Action key finds it and its menu line, DETECTOR_WAITFORHIT's boxes) and the scene's areas
  (ISPOINTINAREA's meshes, the player inside); `debug_views.triggers.list` as data. With it the SDK's `script_commands.h`
  (each command's number in both builds: `game::ScriptCommandName`, `game::ScriptOpcode`; `{` and `}` were missing
  from the table), the detectors', programs' and areas' layouts in game.h, and the host's frame of 4096 drawn items
  told when full (`draw.state` `dropped_last_frame`; the view's areas once took it whole and hid its detectors with
  no word). Seen in both labs: 1.2's Old Prison (46 detectors, 4 areas, the crowbar's "Pick up crowbar"), the
  freerides' music and district areas, 1.0's Salieri's bar.
- **Race view** (2026-10-17; now `mods/examples/debug_views`, race; `sdk/include/mml/game/racing.h`): the race of mission 6 (06-03
  "Before The Race", the autodrom `mise06-autodrom`) drawn in the world: each gate as the line between its track
  node and its outer marker (numbered, 0 the finish, the player's gate yellow), each racer as a pole with its label
  (place, name, gate, lap of 5, zone t) and a line to the gate it heads for. `debug_views.race.state` gives the race as
  data and checks the layout (each gate's midpoint against its two nodes: 0 in both builds). The racing layouts of
  both builds in racing.h (C_racing, its circuit's gates, the entrants: `racing.md`'s PC table is 1.0's; 1.2's
  differ: the gates at +0x44 in both, the entrant's gate +0x54 in 1.2 and +0x5C in 1.0, place +0x5C and +0x64, lap
  +0x64 and +0x6C). Seen in both labs in the race: 27 gates, places 1..13 with no repeat (the player 12 of 13 in
  both, the HUD's own), laps 0 of 5. The mod draws only a race whose player is named "Tommy Angelo" (the layout's
  check); outside a race nothing.
- **People, skeletons, poses** (2026-10-16; item 6, block 6a): the host keeps every `C_human` (`humans_list`,
  `human_player`), a person's skeleton by the bones' names (`human_skeleton`: 18 joints, the pelvis, the root), a
  pose written for the frame's drawing (`bone_set` in `RENDER_BEGIN`, each posed model updated once after);
  `humans.list`, `human.skeleton`, `human.pose` (held for a time). The example `mods/examples/puppet` (a wave, a
  T-pose) seen in both labs on the screen and in a scene view's mirror; offline tests with no game.

- **Mods in Rust** (2026-10-17; the order's item 10): the crate `sdk/rust/mml`. `mml::sys` is the whole of `mml.h`
  made by bindgen (`tools/rust_sys`, committed, checked by the offline tests; its layouts asserted at compile time
  for i686: MmlHost 684 bytes, MmlEvent 84, as the C side); over it a safe layer: closures for events, commands,
  hotkeys, menus' items, scripts, timers, zones and use-points (freed at the unload, or when removed), `command_json`
  with serde types, state and settings, memory, hooks, the world's actors, the game's state, the HUD's lines, sound;
  the rest through `host_fn!` (each member checked against the loader's table). A panic is logged with its place and
  raised as `0xE0525553` into the loader's fault guard (the trampolines are `extern "C-unwind"`). `mml::entry!(load)`
  makes the exports. CMake's `mml_add_rust_mod` runs cargo (`build/x86/rust`), `tools/new_mod.py --rust` makes one.
  The example `hello_rust` seen in the 1.2 and 1.0 labs (its line on the frame, a car spawned, the console's lines,
  a hotkey rebound by `config.set`, 10 reloads: 0 MB, 0 handles, 0 threads a reload, its counts kept); offline:
  the test mod `kit_rs` (typed params, errors, a timer, `post` from a thread, state across a reload, the closures
  dropped at the unload, a panic faulting the mod as a C mod's fault).
- **Everything in Rust** (2026-10-17, the same day; the owner: "everything must be possible in Rust"): the safe
  layer covers the whole host table (`gfx.rs`, `people.rs`, `world.rs`, `media.rs`, `control.rs`, `data.rs`
  beside lib.rs: passes, scene views, the camera override, the geometry, shaders, meshes, skeletons, animations,
  props, lights, effects and their hooks, sound and music, pictures, markers, menu pages, control, vehicles,
  files, models, saves, statistics, services); `mml::game` is the C++ game headers' Rust form (the builds' tables,
  the layouts' constants, Detect's signatures and the scripts' commands made by `tools/gen_rust_game.py` from
  game_build.h, racing.h, game.h and the csv, checked by the offline tests; game.h's helpers and mathx.h ported);
  the feature `windows` types the Direct3D 11 and 9 objects; `sdk/rust/mml-build` compiles a mod's HLSL in its
  build.rs (the CMake build hands it its fxc and dxc). The example `depth_pulse_rs` (depth_pulse in Rust: a D3D11
  pass, its shader from mml-build, the player's place by mml::game) seen in the 1.2 and 1.0 labs, the orange ring
  and its grid on the ground from above, 10 reloads: 0 MB, 0 handles, 0 threads a reload. `kit_rs.live` in both
  labs: 47 of 47 (the game's layouts against the host's answers: the player, his place, his model's frames, the
  game's world matrix, back1 by FindChild, the car's body and its whole state; the async parts at the second call:
  10148 and 9833 triangles captured, the particles', vehicles' and exhaust hooks called thousands of times, the
  scenery scanned); a scene view seen by a pass (427 and 430 frames), a menu page of Rust's controls built by the
  game and closed by its Back button, in both builds. Then what was left open: the offline tests fail when a member
  of `MmlHost` has no safe method (169, all covered); a call posted and not run is freed at the unload (kit_rs posts
  one in its own unload: its drop logged at each of 10 reloads, never run); the game's Direct3D 9 device from Rust in
  RENDER_WORLD (its viewport 1280x960 read, a magenta square cleared into the world's picture, under the menus, in
  both builds); `MenuItem::set` in the pause menu (the item moved from under Options to under Load Game and renamed,
  one item, its click reaching the closure, in both builds); 10 reloads of kit_rs: 0 MB, 0 handles, 0 threads from
  the fourth on (the second and third +2 and +1 threads, -2.5 and -1.2 MB, no thread in the mod's code: warming).
  `mml::game` covers the C++ game headers whole (racing.h holds only the layouts, the scripts' table its two
  lookups).

- **Both builds in Ghidra** (2026-10-18; from Later, the owner: "all the tools, organised properly", the 1.0 port and
  every service's search for "who calls, who writes" having been done by hand): Ghidra 12.1.4 pinned in
  `tools/deps.py ghidra` (its PyGhidra venv from the archive's own wheels), a project a build in `re/ghidra/` (a
  cache: `tools/ghidra_cli.py setup` makes it from the labs' binaries and the repository), a resident server a build
  (`tools/ghidra_server.py`, both builds at once), MCP `ghidra_read`, `ghidra_find`, `ghidra_write`. The projects
  carry the knowledge base's names by rank (`tools/ghidra_names.py`; the SDK's game_build.h names, which mafia-ragdoll
  also gave, kept as aliases beside the decompile's class names: `at=humanHit` is C_human::Hit), 1.0's through the
  twins, MafiaReverse's signatures as prototypes (__usercall and values of unknown types left out; 4117 of 1.2's
  4833), and the code reached only through pointers made functions (1.2 Game.exe 4258 -> 5891 functions). What is
  written goes into the project and the repository at once (names.csv, names_10.csv, annotations.csv); `forget`
  takes it back; `where` and `crash_triage` name 1.0 addresses by names_10.csv first. Tests: run_tests.py (the names
  and prototypes, with no Ghidra), mcp_smoke.py (the tools from cold servers, both builds).
- **The knowledge base for 1.0** (2026-10-18; from Later): st0rm94's names at their own 1.0 addresses,
  every one (`knowledge/game.exe/external_10.csv`, 5028, by `tools/kb_external.py`; 2288 of them have no 1.2 twin:
  1.0's own code, its menus). His export's binary is another no-CD copy of the same build (the same size, another
  MD5): 4911 of his 5098 addresses start a function in the 1.0 lab's Game.exe in Ghidra, 112 lie inside one, 75 in
  none. The 1.0 Ghidra project takes them (2801 names -> 5082), `where` and `crash_triage` name 1.0 addresses by
  them (ours in names_10.csv over them), `kb_search` finds them in `functions_10`. 1.0 has no decompile of its own
  in the knowledge base (`kb_function` stays 1.2's): `ghidra_read` with build "1.0" decompiles it.
- **Orders for people** (2026-10-18; item 26): `human.order {actor, code, act, flt, at}` (mods: `human_order`,
  `human_order_state`, in C and Rust) puts the missions' own people's commands (`ENEMY_*`) into a person's own
  program and hands him to it as the scripts' ENEMY_FORCESCRIPT does (`C_entity::ForceScript`): the game's AI walks,
  runs, follows, fights, flees and gets into cars; `human.go`, `human.follow`, `human.attack`, `human.flee`,
  `human.enter` (to the door, then in), `human.stop`, the event `ORDER_ENDED`. What the game needed that a spawned
  person lacked: the program's hand-back level (+0x60, as `C_program::Init` sets it for a program with
  instructions), and an order that never reaches END (END takes its person out of the game's ticks for good: the
  loader's own wait ends it, the code's `end` jumps there). Seen in both labs by `tests/game/test_orders.py` (19
  checks a build, two runs in a row). Then (2026-10-18) driving: `human.drive {actor, car, to}` (in as the driver,
  then the game's `enemy_car_moveto` by the road network), the named orders' outcome in ORDER_ENDED (`arrived`,
  `distance`, `seated`: the game ends a drive it gave up as one that arrived) and their `retries`; the road
  network's nearest node, `world.road` and mods' `road_near` (C, Rust). Seen in both labs: a drive of 290 m
  arrived 3.9 m from its road end, a drive asked to within 1 m ended short, was given again once and told so.
  Then (2026-10-18) a calmer drive: a car facing away from its way is backed round first by the game's own reverse
  (`start` "turn", the default; "place", "as_is"), the game's own unsticking (15 s at the chase's speed, no limit) is
  ended once the car has got 6 m away (`calm`), `speed` caps the way's speeds; ORDER_ENDED tells `start`,
  `start_angle`, `unstuck`. And `camera.game {follow: car}`: the game's own camera behind any car (G_Camera::SetCar),
  given back when the car is destroyed. Seen in both labs (`test_orders.py` drive_facing_away, `test_world.py`
  camera_follows_car: 40 checks a build).
- **Tests in the real game** (2026-10-18; item 23): `tests/game/` (`mml_game.py` a lab's game over its own MCP
  server, `run.py` the labs at once, a fresh launch into a quiet freeride of each kind a module asks, a restore
  point before each case). The cases: the orders; a car driven into a person (HUMAN_HIT, the car's hit type); a
  camera turned and given back; a prop in the hand while he turns and walks; a car made over the open river (the
  whole city); an exhaust under the elevated railway (the pipe behind, pointing back, emitting, the deck over it).
  42 checks a build, two full runs in a row in both labs. They found `spawn`'s car over water flung 315 km (fixed).
- **The 64-bit sidecar** (2026-10-18; item 19 but its first heavy user): `mml-sidecar64.exe`, started by the loader
  in a job object and started again when it ends, loads the mods' 64-bit halves (`"entry64"`, `sdk/include/mml/side.h`)
  from fresh copies (hot reload), a fault unloading the half alone. A half has the whole bridge, the game's events,
  commands of its own; the two halves share channels (shared memory, whole versions: mml.h and side.h
  `channel_open`) and textures (Direct3D 12 shared textures the 64-bit half draws, opened on the graphics bridge's
  device for the 32-bit half's passes: `gfx_shared_texture`; C and Rust). The frame's round trip measured in both labs
  by `mods/examples/side_picture`: the picture of each frame drawn by the 64-bit half 0.4 ms after the frame's start
  and shown in the same frame's pass, every frame (docs/MODDING.md "64-bit halves"). Offline: `side_test` (both
  halves, both channels' ways, 30 000 versions a second read across the processes with none torn, reloads, faults, the
  sidecar killed).
- **PhysX 5 in the 64-bit halves** (2026-10-18; item 19's first heavy user): PhysX SDK 5.9.0 pinned in
  `tools/deps.py` (its `physx/` folder and license kept), built by the x64 preset as an external project (target
  `PhysX5`: static, `/MT`, CPU only). `mods/examples/physx_crates` (two halves): crates stepped by PhysX on the
  game's own static collision (`world_shapes`' triangles cooked into a PhysX mesh, its boxes, spheres and poles),
  pushed by the people and cars around them (their collision shapes as kinematic bodies: a person's narrow sphere
  drawn out into a capsule, a car's whole hull), shown as the game's props. Both labs at once: the poses of
  2343 of 2344 frames (1.2) and 2345 of 2346 (1.0) were that frame's own step, whole 0.3 to 0.4 ms after the frame's
  start; 0.02 ms a frame on the game thread; reloads keep the pile, a fault of the 64-bit half leaves it standing
  (docs/MODDING.md "64-bit halves").
- **NVIDIA Flow 2 in the frame** (2026-10-18; item 19a's first part, the owner's ask: smoke as NVIDIA's demos have it,
  as the proof that what was never made for 32 bits goes into the game): Flow 2.2.0 (the newest; its folder of the
  PhysX 5.9.0 archive) pinned in `tools/deps.py flow` with the newest Slang (2026.20), premake (5.0.0) and DXC
  (1.9.2609) instead of NVIDIA's packman, built by its own premake through `third_party/flow/premake5.lua` (Flow's
  script under premake 5.0: its `flags` and `{COPY}`, Slang 2026's split DLLs and C++17) as an external project of
  the x64 preset; `mml_flow(<id>)`. `mods/examples/flow_smoke` (two halves): smoke, fire and steam sources (`emit`
  in front of the player, at a place, on the player's car; F10), simulated on a sparse grid and ray-marched with
  self-shadowing by Flow on Vulkan in the 64-bit half, over this very frame's colour and depth (CUDA between Flow's
  memory and the shared Direct3D 12 textures), the people and cars carrying the gas, the ground holding it. Both labs:
  Flow's GPU time 0.3 to 0.4 ms, a round trip of about 3 ms on the game thread, all but 2 frames of thousands with
  their own frame's gas; a reload keeps the sources, a fault of the 64-bit half leaves the frame without gas and
  without a wait, `mod.reload` brings it back (docs/MODDING.md "64-bit halves"; Known gaps: the first start's shader
  compile, the CPU waits).
- **pet1kk's developer tools brought in** (2026-10-18; PR 2, a standalone ASI for 1.2, not merged: a prebuilt binary,
  the game's menu files patched, hooks of the places the loader keeps): its findings checked in both builds' code
  (knowledge/notes/game.md "pet1kk's developer tools"; C_player::Hit's start corrected), then made the loader's for
  1.2 and 1.0: `human_invulnerable` / `human.invulnerable` (the game's harm not run for a person, the loader's own hook
  of C_human::Hit), `hud_game` / `hud.game` (the game's HUD hidden: DrawAll not run), `web_nodes` / `world.web` (the
  pedestrians' web, check.bin), `material_name` / `world.materials` (the surfaces' names from the game's own
  materials.def; `world.shapes` names them), game.h's distance tests' params, the web's and the items' layouts,
  `ActorTypeName`; C and Rust. `mods/examples/devtools` (kept from harm, endless ammunition, flying, a free camera, the
  field of view, the HUD; Options > Mods) and four new parts of `debug_views` (triggers: the distances the scripts
  test; `collision` as filled solids, `web`, `names`). With it: `action_held` gives an action from both its bindings,
  the settings pages laid out apart from the game (`panel.layout`) and checked offline for overlaps
  (`tests/run_tests.py` ui_tests), tabs as wide as their text, the mods' 2D drawing under the game's menus, the
  collision view a graphics pass. Seen in both labs (1.0: a fall of 16.6 m took 163.8 health, the same fall with
  `human.invulnerable` none).
- **The game's videos played by the loader** (2026-10-21; from a modder's upscaled intros that did not play, FFmpeg
  the owner's choice: knowledge/notes/videos.md): IShow's open, close and full-screen loop hooked in both builds
  (and the game's file search for a video's name), the video played with FFmpeg 9.0.2 and dav1d (an LGPL build from
  source, third_party/ffmpeg/build.py, delay-loaded from `mml\ffmpeg`): any container and codec built (H.264, HEVC,
  VP9, AV1, Bink 1 BIKb to BIKk, Indeo...), the mods' `files\` first (mp4, mkv, webm, mov, bik, avi), then the game's
  folder; 32-bit colour at the file's size, fitted with its aspect; the sound on the game's DirectSound; any key
  skips; the bridge served meanwhile (screenshots of a video). A file FFmpeg cannot play (Bink 2) is logged with its
  reason and the next tried; none, or no FFmpeg: the game's own player. `video.state`, `video.find`, `video.play`,
  `video.skip`; events VIDEO_STARTED, VIDEO_ENDED, VIDEO_REFUSED. Seen in both labs: the logos at the start (1.2's
  BIKi through FFmpeg, a mod's 1080p H.264 logo2 in both; 1.0 shows its logos for the first time on this machine),
  1.2's intro by the new game's script command (a mod's AV1), 1.0's by `video.play` (VP9), a Bink 2 file passed
  over, `video.skip`, the game's own Bink without FFmpeg. Offline: `tests/run_tests.py` video_tests. Not seen yet:
  a real `BIKk` file (Known gaps).
- **The videos decoded by the GPU** (2026-10-21; the owner: "a 4K 60 fps intro?"): host/video_hw.cpp, FFmpeg with
  D3D11VA and DXVA2 (and its own AV1 decoder): the driver asked for the codec's profile, bit depth and size; D3D11VA on
  the loader's Direct3D 11 device on the game's adapter, else DXVA2 on its own 9Ex device (the real one under
  dxwrapper's wrapper); each picture turned for the screen by the GPU's video processor into a texture shared with
  the game's device (copied through the CPU under DXVK); the CPU's path on all cores, scaled to the screen; late
  pictures left out. Measured, both labs, six 4K60 clips (H.264, HEVC, VP9, AV1, 8 and 10-bit): before, 10-bit at
  12 to 14 pictures a second and the 8-bit ones costing the game thread 7 to 8 ms a picture of upload; after, 600 of
  600 for all six, the game thread 0.5 ms a picture (the journal).
- **A crash's stack as exact as a profile's** (2026-10-21; Known gaps "Crash triage"): one reader of a thread's calls
  for the sampler and the crash filter (host/stack.cpp): walked by the frame pointers through the system's and the
  loader's frames to the first of the game's, then each return address with its call's target, read through jumps,
  the chains' `jmp [head]`, MinHook's trampolines (a detour's call of the original is the hooked function) and
  `mov reg, [abs]` / `call reg` (how today's compiler calls a hook's original). The report keeps them (`calls`);
  `crash_triage` and `crash_inspect` keep a frame only where its call leads to the frame below (a tail call's caller
  kept once a frame above leads to it: the profile too), count what they drop, and name every frame: the game's by
  the knowledge base, the loader's, the mods' and the stand-in's by their PDBs when the GUID is the dump's image's;
  the verdict counts the dump's modules in the Windows folder as the system's. The process's exit line walks the
  same way. Offline (the stand-in): crashes in the game's code, under two mods' hooks and in a mod's hook, the exit.
- **The size things are drawn at** (2026-10-23; the owner's "Bounce" video): `actor_scale` (mml.h), `actor.scale`,
  `actors.scaled`: any actor or traffic pedestrian drawn at another size around its pivot, pulsing to a beat, its
  model frame scaled for the world's Render alone so its physics and collision stay its own (an A/B drive from one
  restore point: the same within the input's timing). Seen in both labs: cars, a parked traffic car, Paulie, a tram.
  `camera.set {follow}` films any actor from its own space. `mods/examples/bounce` pulses everything near the player
  (knowledge/notes/scale.md).
- **A gamepad plugged in while the game runs** (2026-10-24; the owner: the first of the game's bugs fixed through
  the loader): both builds open their DirectInput controllers once at the start (IJoy.dll; none attached: no base at
  all), and the profile's bindings of a joystick that is not open are dropped. host/joyplug.cpp watches the HID
  device interfaces (CM_Register_Notification; a poll thread where it is missing) and, on the game thread before the
  controls' update, opens the game's joysticks again through the game's own functions when DirectInput lists a
  controller the game does not have (or has and cannot read), the profile's bindings given again: `joy.state`,
  `joy.rescan`, `joy.hotplug`, `joy.drop` (knowledge/notes/ijoy.md).
- **Mafia Fusion Fix as a mod** (2026-10-25; the owner: understand what it does from its sources and build it as a
  mod of the loader, not beside it): `mods/fusion_fix`, ThirteenAG's modules (WidescreenFixesPack d35057d, MIT) kept
  as written against `ff.h` (its patterns found at run time in the modules as shipped, `injector::WriteMemory` as
  `code_patch`, `safetyhook::create_mid` as `hook_mid`, its inline hooks as `hook`): the HUD, map, texts, menus, FOV
  (Hor+), videos and cutscene borders at the screen's aspect, the draw distance, the shadows' z-bias, the HUD's lines
  and the cursor at the screen's scale, the borderless window, the eyes' animations, the cars' scratches, the radar's
  map, the free camera, the sticks' dead zones; 15 parts, all on in both builds; its ini as live settings (Options >
  Mods), every patch and hook taken back and made again on a change (90 ms), the HUD laid out again by the game's
  own ResolutionChanged (`hudResolutionChanged`). Three of its faults found and fixed in the port (1.0's camera
  hooked inside a function, 1.0's car speed read at 1.2's offset, a tail call's z-bias read past its arguments).
  Beside it: `game_launch {"resolution": [w, h]}` (the screen's size for one run, the registry left alone), the mods'
  2D space kept 800 wide over the screen when the HUD's units are not, MinHook's threads walked with NtGetNextThread
  (31 hooks: 1.2 s to 15 ms).
  2026-10-31: enabled in the owner's 1.2 lab with borderless off to retain window resizing. Native screen-size
  changes now refresh the port's aspect/HUD/map/menu/cursor constants through its owned Apply lifecycle. Existing
  FOV/HUD controls in Developer tools > The camera verified through native controls and three resizes in both
  builds (23/23 checks, including actual pixels); no duplicate controls needed.
  Later the same day: those FOV checks proved only the stored angle, not the effective projection. Fixed the
  reported water conflict: shared SDK projection ownership protects explicit scene-view/override frusta and
  absolute held FOV; Fusion Fix refreshes native policy before views inherit it. Native actual-matrix tests pass
  in both builds, including reload/unload and saved-game loads (knowledge/notes/camera-projection.md).
- **Beautiful water** (2026-10-28; the owner: "a visual, no heavy physics"): `mods/examples/river_water` made anew.
  The wind's ripples from a JONSWAP spectrum by an inverse FFT on the GPU (three cascades, their slopes' mipmaps:
  a pixel's mean slope and the variance it cannot draw, scaled to a calm city river's slope variance); the planar
  reflection followed through its depth and blurred by that variance, streaked up and down as real water is; the
  body's absorption and scatter lit as the game lights its own; the sun's glitter (Cox and Munk's facets) out of the
  shadow map's shadows; foam at walls; the water's planes found by level and the reflection drawn for the one the
  screen shows most of, none while no water is on the screen (occlusion queries). Its settings on the game's Options
  > Mods page. A fault of the loader's found on the way and fixed: a `geom_capture` asked during a frame ended with
  that frame, empty (host/geom.cpp). Seen in the 1.2 and 1.0 labs; cost (bench, one lab, the embankment): 1.2 +8.0
  ms (the reflection 7.1, the water 0.9), 1.0 +2.5 ms. What is left: Known gaps, "The water".
  2026-10-31: added independent Small ripples (shared SDK spectral-band control) and Reflection softness
  (explicit artistic lobe-width control). Large waves can retain sharp, distorted reflections; the wind no longer
  forces the only possible material appearance. Defaults preserve the previous spectrum/softness. Native 1.0
  12 checks and current 1.2 four checks passed, plus CPU/WARP and full offline tests; knowledge/notes/water.md.
  The follow-up adds independent Wave width/animation speed, Wind fetch, Reflection strength and native RGB
  controls for body/absorption colors. Shared SDK lengths keep FFT dispersion, slopes and geometry sampling
  consistent; integrated phase avoids jumps when speed changes. Shared panel kind `color` stores one #RRGGBB
  setting. Waves/Material/Lighting tabs; previous settings/default behavior preserved. Native 15 checks EACH
  build plus CPU/WARP and full offline suite pass (build/water-controls-20261031).
  Subsequent visual-reference iteration is IN PROGRESS: the owner rejected the uniform blue candidate despite
  passing tests. Reduced UI to two tabs/12 rows, refitting wave energy, directional Fresnel/radiance filtering,
  painted-sky brightness, crest foam and reflected ray tracing. See JOURNAL and build/water-reference-20261031.
  Do not claim reference appearance achieved yet; compare images directly, then finish native/performance checks.
  2026-11-01: owner accepts wave geometry but rejects lighting/reflection/sun glitter. Architecture audit found
  finite camera-dependent environment coverage, uncalled direct-sun BRDF, broad painted-sky amplification and
  uncoupled body scattering/double exit transmission. Native frozen-wave, DLAA-off pitch/sun evidence recorded.
  Replacement design and ordered acceptance gates: docs/WATER_LIGHTING_ARCHITECTURE.md. Preserve wave geometry;
  implement directional environment/valid hits, direct sun, then coupled volume transport.
  Approved rebuild IN PROGRESS: an intermediate lighting preview is installed in both labs. Sky-only native
  scene views and the optional C/C++/Rust capability query pass 15 native checks per build plus actual WARP
  coherent-cube/reset tests. Water now samples world sky directions, a separate Beckmann/Smith finite-disc sun
  and coupled homogeneous scattering with exit transmission once. Actual WARP optics and 15 native controls/
  pixels/reload checks per build pass. Wave geometry and owner settings remain unchanged. This is not the full
  fix: objects still use legacy planar queries; world geometry/material coverage with same-frame moving
  occluders (including the barge), visible dark surface streaks, reference acceptance and cost remain pending.
  Evidence/backups: build/water-lighting-rebuild-20261101. Owner offered to review this intermediate appearance.
  Owner REJECTED that preview: black streaks, white edges, pitch-dependent bright waves and a red hull-colored
  patch behind the barge. Follow-up build/water-artifacts-20261101 reproduces negative-depth hull hits in WARP
  (fails before/ passes after validity fix). Camera-dependent ShoreWeight and discarded downward reflected rays
  also need architectural treatment. The painted cloud opening cannot be replaced by an assumed point sun.
  No new visual acceptance or completed world-geometry service is claimed.
  Partial hull-depth/shore validity and image-driven cloud-opening emitter corrections are now installed in BOTH
  labs (9EB96D6C...); the owner reports partial improvement, not acceptance. Camera-independent triangle/TLAS
  query core passes actual WARP tests including moving occluders and explicit incomplete coverage. Native draw
  source ABI (C/C++/safe Rust, UV/prelit colors/material states/posed buffers) passes 11 source/lifecycle checks
  in BOTH labs (12 checks each after exact native mip transfer was added). Original material texture bytes/mips
  now transfer to D3D11 without scene-image sampling. Complete native scene/material snapshot and production water integration
  remain IN PROGRESS; the current water still uses the legacy finite object image. No added tuning sliders.
  Explicit unculled native mesh preparation now passes 16 collection/context/pose/fault checks in EACH lab.
  Fixed native buffer publication and LOD-selector side effects; all CPU packets read, including after 1.2
  pitch/yaw changes. Real sector-lit buffers, no rasterization, inactive streaming/unsupported
  geometry reported as unknown. Pitch/yaw preserve the source geometry hash; off-camera prop FOV/move/removal
  pass. Full copy remains 38.8ms, metadata-only 10.2ms including diagnostic work: immutable geometry caching and
  same-frame instances are next, alongside ray-hit material evaluation and production integration.
  Targeted wave-visibility correction now installed in BOTH labs (896F21FA...): downward reflection rays
  can hit/re-reflect from the actual FFT water field; fine back-facing normals trigger a front-surface query
  instead of a zero-light material. Native A/B pixel tests pass 5 in EACH build, identical wave phase/shape:
  nearly-black ROI pixels 8,923 -> 591 (1.2), 15,553 -> 233 (1.0); flat-water radiance retained within one byte.
  This is a bounded height-field/two-additional-bounce approximation, not a complete folded-surface path tracer.
  Native low-water cost is about +5ms GPU in 1.2; acceleration remains needed. No new artistic settings.
  The object query is STILL the finite legacy image: city disocclusion/material integration is not completed.
  Owner accepted the black-band fix and requested the completion plan: docs/WATER_REFLECTION_PLAN.md records
  28 small gated steps, with early native hit/color checkpoints, material/streaming/lifetime coverage, caches,
  production cutover, cost and spatial/DLSS acceptance in both labs. The checklist is pending, not a delivery claim.
  Owner questioned software tracing cost: added prerequisite step0, an early hardware DXR capability/prototype
  and end-to-end comparison before committing production traversal to D3D11 software. Existing software query
  remains the correctness reference. Current slow water does NOT yet execute that object BVH; wave marching,
  material/tessellation work, the old scene view and synchronization need separate measurements.
  LATEST owner decision supersedes hardware-first: the CURRENT OVERALL WATER LOOK is accepted; first finish
  reflection correctness, then restore the missing water shadows, and ONLY THEN optimize. Plan now records
  explicit A/B/C order, shadow steps S1-S6, deferred hardware comparison O1 and image/motion regression gates.
  Preserve waves/color/foam/highlights/lighting/filtering; an FPS gain cannot justify an unapproved quality loss.
  Reflection block started: steps1-18 completed (repeatable native cases in both builds, actual missing-source
  inventory, docs/SCENE_RADIANCE_SNAPSHOT.md contract, coherent SDK GPU upload and native CPU/GPU hit diagnostics:
  14 checks per lab, off-camera depth layers/move/remove/camera invariance). debug22 exposes missing regions;
  Initial1.0 streaming gaps are now closed by step14's owner-scoped native block residency. Added a diagnostic capture clock;
  accepted shader code and normal optical parameters unchanged. No world-object reflection cutover yet.
  Native texture pages, stable primitive attributes and encoded/prelit material reconstruction now pass both
  builds (including real hull/tree/house/bridge samples). Step10 alpha/sidedness passes WARP,224 native D3D9
  comparisons and both labs' real fence hole to a deeper material (0.049952 ->10.751377m).
  Ordered blending, current instances, required billboard/SMMR deformation and independent streaming now pass
  both builds (steps11-14). Step15's explicit raw colored reflection preview now passes native bank/actual-barge
  captures in both builds; shader resource bindings exclude old image colors/depth. Full-copy preview is slow,
  explicitly diagnostic; normal water still uses the legacy image until18. Subsequent cache/publication
  work16/17 must preserve current source data, accepted optics and coherent owner/device/scene lifetimes.
  Step16 owned content caches now pass native9/lab plus current WARP/native-texture mutation tests. Complete
  current vertex/index/UV/prelit/mip validation precedes immutable reuse; no pointer/TTL assumption. Step17
  is next: broad1.0 repeated texture-page allocation fails with E_OUTOFMEMORY and skips the water pass.
  Dark triangles in that case are exposed underwater geometry, as the owner identified, not reflected objects.
  Step17 now passes that broad allocation repro: unchanged GPU payloads share by exact current owned bytes/
  texel identities, current instances/constants still publish coherently. Page staging is sized once and old
  CPU scene leases retire. Native continuous10/lab + pose/geometry32/lab and full offline checks pass; source
  validation remains expensive and optimization is deferred. Next18 is the normal-material world-query cutover.
  Step18 complete: normal per-segment world material installed3804791D... both, native-normal-v1 inspected8
  frames/lab plus current instance/pose32/lab pass. Resolved-camera region7/lab and complete prior residency
 12/lab pass; current host offline ALL PASSED. Finite total object path600m, no projected-depth object lookup
  or silent old-image fallback. LOD0/unfogged native colors remain20/21; projected shore and old capture19/23.
  Next19 is a local world-geometry waterline constraint, preserving accepted waves beyond contact.
  Step19's first nested BVH prototype6D4B4530... failed the native barge gate: bridge late/off exposed the
  underwater geometry. Exact local CSR candidate bins now pass the CPU/WARP distance/publication gate;
  Step19 complete: CSR native bank/FOV/actual-barge cases pass both; compact-loop0ECC4EBF... installed both
  fixes the1.2 barge-down shutdown (same3 inverse/7 refinement steps,96 search steps, rays and bounces).
  Normal PS/DS use current world contact with no projected shore depth; native down frames inspected both.
  Full spatial25 and production frame cost remain pending. Next20 is per-hit filtering/virtual observers.
  Both labs restarted after shutdown, original owner settings checkpoint retained.
  Owner override 2026-11-04: make the accepted-looking preview usable before resuming step20.
  Both labs now run the same 14 accepted shaders with wrapper-verified texture revisions and reordered
  texture-page reuse. Live 1.2 upload can fall from about120 MB to43 MB/frame, and held bank snapshots
  reuse11 buffers with64 bytes uploaded. Native source preparation and geometry reads still dominate
  the CPU, and the bank view also reached178 ms in the water surface pass. Lab usability remains open.
  The owner subsequently resumed step20 and deferred final motion acceptance. The focused GPU gate now
  checks the actual water material provider's per-hit mip and alpha selection. The isolated wave/object
  path initially compiled alone in23.67 s. The new production split compiles in2.22/24.20/4.84 s
  and renders water in both labs with the actual hit filter. Final motion and frame-cost gates remain open.
  Separate PS/CS diagnostic entries remove the remaining shader build timeout. The standard x86
  mod target builds and AD227F37... is installed and running in both labs.
  Optimization is now authorized with fixed resolution and visual quality. Normal water skips the obsolete
  mirror-camera render. The world query reuses slab reciprocals and avoids retracing a proven prefix.
  Vertex/index updates skip read-only unlocks and byte-identical plain writes. Stage timings separate
  ray preparation, transport and composition. Remaining costs include repeated native scene collection,
  the game shadow pass and synchronization in the D3D9 bridge. See the 2026-11-04 journal measurements.

## Dated ragdoll follow-ups

The entries in this block retain their investigation dates and explicit fixed/open status. They are not
all pending work. Current priorities follow under "Next"; STATUS.md records the cumulative handoff.

- **Car explosion occupant handover (2026-11-22, fixed for native seats):** the charred skin
  binds to its current bones, using the native death pose for new bodies. An existing seated
  rig carries its pose, motion and seat anchor into the wreck. Both labs passed the front-seat
  Bolt-Thrower and Masseur Taxi fixtures. The owner accepted the small remaining taxi sill-edge artifact.
  Port 0.1.51 extends the native handover to bodies landing on a seat. Bodies in the footwell still lack
  a native seat.
  See [the handover investigation](../knowledge/notes/car-explosion-live-occupants-20261122.md).
- **Convertible seat transitions (2026-11-22):** with port 0.1.51 a dead native human frees the seat on
  physical exit and can claim a free seat after settling on it. The engine reads that seat for explosion and
  Action. Both labs covered the four combinations on an open Lassiter V16 Roadster. Traffic roster drivers
  and pedestrian models still use their existing paths. Those paths need native actor ownership before they
  can participate in these transitions.
- **Body across a car door (2026-11-22):** port 0.1.52 checks the physical torso along the entry path.
  The same Action uses the existing physical pull, then seats Tommy once the body is clear. Both labs
  verified the police Tudor doorway and a body beside the car outside the entry path.
- **Human animation-to-physics handover (2026-11-22):** port 0.1.55 reads bulk speed from native
  locomotion, fall and carrier channels. Animated position differences cannot add whole-body speed.
  Both builds checked consecutive hits during car exit, running, falling and a moving car.
- **Body across both front seats (2026-11-22):** port 0.1.55 checks the two doorway paths independently
  of the victim's assigned native seat. Lab replays passed. The owner then reported entering occupied
  seats through both doors in live play. See the open car-entry issues below.
- **Dead traffic driver disappears in a car explosion (2026-11-22, fixed):** native pooled traffic
  frames disappear with the old car. The port keeps the simulated body and uses a charred prop
  driven at its physical joint positions. The same body serial survived in both labs.
  See [the traffic case](../knowledge/notes/car-explosion-live-occupants-20261122.md#traffic-drivers).
- **Frozen silhouette in blast scorch (2026-11-22, fixed):** the loader's native blast bake excludes
  deformable meshes and reaches nearby dry ground. Both builds verified the static-only geometry and
  retained the ragdoll through a full traffic-car explosion.
  See [the scorch investigation](../knowledge/notes/car-explosion-live-occupants-20261122.md#frozen-silhouette-in-the-blast-scorch).
- **Airport shotgun misses (fixed 2026-11-09):** the capsule terminal mid-hook's entry altered EFLAGS before
  saving them. The native branch rejected living candidates after any capsule registration. Reserving the
  return slot with LEA preserves the flags. Same-save replay went from zero hits with active capsules to
  1/1 single and 10/10 shotgun hits. Native living hits and corpse palm hits passed in both builds.
- **Ragdoll interaction boundary (2026-11-09):** only dead actors publish bullet capsules. The car receives
  solver velocity changes only after a solid ragdoll contact in that step. Pedestrian movement keeps native
  sweep results, including world obstacles near moving cars. The dedicated car-hit correction and animated
  proxy fallback remain. Verified drive with zero mod delta on a clear path and real reaction on body contact
  in both builds. Installed and restored the live airport mission in W:/Mafia10Fixes.
- **Softer car response to loose bodies (2026-11-22):** port 0.1.50 kept solid contacts and reduced
  upward and angular reaction on the car proxy. The generic grounded-body and moderate truck fixtures
  passed. Installed live in Mafia10Fixes. The owner is testing their high-speed Thunderbird case.
- **Sideways pedestrian seed after a crowd strike (fixed 2026-11-09):** overall velocity now comes from
  consecutive samples of the native pedestrian position. Bone animation only contributes relative motion,
  with zero net linear momentum. A 20 cm pose jump no longer seeds a 12 m/s launch. Both builds passed the
  pedestrian handover and car-hit regressions. Installed in Mafia10Fixes. The exact crowd route and native
  collision box versus Jolt wall geometry have not been replayed.
- **Garage blast sequence and delayed recovery (fixed 2026-11-09):** a nonlethal blast moved Enemy1 via the
  mod, so the next native blast left him alive and `detector_energy` never armed the car transfer. Living NPCs
  keep native blast reactions. The original script now transfers `forVfor4` with Tommy seated in the 1.0 replay.
  A quiet supported knockdown can hand off to native get-up even while Jolt is awake. Verified in both builds.
- **Rare ragdoll car hard stop during dodge (owner, 2026-11-08; deprioritized 2026-11-22):** reported once at low speed. Controlled
  free-street dodge/strike did not reproduce it; a separate apparent reproduction was the native curb, confirmed
  without the mod. Bounded hard-stop telemetry records native speed change, Jolt contribution and nearby
  pedestrian animation/proxy gap if it recurs.
- **Get-up root-motion continuity (fixed 2026-11-08):** reproduced nearly four metres of visible displacement
  after a successful one-frame fit. Rebase the native cached TCK trajectory and discard the obsolete fall's
  root-track cross-fade; expanded 20-assertion block passed in both builds. docs/RAGDOLL_PORT_REVIEW.md.
- **Ragdoll port parity (owner, completed 2026-11-08):** staged current-pose get-up, owner cancellation,
  pedestrian grid following, reference car impulse location, solid striking hull and measured hull/capsule
  fallback through native vehicle-hit handling. All 18 focused assertions passed in both builds serially;
  missing-native-proxy taxi-wave contacts also passed in both. Final binaries installed and checked in
  W:/Mafia10Fixes with original D3D8. Evidence and scope limits: docs/RAGDOLL_PORT_REVIEW.md.

**The goal** (the owner, 2026-10-14): a toolkit strong enough for whatever mod a user can think of, written by another
agent. The measuring cases span the range: engine-deep mods (**a ragdoll, shader water, realistic smoke, VR**) and
gameplay mods (**fishing, skateboarding, a working airplane, achievements**). This repository ships the shared
services and examples, rather than promising finished versions of every measuring case;
the ragdoll port now lives in the separate mafia-ragdoll-mml repository. The original mafia-ragdoll has a
ragdoll (Jolt), water and smoke (a Direct3D 11 bridge, PhysX 2.8.4, NVIDIA Flow) on its own host;
its code remains the reference for what several services below must do
(its `src/`, read only). Every service lands with an example mod (`mods/examples`), a section in
`docs/MODDING.md` and its offline test, and is seen working in both labs, 1.2 and 1.0, before it is done (the
builds' decision; AGENTS.md "Builds"). Each item names who needs it (R ragdoll, W water, S smoke,
V VR, F fishing, K skateboard, P airplane, C achievements, A the agents themselves) and its reference.

## Next, by importance

- Hf1 x64 [Win32 mod compatibility](COMPAT32.md) and SDK coverage.
  Original C, C++ and Rust mods worked in an installed Hf1 session.
  Worker failure isolation passed in the stand-in. Mixed sidecar
  channels, weather, exhaust, basic body and grip providers and dropped
  weapons passed on Hf1. Road seats, animated car entry, entry veto
  and transport shots also passed on both ports and through the worker.
  Traffic driver death, shot identity, driver handover, dog hits,
  support masks, corpse collision and projectile providers passed on
  both engines and through the worker. Hf1 passed native mid hooks
  and both Sniper Lens clients. Both SDK clients passed the controller
  query, mute lifecycle, city residency, texture prefetch and audit checks.
  Native Hf1 passed scene collection for boxes, disks and billboards.
  Both clients passed CPU pose comparison, GPU draws, release and reload.
  Both clients passed [native prop handoff](../knowledge/notes/hf1_prop_dynamics.md),
  walking contacts, casing batches, reload and live weapon ejections.
  All 333 Hf1 function slots and 43 events are registered. Continue
  to check the Win32 subset separately. The 24 process-local entries
  require native consumers. Verify physical effects with a bound wheel.
  Check the pedestrian crowd filter before native part selection.

- Hf1 x64 [scripted vehicle exit](../knowledge/notes/game.md#hf1-villa-passenger-exit).
  Retire obsolete vehicle actions on a successful forced exit. Recheck
  the standing jump after profile 4 save 275, a real throw, normal seat
  changes and rejection paths. Reproduced with FPS and load acceleration off.

- Hf1 x64 variable-rate simulation. Exercise each native input, simulation
  and draw iteration at its own elapsed time, down to 500 microseconds.
  Remove per-frame assumptions in native systems, validate motion, contacts,
  vehicles, scripts, cameras and time scaling. Keep the four independent
  loop sites and the inventory in [FRAME_PACING.md](FRAME_PACING.md).
  Interpolating additional views over a 16 ms simulation was ruled out.
  Include constant and changing intervals, all phases around automatic
  direction changes, and entry from a menu into a recorded sequence.
  Compare actual camera poses, input, weapon and script events in game time.
  Keep the glass, debris, movable props and authored rigid-body tests.
  Check impact distance, simultaneous projectiles and contacts with cover.
  Verify the vehicle impact emitters with steps shorter than a millisecond.
  [Loading](MAFIA_RE_X64.md#shared-loading-service) remains independent.

- **Driving telemetry and assistance.** The [trajectory baseline](VEHICLE_PREDICTION.md) covers both builds and
  measures short-horizon error around acceleration, braking, steering and a vehicle impact. Extend coverage across
  cars and speeds. For a manual-gear advisor, verify native ratios against real upshifts and downshifts, then compare
  recommendations offline. For a steering advisor, add road geometry and measure fast cornering and contact cases
  before exposing a runtime forecast to mods.
- **Fair Play race opponent.** The [steering prototype](RACE_STEERING.md) drives the opening sector through the
  first tight turn in both builds using recorded native opponent paths and preview braking. The clean countryside
  benchmark now has a 74.43 m asphalt sector, native grass contact validation per wheel and repeatable simulation timing.
  The solo 1.2 circuit has a native Brubaker flying-lap baseline of 108.839 s over 46 ordered gates, with zero
  grass contacts. Its Rust runner captures vehicle calibration automatically and displays the projected path
  and pavement limits from the game. The Fair Play CUDA runner optimizes over the native asphalt corridor,
  ranks flying laps between the ordered finish-line crossings, and qualifies four-wheel materials on the CPU
  and in the game. Local pace and tangent-matched line repairs reduced Brubaker's native flying lap to
  98.150 s. The [Fair Play baseline](RACE_BASELINES.md#fair-play-circuit-2026-11-29) records the fixed-sector
  split and steering comparison. Accumulate all loaded material violations across native wheel solves.
  The manual race HUD now accumulates native wheel-solve contacts, distinguishes grass from other
  non-asphalt material, and exposes interpolated lap time, live speed and ordered gate progress.
  Ghost playback requires recorded body orientation, wheel motion and the matching live car's geometry
  for both the first and subsequent ghosts. New Fair Play receipts include the necessary native trace.
  The [TrackMafia importer](RACE_STEERING.md#archived-trackmafia-comparison-ghost) can show the
  archived 78.865 s lap beside the manual reference on the same timing-line clock.
  The 80.091 s manual benchmark permits kerb contact. The Fair Play runner can pass the
  same surface policy to gate surveying, Rust CPU, CUDA and native wheel qualification.
  The 86.196 s modeled candidate used that policy and failed native qualification on dirt
  road after gate 36. Rust now checks the flying-lap finalists on three independently
  settled releases. Retain different viable continuations for native replay and measure
  how often the model shortlist qualifies on new releases.
  The three-release search produced an 88.149 s native lap with the 1,000 m run-up.
  The first tight sector still spent 4.080 s on service brake versus 1.600 s in the manual
  witness. Base steering limits on the calibrated tyre and surface response and compare
  approach, brake onset and exit control together through the next bend.
  Prioritize pace-limit and pedal-release trials at low edge intervention when the simulated route
  can carry more speed, and retest them on the shared point-to-point and flying-lap paths.
  Measure first-window alternatives independently of the eventual winning continuation. For tighter
  sections, move the initial branch point before the braking onset and compare entry and exit states
  with the line, service brake and throttle varied together.
  The shared windows now physically replay a third candidate through the next surveyed gate,
  including candidates with sustained throttle and a later brake. The initial quality gain is
  small on Fair Play and countryside. Expand control and line exploration ahead of the remaining pace limits.
  A Fair Play refinement from the 94.324 s plan ran a clean 93.435 s in the 1.2 lab.
  The search-release forecast was optimistic by 1.662 s on that native attempt. Qualify the
  flying-lap shortlist across independently settled releases before promoting its estimated gain.
  The flying-lap CUDA search now varies spatial pedal and gear schedules alongside line and target pace
  using the shared point-to-point policy representation. Two joint searches produced a 90.076 s native lap
  for Brubaker. Trace-guided later braking lowered the native lap to 88.817 s. The fixed-budget search trial
  reduced upload volume but left time to a matched-quality lap open. Reuse the state through the braking approach
  when action-only candidates share the same prefix. The 1,000 m cold survey and calibrated initial
  geometry and speed seeds reached a 97.258 s native Brubaker lap against 108.830 s on the same survey.
  A single continuation batch matched the run-up to the timed-lap approach and raised start speed to 193.4 km/h
  at 96.697 s native. The first flying window now extends into the run-up by the
  modeled braking distance and the controller's wheel preview. Verify whether the
  wider window finds better start and first-sector states on matched searches.
  The point-to-point and flying-lap entry points use the same overlapping
  gate-window optimizer. The flying-lap clock places gate zero at the first
  crossing, using the full run-up to establish the entry state on each rollout.
  All seven windows ran on the kilometer survey. The selected native Brubaker
  plan finished in 92.105 s with recorded asphalt checks passing.
  Native replay now pauses and resumes through the Esc menu in both builds.
  The focused Brubaker benchmark selects separate brake pressures within
  the first tight turn and passed the requested interval in 9.573 s.
  The per-tick continuation verified all 288 saved brake commands in Mafia
  1.2 and finished the same sector in 9.535 s with the revised exit line.
  Gate windows test alternate apex stations and entry/exit sides with
  coupled controls. An apex branch must improve the complete qualified
  route before it can displace the current winner.
  Brake reduction and later-braking trials require a new continuation
  line and action sequence through the affected corners. Compare the
  complete route from a matched state. Verify the revised cold search
  on Fair Play and a different car and route.
  Use failed releases to seed local continuation repairs before
  pruning a promising line. Record the number of repaired candidates
  that qualify and the native time of the selected policy.
  Recompute every Fair Play run-up from a stationary release. Compare
  crossing speed and the first section with the owner's native trace.
  Run-up elapsed time is diagnostic. Cache reuse remains gated on a
  higher matched native crossing speed and a usable continuation.
  The independent full-power approach revision found a clean 90.154 s
  native lap in 287.625 s including calibration. Its selected plan
  crossed the line at 189.496 km/h. The fastest clean modeled opening
  reached 194.983 km/h. The native 198.181 km/h entry benchmark and
  the sub-80 s lap within five minutes remain open.
  The entry floor now follows complete matched-release simulations.
  Verify the native timing and wheel material after the preflight
  continuation repair, and measure whether changes to both the line
  and steering authority improve the binding-angle sections.
  Live snapshot recovery applied one correction at tick 4704 during
  a clean 89.171 s lap. The correction took 14.894 ms and the capture
  recorded no recovery errors. Repeat this result on fresh plans.
  An earlier qualified cold lap ran 89.903 s after 281.269 s of search
  and calibration. Its native line speed was 189.249 km/h. The
  separate 194.991 km/h opening passed four timed gates and then
  failed the full-lap wheel material check.
  Compatibility-based joins found a clean 90.664 s lap at
  194.985 km/h on the line. Exit-speed screening raised the best
  qualified native entry to 196.212 km/h with a 94.494 s lap.
  The extended outside-position search holds the qualified native
  line-speed record at 197.751 km/h. The first alternate finished
  in 86.820 s after 553.862 s of search and calibration. The
  diverse standing approaches and combined circuit windows
  raised the five-minute search record to 86.129 s at 196.683 km/h
  after 279.606 s of search and calibration. The extended timed power-loss
  comparison set the native lap record at 84.419 s after 548.720 s
  with 196.901 km/h on the line. Both native acceptance targets
  remain open.
  The paired cold rerun with the current state-based continuation
  solver gave 87.396 and 84.445 s natively within the five- and
  ten-minute planning budgets. It screened more candidates than the
  archived cold benchmarks at both budgets. The archived laps were
  faster by 1.266 and 0.026 s respectively.
  The owner requested a continuous refinement run on existing
  verified policies. Its first round ran 82.679 s natively,
  cutting 1.740 s from its starting policy, and the second
  round started automatically. Track the native leaderboard
  independently of the cold-search acceptance targets.
  On the RTX 3070, screening the same 1,024 standing-release policies
  in one CUDA dispatch was 2.8–3.0 times faster than batches of 384,
  with identical results. Widen sparse timed windows within their
  time budget. Separate native calibration from offline CUDA search
  so search can overlap the preceding policy's native validation.
  Pace CUDA to a 50% duty cycle during validation. The first complete
  concurrent round ran 40.15 rollouts per wall second, with 42.8% of
  native validation spent in search kernel and synchronization time.
  Track frame times, throughput and native qualifications over longer
  runs. Investigate the game-thread hitch while arming the controller.
  The stopped continuous run reached 80.650 s by attempt 57. A
  gate-matched audit localizes the largest gap to the middle linked
  sequence. Rebuild pace and geometry together, qualify the exit
  before the full lap, and give faster legal exits a downstream
  repair when they fail later. Measure the resulting split gains,
  matched laps and native result on different vehicles and routes.
  On Brubaker, the first protected repair pass retained one faster
  intermediate split and generated 18 later repairs. None qualified
  at the linked exit. Use the measured entry state, including yaw,
  speed and gear, to solve a reachable successor before trying a
  new whole-lap promotion.
  The state-based handover retained 108 faster legal intermediate
  passes on Brubaker. Multiple entry states and a second wave from
  the best legal trajectory produced 36 compliant exits. The best
  combined split was still 0.052 s slower than the incumbent.
  Improve the reachable set at the intermediate gate and compare
  trajectories under the same wheel material and full-lap tests.
  The shared inward-preview proposal qualified CUDA prefixes on
  Brubaker, Falconer, and the Countryside Bolt-Thrower. It produced
  no full-route gain attributable to that proposal and was reverted.
  Generate linked turn-in, pedal profile and reachable exit state
  together earlier in cold search. Compare driven position and
  speed at matching sections and the full-route time on both
  standing routes and flying laps.
  The opt-in joint cold solver now searches overlapping gate windows
  with simultaneous lateral shape, steering and pedal proposals.
  Compare its complete matched-release exports and native results
  before replacing either legacy search entry point.
  See [minimum-time driving architecture](JOINT_RACE_ARCHITECTURE.md)
  for the control-state formulation, multi-fidelity CUDA search and
  the offline motion audit required before another live trial.
  Follow the [autopilot development plan](AUTOPILOT_DEVELOPMENT_PLAN.md)
  for component replacement, native qualification, parallel scheduling,
  RT and Tensor integration, and live traffic control.
  Use the matched Fair Play launch and contact failure alongside the
  independent straight-line weaving regression when qualifying the
  first replacement slice.
  The equal-output accelerator audit found an OptiX gain on static
  batches and a ray endpoint mismatch. Validate the matching query
  semantics and the end-to-end rollout cost before deployment.
  Keep Tensor pruning experimental until it preserves the full-model
  winners on independent fixtures.
  Compare OptiX surface precomputation, Tensor manoeuvre proposals and
  reuse of verified continuations on the first linked section before
  scaling them to complete routes. The offline 1 m single-triangle
  surface map matched exact CUDA ray outputs on all three fixtures and
  improved large batches consistently only on Forest. Keep the indexed
  CUDA path in the rollout pending a map with a consistent gain and
  verified material and native contact semantics.
  The first paired proposal trial found better short-window asphalt
  completion rates with correlated coefficients on all three routes,
  at similar yield with FP32 and Tensor decoding. Test these proposals
  across successive linked windows with measured clearance and
  independent releases before changing the driver.
  The guarded lab probe delivered 43 selected service-brake commands
  on the next physics step across all three routes using saved policies.
  The opt-in 64-bit Rust/CUDA worker delivered one revalidated correction
  per route to the native brake actuator. Each route rejected a late
  response and continued through a dropped request. Separate native
  stall tests stopped all three cars on allowed wheel materials.
  The isolated [actuator audit](JOURNAL.md#2026-12-01--isolated-native-actuator-audit)
  delivered all 45 native probes across the three Mafia 1.2 routes.
  The shared Rust/CUDA model now reproduces the launch-latch freeze.
  Native release snapshots supply previous speed to Rust and the live
  CUDA scorer. The [Rust/CUDA body audit](JOURNAL.md#2026-12-01--continuous-body-clearance-in-rust-and-cuda)
  matches the native triangle hits and clear sweeps on Forest and
  Countryside using exported hull spheres and scenery. The
  [Forest box and seam audit](JOURNAL.md#2026-12-01--box-and-seam-clearance-with-optix-candidates)
  validates the tested bridge geometry. The
  [OptiX corridor benchmark](JOURNAL.md#2026-12-02--optix-body-candidates-across-three-route-corridors)
  matches the exhaustive CUDA bounds on all three surveyed routes.
  The [batch-size comparison](JOURNAL.md#2026-12-02--optix-batch-size-and-submission-count)
  measures the effect of merging ready queries and preserving spatial
  locality. The [resident contact comparison](JOURNAL.md#2026-12-02--resident-body-contact-pipeline)
  compares sparse OptiX and indexed CUDA with a shared exact contact
  kernel. Indexed CUDA led in both tested query orders. Qualify geometry
  coverage and forecast drift before candidate scoring. Set live batch
  dispatch from measured tail latency under native rendering. Carry absolute
  commands into the live scorer and exported plans.
  See the plan's [open control restrictions](AUTOPILOT_DEVELOPMENT_PLAN.md#open-control-restrictions).
  Full-route selection in the joint experiment ranks all configured
  releases on CUDA before Rust confirmation. Audit the rejected field,
  search depth at equal budget, the nominal-only prefix beam and the
  live worker's progress score as part of the
  [cold-search scale-up](AUTOPILOT_DEVELOPMENT_PLAN.md#3-scale-cold-search-across-the-cpu-and-cuda).
  The [CUDA checkpoint audit](JOURNAL.md#2026-12-02--shared-cuda-rollout-prefixes-across-releases)
  preserved the Forest winner across seven releases. Keep the
  experiment out of default screening and measure legal finishes per
  second alongside replay savings before routing traffic to it.
  The [matched-width profile](JOURNAL.md#2026-12-02--cuda-rollout-timing-and-rust-confirmation)
  measured the full-replay tail separately and checked deferred Rust
  confirmation against the entire frozen field. Compare independent
  result delivery and confirmation queues at equal end-to-end budgets.
  The [independent delivery audit](JOURNAL.md#2026-12-02--independent-cuda-rollout-delivery)
  checked CUDA streams and release-priority Rust workers on frozen
  fields. Use their timing and winner checks in the end-to-end search
  comparison, including checkpoint setup and the full replay path.
  The [survey-only cold run](JOURNAL.md#2026-12-02--cold-search-from-the-three-full-surveys)
  adds queued Rust verification to full-route CUDA search. Countryside
  uses its route-specific contact survey and diversified seed lines.
  The [live search viewer](RACE_STEERING.md#live-search-viewer) shows
  contact triangles, candidate guides and CUDA outcomes at batch boundaries.
  It can inspect the Rust-simulated body and wheels and replay the recorded
  search timeline.
  The [first native drives](JOURNAL.md#2026-12-02--first-native-drives-of-the-survey-only-plans)
  reached every gate on the first attempt. A separate Countryside
  release exposed a contact and paved-surface failure before gate 13.
  Fair Play ran 98.854 s, within 23 ms of the same-release model and
  18.764 s behind the manual benchmark. The [pace audit](JOURNAL.md#2026-12-02--cold-policy-pace-and-brake-attribution)
  found the bulk of the time loss at lower realized speeds. It verified a
  planned brake pulse before timed gate 23 and reproduced an earlier
  complete policy in 85.980 s on the same nominal model release. The
  [linked gate 22–26 refinement](JOURNAL.md#2026-12-02--fair-play-timed-gates-2226)
  widened the search to freshly generated guides with independent control
  commands. It cut the section from 11.132 to 9.599 s at an identical
  model entry. The separate native full-lap drives took 98.770 and
  97.033 s with all gates, allowed wheel surfaces and no body hits.
  The [whole-route comparison](JOURNAL.md#2026-12-02--whole-route-pace-priorities)
  shows a slower split in 38 of 40 timed intervals after that refinement.
  The [independent-control field](JOURNAL.md#2026-12-02--shared-control-field-and-longitudinal-audit)
  widened command coverage, added straight steering proposals and
  exported an explicit gear request. The three-route 75-second
  comparison initially retained the baseline default.
  The [longitudinal control follow-up](JOURNAL.md#2026-12-02--independent-longitudinal-controls)
  extends shared feedback, flying continuations and Tensor coefficients.
  The live Rust/CUDA command contract now carries releases and gears on
  the observation tick clock. Native 1.2 tests passed independently
  on the three actuator fixtures and verified next-tick CUDA delivery
  in the two rural labs. The independent field became the default after
  complete native runs on all three routes. The [75-second cold comparison](JOURNAL.md#2026-12-02--cold-search-batch-scheduling)
  measures full-route-first refinement when matched seeds are available,
  a wider feasibility search when needed, and CUDA block widths that
  keep sparse fields moving. The [long-budget comparison](JOURNAL.md#2026-12-02--cold-search-returns-at-five-and-ten-minutes)
  adds five-minute results on all three routes and a ten-minute
  Fair Play witness. Fair Play gained 1.498 s over the five-minute run
  from 1,872 additional complete CUDA candidates. Prioritize a wider
  linked search and physical exit-state selection at equal short budget.
  The [physical exit-state comparison](JOURNAL.md#2026-12-02--physical-exit-states-and-coupled-cold-proposals)
  added an opt-in six-parent frontier and joint proposals over overlapping
  windows. The [coupled proposal ranking](JOURNAL.md#2026-12-02--ranking-coupled-proposals-from-matched-results)
  improved all-release yield in the tested coupled fields. Qualify the
  first matched finish and preserve full-route depth and pace under the
  same deadline before promoting this mode.
  Keep the paired wheel-surface failure between timed gates 7 and 8
  and the gates 22–26 gain as regression cases. Carry the command
  contract into successive linked continuations and qualify motion,
  clearance and deadlines in the first closed-loop slice on all
  three routes. Advance on each component's own qualification
  checks. The native pace target remains part of final qualification.
  Compare linked exits against the native pace witnesses. Complete the
  generated-field CUDA scheduling comparison as offline search work.
  Retain five- and ten-minute end-to-end runs for qualification from
  surveyed geometry, a stationary release and vehicle calibration.
  The Brubaker acceptance lap must beat 80.090697 s in the game and
  complete all ordered gates with allowed wheel materials. Use the
  manual lap for comparison and inspect turn-in across the circuit.
  Keep results from warm refinement separate from these budgets.
  The Falconer state-based pass gained 0.061 s at one linked exit
  and passed the native run, while its full lap remained slower
  than the previous native best.
  The Falconer pass improved two matched windows and its exported
  plan ran 138.627 s natively on Fair Play in 1.2. Prepare a portable
  timed-route fixture for the same comparison on a different route.
  Keep alternatives at sector boundaries when their forward momentum
  can make up a slower split. The projected next leg uses the surveyed
  distance and calibrated drivetrain. Confirm candidates through the
  continuation in the full model and on a fresh native release.
  Give fresh clean openings a new continuation when their speed on
  the timing line reaches the complete-lap speed floor. Use the
  run-up duration as diagnostic telemetry.
  Refine spatially distinct standing approaches before promoting
  one to complete-lap search. Rank the approaches by speed on the
  timing line and qualify their first timed gates from standstill.
  Compare flying sector exits through the next gate on CUDA on
  subsequent sweeps. Use the first sweep for full-circuit coverage.
  Require matched Rust confirmation and a full native lap at the
  fixed search budget.
  Compare combinations of several disjoint timed windows when the
  device budget allows. Keep their revised lines and exit controls
  together through complete-lap qualification.
  Revisit the final policy's strongest cap-driven braking discrepancy
  with new approach geometry and a replanned continuation. Report how
  many complete standing releases pass and whether the run improves.
  Reserve time for the final joint replan when the late sector
  fields use their qualification allowance.
  Apply the common linked-turn solver to the loss of kinetic energy
  during the standing run-up. Size the window from measured speed
  and calibrated grip. Compare timing-line speed after qualifying
  the opening, then qualify the entire lap before native release.
  Compare linked lines with an explicit outside position before the
  first turn. Generate the apexes, exit and commands in the same
  proposal and apply the same rule in timed and approach windows.
  Test linked lines through four consecutive bends with coupled
  middle apex positions and revised pacing through the final exit.
  Replan later failures of promising opening joins before discarding
  them. Keep the speed floor, native wheel legality and fresh
  standing-release requirement through full-lap qualification.
  Use grade-aware speed deficits and reduce the priority of repeated
  overlap so a limited search can reach other parts of the circuit.
  Compare the covered windows and native lap at the same budget.
  Test the transition across the timing line after run-up
  refinement so the faster arrival state has a compatible line
  through the first timed corners.
  Regenerate the controls around a smoothed reversal, including its
  exit, and check the downstream geometry before changing pace.
  Compare short turn-in commands above normal steering feedback
  authority on fresh geometry when measured yaw indicates a tight
  turn. Use calibrated lock, slip feedback and full native validation.
  Compare a longer powered turn-in with a gear request derived
  from calibrated wheel torque at the measured corner speed.
  Couple the stronger turn-in with a shorter exit line where the
  extra distance offsets the gain in minimum speed.
  Compare a path-length penalty in the corridor solver and use
  the measured split to balance a shorter line against speed.
  Revisit timed lifts using calibrated torque, drag and grade.
  Change their line and exit commands together and verify the
  entire standing-release rollout.
  Check spatially separated timed power losses so one repeated
  lift cannot consume the entire power-replanning budget.
  Let a faster clean nominal rollout enter sector refinement when
  its timing-line speed qualifies. Require matched full-lap checks
  before replacing the primary policy.
  Replan the beginning of a faster nominal lap from a qualifying
  opening when its original run-up falls below the speed floor.
  Measure device work per simulated prefix tick and size late
  proposal fields around the time needed to qualify finalists.
  Confirm a small field from late CUDA results if the usual CPU
  ranking pass cannot fit. Keep full-lap qualification.
  Measure parallel matched release checks on the same complete
  policy and compare their split times with the serial replay.
  Allocate the seed extension from recent regular-batch gains,
  while preserving the timing-line speed and the total deadline.
  Use remaining opening-refinement time for tighter changes after
  a verified timing-line speed gain.
  On a captured-release failure, compare compatible joins into
  complete alternates that passed from the same stationary state.
  Keep the fresh release and check the full merged policy.
  Compare early post-line handovers and use measured state
  compatibility when choosing a repair's join location.
  The first continuation-join run crossed at 196.788 km/h, then lost
  a legal wheel contact after 35 gates despite a clean release
  forecast and one live correction. Compare the rolling preview
  against the measured correction and handover before calling its
  full-horizon qualification reliable.
  The 197.649 km/h parallel-window alternate lost a legal contact
  after 32 gates. Check the corrected progressive recheck interval
  and shorter steering action on a fresh native release.
  Precise corner proposals now derive lateral and braking envelopes
  from calibrated vehicle grip. The former 43 m/s ceiling could
  lower the proposed pace even on a straight section. Compare the
  new joint geometry and control proposals on fresh native releases.
  Partial line changes increase asphalt qualification. The revised
  first turn coasts between brake applications and ran in 9.485 s
  with the prior approach restored.
  Cooling a separate exploratory branch after coordinate refinement
  brought the Brubaker first-turn sector to 9.440–9.449 s in two 1.2
  releases. Paired CUDA exit proposals vary brake, throttle and a
  steering trim. A fast candidate ran 9.187 s before touching the
  inside edge on a later release. Keep alternate qualified exit plans
  and compare clearance, time and exit speed across multiple releases.
  The shared search passed the 746 m and 2,286 m Countryside routes
  from a fixed standing release. The full route checks its protected
  split and native bridge material through all 46 gates.
  The shared window shortlist preserves GPU ranking across parents.
  The forest cold approach reached the bridge in 32.180 s natively.
  Improve the transition through the protected gate and measure GPU
  and CPU work separately before reducing late-window batches.
  Extend paired proposals to the entry and apex geometry and test on
  different circuits.
  Qualify direct action schedules against several releases and improve the initial corner limits from
  measured load and grade. Extend the closed-lap search to multiple release states
  and compare GPU batch layouts and passing native traces under the same budget.
  The controller derives wheelbase and steering limits from the selected car. Falconer Yellowcar and Bolt-Thrower
  have high-speed trials with individual lateral acceleration budgets and paths. A 168.48 m driven approach
  tests standing starts and native shift commands. The fixture supports entry, apex and exit profiles and
  per-car steering preview. Live trajectory selection uses the native asphalt strip, measured wheel layout and
  live speed. A short steering rollout screens the fastest candidate lines using measured yaw response and
  the live steering law. The rollout uses the same speed and shift policy, measured drivetrain response
  and collision-mesh grade. The native audit exposes longitudinal, lateral, RPM and gear errors.
  The architecture review found that the time estimate, short rollout and applied controls use different
  assumptions. The [minimum-time design](RACE_STEERING.md#minimum-time-design) starts with reproducible
  native replay and a surveyed finish beyond the bend. The bridge now replays tick-indexed player actions
  and the fixture verifies manual gearing. Both builds generate wheel roughness from a shared
  pseudo-random stream outside the car save. The feedback fixture compares fixed commands with live
  tracking under stock physics. The forecast audit separates lateral body and wheel-relative errors and
  compares selected with effective gear. The adaptive fixture now uses four-tick control batches, verifies
  manual gearing and keeps a safe line unless switching is worth a control interval. The rollout reads
  native steering and drivetrain parameters and uses fitted front and rear lateral response for the
  two benchmark models. It predicts wheel torque during partial clutch engagement and estimates
  the longitudinal loss from axle slip. The pose rollout now uses end-of-step velocity for displacement.
  The lateral audit reconstructs the body position with measured planar velocity, body attitude and the native mass centre.
  It reconstructs Bolt's position at about 1 mm p95 over one second, with the full forecast still around 0.08–0.11 m p95
  at the wheels. Bolt's speed-dependent lateral and yaw gains and pitch/roll model are calibrated on dry asphalt.
  The release-to-finish forecast has a separate uncorrected audit. Matching the standing-start clutch phases
  reduced Bolt's finish error from 3.7–4.1 m to 0.16–0.53 m, with 0.41–0.44 m wheel lateral p95 over the full drive.
  The measured-state reconstruction ends within 2.1 mm over the same runs.
  Validate launch state explicitly from the native flags and refine the remaining speed error
  around first-gear coupling and shift transitions.
  The controlled Bolt replay matches at all 832 ticks in both labs with fixed inputs and synchronized draws.
  Switching only future wheel roughness draws after tick 608 moves the finish 0.150–0.169 m sideways
  in the matched trials. The fixed-command model comparison exposed about 20 m of finish error on the
  manual replay schedule. Native quaternion composition and the drivetrain's post-impulse RPM update
  reduce it to 12.6–12.9 m. The two-axle yaw model forecasts excess yaw acceleration from release to
  10 m/s. The rollout now carries the extra tick of wheel steering cache observed in the native force loop.
  The per-wheel dry-road solver reproduces the native body impulse given the wheel geometry and driveline
  inputs. Native collision planes bring stateless wheel rays within 0.16 mm p95 of the probe points.
  The powered fixed-command Bolt fixture advances wheel loads and contact forces from its own pose for
  the full 832-tick run. It reuses the native low-speed supporting planes at launch. With measured future
  roughness on the archived force tapes, finish discrepancy is 0.010–0.068 m. In recent trials holding
  the initial roughness through the drive, it is 1.216–2.931 m. The fixture now advances each sampled
  roughness phase from predicted travel. The four paired trials give 0.64–1.52 mm wheel planar p95
  for the 2.46–2.77 s before the first unknown draw, with mixed changes at the end of the drive.
  A controlled 832-tick experiment with full release snapshots matches the wheel draw counts and
  effective radii to 0.006 mm maximum. The native steering rate now uses seconds, with scalar error
  below 0.0000015 rad on those runs. Finish error remains 0.048–0.222 m with known draws.
  With only the recorded body-rotation apply/drop decisions supplied to the diagnostic, the same tapes
  finish 0.003–0.019 m away. The forecast now normalizes wheel steering quaternions before the separate
  frame threshold in either body rotation mode. A revised schedule keeps all wheels on asphalt for
  832 ticks in both builds with the optional body fix enabled. Known-draw finish error is 0.013–0.032 m.
  Providing just the measured angular-velocity increments in the diagnostic reduces it to 0.001–0.005 m.
  With matched starts and different hidden wheel streams, the legal native finishes separate by
  0.203–0.265 m. Known-stream forecasts on those trials finish 0.003–0.024 m away.
  Both builds' native angular acceleration is reproduced bit for bit with the measured moment,
  and replacing only the angular hub lever with the recorded hub-minus-centre vector reduces
  finish error to 0.002–0.005 m. The powered Bolt forecast now uses the verified native
  body pose, angular impulse arithmetic, road ray and hub length. Across 20 known-stream
  trials, median finish error falls from 0.0193 to 0.0074 m and two 1.2 trials regress.
  The native float32 low-speed cache removes the one-tick late ray on two 1.0 launches.
  Across 24 known-stream runs the cache update reduces median finish error from 0.0070 to
  0.0049 m. The fixed-command forecast now preserves native arithmetic for velocity,
  wheel travel, spring load, steering wheel axes and body impulses. Four fresh
  known-stream passes finish 0.0013–0.0023 m away, with maximum route error
  0.0018–0.0035 m. The float32 steering scalar matches 13,312 native samples
  given measured input speeds. Fresh closed forecasts exceed 1 mm at launch before
  the native draws diverge. Native dry-asphalt forces and transmitted torque now
  match 53,248 measured-input wheel samples. The forecast uses the native
  RPM step with current driven grip. Native launch and shift clutch arithmetic
  and the X/Y/Z road normal sum bring the four fresh known-stream forecasts to
  zero full-route path and wheel-track error. The native runs separate by
  0.199–0.272 m when they receive different wheel streams. The live snapshot
  check matches all 1,664 next-tick body positions and 6,656 wheel contacts.
  The game-thread bridge's acquisition p95 exceeds 16 ms in both builds.
  Shared snapshots and sequence-checked steering now reach the mission/input boundary
  during uninterrupted driving. The lab preview accounts for the scalar and cached
  wheel angles. With a common start and different controlled suspension streams,
  its current default reduces maximum lateral error from 80.7/93.8 mm to
  5.17/5.26 mm on 1.0/1.2 over 832 ticks. Median error is 0.80/0.77 mm
  and p95 is 3.96/3.76 mm. The model matches all 1,662 covered next-tick
  positions, 6,647 observed wheel contacts and 1,660 two-tick body positions.
  The separate lab processes send 831 of 832 commands on time in each
  build. An offline audit using fixed future commands and hidden new draws
  matches all 3,284 twelve-tick body forecasts. At sixteen ticks, 119 of
  3,268 differ by at most 1.11 mm. The candidate preview now applies
  the first steering-dependent impulse using shared native contact
  geometry. All 3,028 covered three-tick forecasts match across two
  pairs of runs. The lower-penalty experimental setting gives 4.73/4.51 mm maximum
  lateral and 7.86/4.75 mm planar tracking errors, with 831 of 832
  commands timely in both builds. A separate 1.0 run found a one-tick
  difference at the 2 m/s clutch slip threshold that added about
  61 mm along the route. The earlier two-impulse setting remains the default.
  The opt-in stream v2 accelerator has live same-start comparisons in both
  builds. Targeted archived snapshots with perturbed RPM show that a small
  anticipatory throttle trim can restore the expected clutch branch.
  A native controlled clutch challenge uses equal release contact states,
  recorded steering and a common suspension stream. Fixed gas deviates by
  116.84/52.85 mm on 1.0/1.2. One inferred gas correction matches all 832
  positions and all 3,328 wheel contacts in each build. With another
  suspension stream and steering feedback, the threshold-only policy
  reduces the maximum planar error from 52.17/61.50 mm to 9.76/7.29 mm.
  An opt-in longitudinal steering cost lowered the planar 95th percentile
  in two mixed comparisons per build. The measured peak improved in the
  first pair and increased in the repeat. Native snapshots attributed
  2.39/2.99 mm of late signed drift to body rotation about the centre of
  mass in the experimental passes, with exact reconstruction of covered
  steps and measurable cancellation from native rounding. Resolve the
  remaining full-drive peaks of 6.69–7.25 mm and bound the effect of
  unobserved wheel phases across more release states.
  Replaying the six recorded mixed trajectories with known wheel draws
  and recorded actuators reproduces all 4,992 body positions and 19,968
  wheel contacts. A 16-stream median improves the offline point forecast
  under fixed commands on most of the tested seeds. An earlier downshift
  still leaves over 400 mm of maximum spread across the six simulated
  alternative futures. Evaluate changes in trajectory and commands with
  both full-drive tracking error and elapsed time measured on the game.
  Local replay of the last upshift predicts about 11–12 mm of extra
  finish progress for a one-tick delay. The same trace around the
  upshift shows ineffective one-percentage-point accelerator cuts.
  With the smooth schedule, a live one-tick delay gains about 0.57 ms
  at the finish and changes the lateral path by up to 17.76/18.38 mm.
  Fitted steering commands reduce that change to 2.32/1.51 mm in a
  second native pair while preserving the measured time gain. Account
  for this gear and steering coupling in real-time prediction. On the
  fitted schedule with a different wheel stream, the established live
  joint controller gives 8.66/6.95 mm peaks. The opt-in rotational
  projection reduces longitudinal peaks in the repeat and shifts the
  planar peaks from 6.74/6.99 to 6.68/7.19 mm. Extend candidate
  forecasts beyond the first steering impulse using the current
  contact and suspension state. A nominal fourth-step contact solve
  matches all 135 covered native positions and improves the peak in
  two of four comparisons. Clamped linear feedback delivers the first
  command in about 0.35 ms median while total compute p95 still
  exceeds 16 ms. Reusing third-step body states makes alternate
  branch continuation about 2 ms cheaper. A second fourth-step
  angle improves the modeled lateral residual by hundredths of a
  millimetre in the offline ranking audit and leaves the agreement
  rate with exhaustive ranking unchanged. The live comparison
  increases full-drive peaks in both builds. A strict preference for
  the reduced horizon's lowest peak also increases full-drive error.
  The mirrored force replays show the longitudinal loss concentrates
  at the driven tyres. A longitudinal tyre derivative improves 1.0
  and regresses 1.2. Updating driven tyre derivatives from current
  load and slip improves their short-horizon offline forecast, while
  both the decaying and retained updates worsen full-drive live peaks.
  The raw force error also loses persistence sooner than the
  derivative. Validate integrated force and the candidate ranking
  against the full contact rollout before expanding the angle search.
  Measure in-motion correction after unknown draws, extend the wheel rollout to braking and measure its
  cost before using it in the real-time planner.
  Extend validation across cars, surfaces,
  disturbed wheel contact and tighter
  turns. Measure prediction coverage and correction across disturbances and
  either match the complete initial state or compare performance across repeated native trials.
  For Bolt, the first controlled time trial moves the final upshift by three ticks and gains
  1.58–1.75 ms across two matched wheel streams in each build.
  The automatic powered search generates fresh consecutive shift requests and spatial steering
  commands. The first native winner holds second after the initial upshift and improves on
  the previous reference by about a second. Widen the search beyond the first spatial guide,
  refine steering and shift timing, and add braking after validating the brake contact model.
  Score candidates by native replay and track the validated plan at the native input boundary.
  Establish a lower bound covering all permitted inputs before claiming a physical optimum.
  The race ghost compares a historical trace in the same chase shot as the live car.
  The fixed-steering shift study compares multiple measured traces on the same native clock.
  The offline rollout uses Rust kernels for native body and wheel math, tyre forces,
  road rays, chassis impulses, engine and clutch, and grounded suspension contacts.
  It reuses exact model checkpoints for controls with a common prefix.
  The standalone Rust executable runs the full powered Bolt step and fixed shift sweep
  from versioned scenario files. Native game verification uses the shortlisted command files.
  The resumable 1.2 search continues from native winners. It gates promotions on
  clean matched runs in two wheel streams and repeats the wider shift search periodically.
  Its default evaluator submits complete candidate batches to the standalone Rust process.
  Round 356 promoted the first Rust-batch winner after gains of 1.386 and 1.366 ms
  in matched 1.2 lab runs. Release state and pavement clearance still affect comparisons across starts.
  The 1.2 native fleet probe runs the original short route on shared 16 ms ticks with fleet-only
  collision exclusions and rejects any wheel touching grass before the finish. Batch spawning
  keeps native settling and restores the release before the first driving tick. At 32 cars,
  the lighter setup kept two full-length witness traces bit-exact against the original setup
  and measured 62.52 live FPS in one window. Full-drive measurements showed larger spikes at
  24 and 32 cars. The live preset uses 16 cars after three runs at 62.49–62.51 FPS.
  The extended countryside route uses a surveyed finish and ordered asphalt gates. The 16-car
  draft stage exercises native service brake, clutch and handbrake. The Rust sports
  stage optimizes estimated traversal time over the surveyed width and damps yaw
  using the native sign convention. The first clean 16-car run through all 28 gates
  finished in 52.443–53.835 s. Continuous steering preview and signed pedal
  control improved every lane in the matched follow-up, with a 52.358 s winner.
  The expanded line search and per-tick adjacent-gear comparison then reached
  49.637 s with all 16 lanes clean. The model gates gear requests with the
  stock redline formula and compares distance with and without the native
  clutch transition. Its horizon currently uses longitudinal motion and the
  line speed envelope. Predict grades, tyre load and lateral transients in
  the long-route rollout before treating these local choices as lap optima.
  The optional offline speed solver scores each lateral proposal with a
  tyre-force constrained braking pass and native-power forward reachability.
  The 3,374-evaluation search had four native finalists. The accepted
  candidate ran 47.313 s with 16 clean cars, ahead of the 49.641 s recorded
  reference. The best calibrated envelope reached 47.141 s. Close the model
  gap by replaying shortlisted schedules with road grade, load transfer,
  steering and shift transients before promoting a solved profile by default.
  The offline driver-action search measured 387 Rust rollouts in 0.056–0.072 s.
  Its best 24 m start was 3.620 s in the model and 3.642 s in two native
  holdouts, ahead of the 3.783 s stock-pedal reference. The offline corner
  search adds calibrated primary brake and rear handbrake forces to the
  four-wheel rollout, with native asphalt triangles and closed-loop Rust
  steering. The model now resets the primary brake accumulator on release,
  audits the direct secondary inputs against a separate trace and uses the
  surveyed route progress to place control sequences. Native validation
  still covers the composed windows and independent streams. Extend it to
  jointly optimized transitions between windows, wet or
  mixed surfaces, and controlled slip with verified gains.
  The continuous dry-road Rust rollout reproduces the finish of verified
  1.2 policies and screens joint edits over three matched wheel streams.
  The native grass bit still limits surface coverage. The calibrated
  1.2 launch rollout starts from the captured release, including pedal
  caps, automatic clutch rearming and throttle-lift transitions.
  Timed launch refinement can hold and release the clutch before
  movement and compose the result with the spatial race policy.
  Extend the checks to additional release poses, wheel phases, surfaces
  and controlled slip.
  Near the left edge, continuous rollouts can score a clean trajectory
  where the rear-left wheel touches grass in the game. The dry 1.2
  rollout now applies the native suspension-stop impulse. The corrected
  search reached 42.027 s on a clean lane, but the policy touched
  grass in other attempts. An alternate policy finished six matched
  native attempts cleanly, the fastest at 42.139 s. The equal-progress
  Rust wheel audit measures both edges. Its near-edge errors differ
  between policies and locations.
  Use policy and location holdouts to bound the remaining contact-side
  error before drawing conclusions about a minimum time.
  Compare plans on the same release pose and wheel stream. Ranking by
  minimum paired gain found a 42.054 s clean native refinement across
  three matched streams. The preceding plan touched grass in a fresh
  release that the refinement completed. Retain failed releases in
  subsequent ensembles.
  Rank progressing incumbents by clean paired runs across independently
  seeded wheel phases. Maintain a consistent lower bound on the ordered
  route distance and tighten the time bound with conservative reachability
  for the dry stock vehicle. Compare improvements with the resulting
  gap, including joint line and actuator changes. The Rust gate witness
  showed nearly identical driven distances across a 0.165 s improvement.
  The launch-aware time floor now accepts independent speed and acceleration
  bounds. Establish local limits from native dynamics before treating
  either the gate distance relaxation or observed speed as a time proof.
  Spatial gear scheduling now varies native shift timing while retaining
  the chosen line and pedal policy. Two early upshifts yielded a 41.598 s
  clean lane, with failures in two of that policy's matched attempts.
  The first joint repair retained the fast shift schedule and reached
  41.518 s with three clean matched finishes. Screen additional releases
  and jointly refine gear, line and pedal alternatives throughout the
  course before treating those times as a limit.
  The joint beam now allows gear and pedal edits to overlap. The filmed
  result reached 41.240 s, with speed and stability varying across
  releases. The failing witness developed large sideslip more than one
  second before the grass flag. Evaluate control corrections from
  measured in-corner states before the spin develops.
  Shared Rust sideslip feedback now recovers one matched native release
  at full throttle. Two clean matched releases took 7–10 ms longer
  with this feedback. Later, stronger interventions failed on the same
  release. Joint line and steering feedback gained 6–25 ms over feedback
  alone across three paired native streams. The subsequent filmed winner
  finished in 41.213 s, with 16 clean finishes. Quantify sensitivity to
  additional native releases and close the gap between the rollout and
  native response to line changes and rear tyre grip under power.
  The fleet's native rotation mode now travels with the witness. Applying
  the stock mode reduced p95 clearance error from 25.1 to 6.0 cm for
  samples within 1 m of the edge in the recorded winner. Recheck close
  lines on paired native streams. Fixed-input branch replay still
  diverges around the failed drift and in several early windows.
  The strongest model-selected family still lost asphalt early on every
  matched native stream. Localize its first steering and contact
  divergence before widening the search on that section. Combining two
  late edits without the early change gives clean paired gains of 3–8 ms.
  Feeding native state through the shared Rust controller reproduced the
  failed run's steering. The larger closed-loop error began when the
  rollout applied a spatial steering trim change one tick earlier.
  Partial-strength search recovered the early window and gave 108–168 ms
  paired gains, all 16 clean. Continue testing continuous steering edits
  across spatial boundaries and retain native holdouts for new lines.
  Spatial trim and bias can now transition continuously in Rust and
  in the native fixture. The 0.75 transition finished the three paired
  native streams, with a best time of 41.044 s and about one-third fewer
  steering command steps over 0.025. The full transition failed in one
  stream. Search transition widths alongside the actual steering and
  pedal choices and validate them across additional release poses.
  Local action search now uses the same steering transition as route
  refinement and native replay. The latest matched runs moved the
  largest timing variance to the braking and exit sequence between
  roughly 18 and 31 seconds. Ranking deduplicates equal release
  states. Validate the exit against multiple measured entry states
  before promoting a faster upstream line.
  Checkpoint refinement now compares recorded entries at a common
  timing line. The first six-entry candidate passed its model runs
  but lost 95 ms in one fresh native pair. Replaying that pair from
  its measured entry still predicted only a 1.5 ms loss. Resolve the
  growing lateral error after this checkpoint before treating the
  modeled clean frontier as a native performance bound.
  Short-horizon Rust previews now compare actions from measured
  states. The 64-tick horizon detected the recorded failure in time
  for modeled alternatives. The 32-tick warning was already too
  late in that witness. Fixed versions of the corrections lost time
  in native pairs. The 1.2 fixture now runs the same Rust preview
  from each car's measured state. Shadow and active forecasts
  match the offline choices on 611 captured checkpoints, including
  warnings that triggered corrections. In the extended test
  two of six active runs recovered the risky line and finished on
  asphalt while their paired controls failed. The active finishes
  were slower than the safe reference. Finite interventions now
  simulate the release at the same tick that the fixture releases
  the controls. All six active variants finished cleanly in the
  matched steering sensitivity test where all six controls left
  asphalt. A shared native preview can now compare different
  route policies in the same fleet. The full-suffix search found
  two steering adjustments that improve all three native times.
  The clutch edit still changes the first-bend departure enough
  to put a later pair outside the available recovery actions.
  Jointly searching the clutch and exit found a 73 ms native
  paired gain and a 41.007 s best clean finish, with a loss of
  about 120 ms on another release and an asphalt breach on a third.
  The first entry-choice audit preferred the reference in all
  three measured states, missing both native gains. Check the
  modeled departure from the clutch-and-steer segment before
  enabling advance selection of the aggressive branch. The 1.2
  clutch release impulse now matches the witness, but the
  multi-step lateral error persists. Recorded wheel contacts
  nearly eliminate that divergence, while recorded bump phase
  alone has little effect. The main error came from an older
  fixture's centre of mass and inverse inertia. Capture the
  live fleet's body parameters in the receipt and use them in
  the forecast. Recalibration brought the 125-tick tape error
  below 1 mm on both witnesses. The recalibrated search found
  a downshift and exit trim that improved all three native
  pairs. The pending manual shift now follows the native clutch
  release rate through engagement, bringing the recorded
  position error below 1 cm at the first bend. Longer held
  second-gear policies lost time in all three paired native
  comparisons. The brief policy used second for one tick and
  gained time after the exit. Direct clutch ramps improved
  some model entries with mixed results across the set.
  The corrected scene found longer full throttle through the
  original 18–20 s section, paired with stronger braking at
  the next bend. The new native best is 40.335 s. The winning
  plan gained 593–721 ms across three clean matched releases.
  A further steering and line adjustment recovered the tyre
  margin at the first accelerated bend. The adjusted policy
  gained 664–751 ms across three matched releases, with all
  16 cars on asphalt, and won the accepted recording in
  40.399 s. Coupling the earlier shifts with the line and
  braking search cut the native time to 39.961 s, with
  392–480 ms gained across three matched releases in the
  16-car validation fleet. The camera winner recorded
  39.978 s in one pass with two synchronized historical
  ghosts. Wider changes to the first bend and the main brake
  profile then improved the native best to 39.737 s. All 12
  cars running new policies finished on asphalt in the matched fleet, while
  two copies of the previous policy touched grass late. Use
  the wider search to investigate the remaining line and speed
  constraints, and test recovery where release variation moves
  the car closer to the asphalt edge.
  The boundary scan now joins the internal asphalt seam at
  347–356 m. The locally rebuilt line passed three matched
  releases and a 16-car recording with clean native wheel
  contact across the repaired span. Separately, the direct
  steering and line target changes near 8.1 s cause a yaw
  reversal even when the edge controller is inactive.
  Test a coordinated steering and line schedule there.
  The cold search benchmark measured 46.011–46.028 s in
  the contact model after 26.65 s with the selected
  geometric profile. Rust now chooses refinement windows and
  combines line and control edits in `route-improve`. Screening
  on one release and confirming finalists on all releases
  cut the three-round comparison from 41.44 s to 19.52 s,
  with identical finishes. Six rounds reached 45.995–46.033 s
  in 41.33 s. Improve candidate diversity and use
  checkpoint reuse to scale the search before comparing it
  with the prepared native run. The optional live worker uses a
  rolling contact forecast and repeats it from the current native
  state before accepting a proposal. The 160-tick continuation
  check passed three 16-car tests on the prepared route, with a
  clean active winner in each. Peak step time still exceeded
  16 ms in two tests. The first-drive overlay rolls out the
  selected cold policy before capture. To update it during
  adaptive driving, export each accepted forecast with the
  native tick at which it took effect. `route-cold` now selects
  the profile, launch, speed changes, line changes and controls
  from the survey and stationary calibration. Its first plan
  completed the full route at 40.998267 s in all 16 native
  copies on one matched wheel seed. A 40.214–40.223 s
  modeled plan failed in the 1.2 lab. The failed run's
  actual stationary snapshot reproduced its asphalt loss
  within two ticks. With several measured releases in the
  search, the next plan finished 16/16 clean at 40.542814 s
  on a fresh release. Corner search with coupled speed, line
  and steering produced two clean native sub-40 runs, with
  all 16 copies finishing in 39.945649 s on the repeat.
  One cold invocation reproduced the verified plan exactly.
  Preserve this course as a regression before changing tracks
  using the [Countryside baseline](RACE_BASELINES.md).
  Test independent wheel
  seeds in the live fixture. The same offline solver also
  produced a clean 32.738726 s draft on the 746 m bridge
  branch from the original start under a 120 s search budget.
  The cold pass now searches moving clutch and handbrake pulse
  starts, durations and combined controls with separate shortlists.
  It compares each finalist against the same maneuver with the
  inputs removed. Explore longer preparation and recovery sequences
  and validate these maneuvers on independent native releases.
  The temperature field runs seeded, independently cooled line and speed
  searches from the deterministic cold plan. Extend temperature-driven
  proposals to the pedal edits and consider shared checkpoints when
  increasing the proposal budget.
  The CUDA contact benchmark matches the indexed Rust results on the
  branch corpus. A resident Rust rollout with widened steering math
  matches all 112 saved field cases and speeds up large batches.
  The optional budgeted solver now screens large batches on CUDA and
  confirms contenders on CPU. On the 746 m branch it reproduced the
  CPU core plan in 105.28 s versus 112.02 s and found another 0.061 s
  of modeled improvement under the same 120 s budget. Small CUDA
  batches made the full solve slower. Test screening error on independent
  tracks and releases before considering default enablement. Batching
  adaptive geometry trials and reducing CPU confirmation cost remain open.
  Static contact geometry, the grid and calibration now preload into
  VRAM. Paired tests saved 1.38–2.46 ms per batch in preparation and
  upload. Kernel execution and CPU confirmation dominate the small-batch
  search. Investigate sharing the identical rollout prefix before the
  first edit while preserving exact CPU confirmation. Launch sweeps
  showed low useful grid occupancy and slower register-capped kernels.
  Preserve the wide kernel and prioritize batching independent search
  branches across windows or releases, with CPU-confirmed finalists.
  Guarded record search now packs geometry directly in Rust and shares
  the incumbent geometry for control-only trials. On the 46-gate Bolt
  workload it evaluated the same 10,464 trials in 35.44 s instead of
  43.14 s and selected the identical policy. Record search now places
  its overlapping pace windows at control and clearance events in the
  current trace. It refreshes those events after accepting a policy.
  The optional start wave varies proposal sampling and how many
  neighbouring events a window covers.
  Extend the guarded rollout to branch from full contact and driver
  checkpoints, carrying ordered gates, split time and each wheel's
  minimum clearance. Compare a portfolio of surviving exit states
  with single-incumbent continuation at the same wall-clock budget.
  The portfolio needs to retain distinct line, velocity, yaw and gear
  states through overlaps. Rank the resulting plans with held-out
  release and native replays, including finalists that use different
  lines through the same corner.
  The budgeted cold start now reuses surveyed lines across pace
  envelopes and packs the geometry directly for CUDA. Compare the
  cold finish and search time with the native-qualified warm
  policy under the same release.
  The matched Bolt replay with stateful tyre grip and independent
  pedals completed all 46 gates cleanly in 87.910570 s after a
  118.620336 s cold search. Measure full-route wheel-contact
  divergence on additional releases, stock cars and road surfaces.
  The downstream continuation family extends pace edits through the
  next corner exit and changes both line and pace. Record proposals,
  the sector beam and aggressive corner branches regenerate controls
  through the finish after the first edit. The sector beam can improve
  each surviving prefix through the later windows. Compare how many
  earlier branches qualify under the same wall-clock budget.
  Replan the Bolt approach around 61–67 s as one interval. The
  native pulse-removal comparison held the rest of the plan fixed.
  It gained time on the straight and lost it before the finish.
  Every tested reduction around 64.5 s touched grass. Search the
  approach, lateral line, power and braking through the following
  corner exit together and qualify the result on more releases.
  Check the target-speed handoff immediately after releasing a pedal
  override. A low limit that was masked by full throttle caused a
  brake command at 58.624 s. Qualify the approach and hairpin exit
  against matched split times and the loaded wheel surfaces.
  The Bolt recovery comparison retained a clean prefix and resumed
  with a faster line and control sequence after the grass-contact
  window. The matched native finish improved by 18.826 ms. Use
  native split and contact evidence to choose which partial policies
  to retain. A local pedal repair can simply move the next failure
  downstream, so qualify the complete route and repeat on additional
  releases.
  Two-grid moving-control batches and exact CPU and CUDA prefix replay
  now operate under a 180 s default cold budget. The 746 m branch
  reproduced its prior base plan in 95.74 s and screened 23,970 extra
  proposals in 179.91 s. Fresh CPU replay confirmed 32.070176 s on
  the slowest of seven modeled releases. Geometry windows and
  the additional calibrated releases are the remaining batching scope.
  Extra cold budget now screens joint corner geometry and controls.
  The pre-bridge branch reached 32.006798 s on the worst of seven CPU
  replays in 178.70 s of search. The tightest turn is still the
  priority. Geometry-first corner candidates reconstruct their interior
  from survey bounds and the wheel footprint. The 180 s comparison
  reached 32.102183 s and retained the base apex. Improve its
  trajectory family. Incumbent continuation with all releases per CUDA
  screen improved the modeled result to 31.762816 s. The 32.006798 s seed
  beat it in the first matched native run, 31.990825 s to 32.088867 s.
  The same continuation set a clean 31.759128 s in a later fleet run.
  Validate replay consistency per lane. Lane 0's release matched between
  qualification and recording while the actual winner changed.
  Validate corner-exit model transfer between gates 5 and 6 using matched
  native release and split traces. Keep the fast native alternatives in
  the qualification fleet while testing new modeled contenders.
  The 4,032-rollout CUDA batch found the record plan in 17.78 s and is
  the continuation default on the branch. The wider 12,096-rollout batch
  spent 49.56 s on exact CPU confirmations in a 76.23 s run. Keep large
  dispatches optional until their accuracy and throughput improve whole
  search time on independent tracks.
  Sector beam now carries up to three distinct exits into the next
  search level. Four pre-bridge sectors retained three branches each.
  The best complete result came from the first-sector branch and
  reached 32.117399 s. Improve continuation with volatile exits and
  integrate reusable exact state at timing boundaries.
  The 2,286 m extension adds the bridge and the narrow road to the
  T-junction. Rust and the native scorer independently enforce a strict
  limit of 32 s at the original fifteenth gate. Fixed-release native
  comparisons carry a fingerprint. A faster joint search reproduced a
  right-rear-wheel departure at the same tick with and without recording.
  The native follow-up won in 89.873262 s with the protected split in
  31.515946 s, using a speed profile updated from the measured contact.
  Per-wheel clearance and the bridge split now share one CUDA rollout.
  The general line recovery corrected a native wheel departure without
  changing the speed profile or pedal edits. The qualified run finished
  in 86.183863 s with the protected split in 31.507479 s. Five weaker
  lines still touched grass despite passing the nominal model. The
  lateral-grip ensemble exposed those failures and generated a clean
  model-only policy on the same 2,286 m fixture. Its first native run
  finished in 86.092449 s with the protected split in 31.506837 s.
  Whole-corner search also compares keeping a gear with changing the
  line and controls. Validate that both transfer to independent surveys.
  The Falconer direct-pedal run beat the manual driver between gates 4
  and 5 and qualified through gate 6. Keep a following gate in any local
  benchmark to reject a fast split with an unusable exit. Compare the
  remainder from the following gate separately from the total time.
  Overlapping gate-window searches require per-wheel screening because
  the calibrated world now includes grass contacts. Preserve the native
  rejected replay as a regression case for the CPU and CUDA verdicts.
  Validate the bounded 5/2/1-tick shift search with new lines and pedal
  timing on independent vehicles and surfaces. A nominal gear gain can
  change the next corner's entry enough to fail a weaker-grip rollout.
  The live fallback's longitudinal shift preview compares 96 steps of
  road-envelope progress. Include the finish boundary and the actual
  pedal policy in that comparison before changing its live decisions.
  Route construction must include pace, line and controls within the
  interactive build budget. The fresh unrestricted Falconer search
  currently spends 125.5 s in CPU recovery and 42.5 s in two screening
  waves, including 26.6 s in CUDA kernels. Its modeled 132.862 s drive
  trails the 114.673 s saved-policy native witness. Make cold quality
  and construction latency separate benchmarks on the same release.
  The experimental cold workflow found a clean 114.018 s native Falconer
  drive from survey and calibration alone in 892.3 s of compute.
  Preserve that quality while moving the work into interactive route
  construction. Verify cold quality separately for Bolt-Thrower. The
  unrestricted gearbox search should include lower-gear strategies that
  still allow useful downshifts, with their line and controls reoptimized.
  Profile more of the CUDA staging and transfer path. Model material 2
  deck roughness and resolve the remaining bridge contact residual.
  Live geometry acquisition remains open.
  A separate rival needs per-car input ownership and traffic-aware planning.
  The live fixture advances native time continuously. The input exchange queues control and returns the next
  observation in one bridge pump. It waits at least one completed mission tick between observation and actuation,
  measures overruns and includes the elapsed hold in the rollout. Make full line search asynchronous before
  enabling live line changes. Continue measuring missed control deadlines and the effect of disturbances.
  The manual drivetrain rollout now advances RPM and clutch before applying thrust, uses native tyre rolling
  coefficients on the benchmark asphalt and filters the acceleration residual through shifts. Retain the signed
  speed audit and distinguish the remaining launch/contact approximations from future shift policy errors.
  The live steering command now inverts the native analog curve. Retain audits with synthetic non-default
  settings and measure remaining tyre response across loads, grades and both directions of turn.

The November cumulative update is published. Active follow-up covers the captured allocator hang,
the local lifetime/read repairs and the explicitly open issues in STATUS.md.
The original service roadmap below retains its completed markers and longer-term dependencies.

The [ragdoll interoperability audit](RAGDOLL_INTEROP.md) records camera and input adoption in ragdoll 0.1.60.
It tracks shared vehicle and rail boundaries, hit and pose composition, and per-view visibility.

**The order of work** (the owner, 2026-10-16; one block at a time, each seen in both labs): the functions themselves
matter, not example mods for them (no "fishing" example for items 15 and 16).
1. *(Done 2026-10-16; see "Done".)* Item 17, a mod's state in the game's saves.
2. *(Done 2026-10-16.)* People and animations (item 6's rest: animations played and blended, getting up, traffic pedestrians' hits,
   1.0's fields).
3. *(Done 2026-10-16.)* The events still missing (item 7's rest: what a bullet struck, a car striking a person or a
   thing, falls, items picked up, money). No "mission won or failed" and no objectives: the story is linear, a mission's script loads
   the next one when it is done (CHANGE_MISSION: MISSION_CLOSE, MISSION_OPEN already tell it), a failure is the
   player's death (HUMAN_DIED), and the objectives are texts the scripts show (`mission_objectives`), read in them.
4. *(Done 2026-10-16.)* A mod's own items in the inventory (item 10's rest).
5. *(Done 2026-10-16.)* The statistics and the profile's progress (item 10's rest: kills, cars stolen, distance,
   chapters, unlocks).
6. *(Done: 6a 2026-10-16, the water's height, zones for people and cars; 6b 2026-10-17, a prop's animation and
   physics; 6c, the game's files, each model's file, .4ds read; 6d, the meshes the game draws, an actor's posed; see
   "Done".)* The world and its geometry
   (item 8's rest: the water's height, each model's file, the drawn triangles, cars'
   meshes, the `.4ds` index; item 12's rest: a prop's collision shape and animations; zones for people and cars).
7. *(Done: 7a and 7b 2026-10-17, 7c 2026-10-17; see "Done".)* Shaders on the game's own drawing (item 27; the owner, 2026-10-17:
   put first, the base agents build "real" shaders on). In blocks: *7a* the service (a mod's Direct3D 9 shaders set on the game's draws it chooses, with the
   frame's constants under one documented contract), *7b* reference shaders that draw every kind of the game's draw
   as its fixed pipeline does (the same picture, checked by screenshots in both labs: the starting point a mod
   copies and changes), *7c* what per-object shading needs further (a shadow map from the sun through the scene
   views; the lights near an object).
8. *(Done 2026-10-17: 8a, the game's camera modes and a field of view it keeps; 8b, a mod's keys chosen in the game's
   menus; 8c, the game's airplane flown by a mod; see "Done". Left: Known gaps.)* The camera and control (item 9's rest: the game's own camera logic; item 14's rest: a mod's actions in the
   controls menu, another kind of vehicle).
9. *(Done 2026-10-17: 9a structures by name, item 24; 9b crash triage in one call, item 25; 9c restore points; see "Done".)* The agent's tools (items 24, 25 and the
   snapshots in Later: structures by name, crash triage in one call, restore points).
10. *(Done 2026-10-17: the Rust crate; see "Done". No script mods: Lua dropped.)* Mod languages.
11. *(Done 2026-10-18: see "Done".)* Orders for the people made (item 26).
12. *(Done 2026-10-18: see "Done".)* Tests in the real game, as scripts of steps (item 23).
13. *(Done 2026-10-17, before 8 at the owner's wish; see "Done".)* The tuning panel (item 18).

### Tier 1: foundations every large mod stands on

1. *(Done 2026-10-15: a heavy mod's lifecycle, the loader's part and the build's part; see "Done". The number is
   kept so the items' numbers stay.)*
2. *(Done 2026-10-15: a mod's own files in the game; see "Done".)*
3. *(Done 2026-10-15: 3a the render events, 3b the bridge, 3c the 2D pass for mods; see "Done". What is left: Known
   gaps.)* **Render events and the graphics bridge** (W S V; R for posing). As it was asked: the game's Direct3D 9Ex device (dxwrapper);
   one Direct3D 11 device beside it on the same adapter, shared by every mod: the frame's colour and depth (the depth
   buffer swapped for a readable one before the world is drawn), the frame's constants (camera, projection, the
   sun's direction and colour, the fog, the ambient light, read from the device), the mods' passes in order into one
   effects target, composited over the frame; GPU timers per pass; the 2D pass (HUD, menus) drawn into a target of a
   mod's when it asks (**3c**; a VR mod shows it on a panel). One owner for the depth swap and the composite: two mods doing
   them each would break each other, so it is the loader's. Reference: mafia-ragdoll `gfx.cpp`, `shaders/frame.hlsli`.
4. *(Done 2026-10-15: 4a, the views, and 4b, the game's geometry hidden or replaced; see "Done". What is left: Known
   gaps.)* **The scene drawn from another camera** (W V). The mission's scene drawn a second time into a target, with a
   camera and projection of the mod's (a mirrored camera and a clip plane for a reflection, two eyes with asymmetric
   projections for VR), everything the drawing touches put back after (the camera's sector held, the sound listener
   detached, lens flares kept out, the camera's bytes restored). The game's own geometry hidden or replaced around
   Render (the water's face groups; materials found by their textures' names). Reference: `reflection.cpp`,
   `scene_camera.cpp`, `game_water.cpp` (hiding).
5. *(Done 2026-10-16: see "Done"; what is left: Known gaps.)* **Measuring the frame** (W S V R P; from Later). Each mod's time in each event and pass (CPU), the GPU timers of
   item 3, the game thread's sampling profiler, on the bridge and MCP: water and VR live within a frame's budget
   (11 ms at 90 Hz). Reference: `prof.h`, `gpu_timer.h`, `sampler.cpp`.
27. *(Done 2026-10-17: 7a the service, 7b the reference shaders, 7c the sun's shadow map and the lights near a draw
    (blocks of the order); see "Done". What is left: Known gaps.)* **Shaders on the game's own drawing** (W S V and every mod that changes the look: per-pixel light, normal maps,
    reflections on cars, wet streets, shadows; the owner, 2026-10-17). Item 3's passes see the finished frame (its
    colour, depth, camera): what a surface is made of, its normal, its light are gone by then. The game draws with
    Direct3D 8's fixed pipeline (no shaders of its own: the lights, the lightmaps' second texture, alpha test, fog are
    device states), through dxwrapper's Direct3D 9 in both labs. The loader already sees each of its draws
    (`host/geom.cpp`'s DrawIndexedPrimitive hook: the visual, the face group, the texture) and the world's lights and
    fog (`host/gfx.cpp`). The service: a mod gives Direct3D 9 vertex and pixel shaders (compiled by the build, as
    `boxes`' HLSL) for the draws a rule picks (a texture's name, the visual's kind, the draw's class); the host sets
    them on those draws with the frame's constants (the world, view and projection, the camera, the lights, the fog,
    the material, the time) in registers one header documents (`mml/shaders/game.hlsli`), and puts the device's state
    back after each. The draws' classes (vertex-lit, lightmapped, alpha-tested, translucent, additive, fogged or not)
    each get a reference shader that draws them as the game does: switched on, the picture stays the game's (screenshots
    compared in both labs); a mod copies one and changes it. Plain Direct3D 8 (no wrapper) is not served.
28. **People's skinning extended** (R and every mod with new characters; asked on the community's Discord,
    2026-10-17: more than two bone weights a vertex, models of many bones). How LS3D skins (read 2026-10-19 in 1.2's
    LS3DF, 1.0's not yet): `I3D_singlemesh`'s vtable slot 0x9C (`ls3d+54F60`) runs on the CPU each time the bones'
    stamp changes. The mesh's vertices are sorted by bone; each bone's record (0x68 bytes) has `+0x40` vertices wholly
    its own (one matrix), `+0x44` vertices blended with one other bone (its index at `+0x48`, 1-based, 0 the mesh's
    root) by a weight each (`+0x64`): two influences at most, in the data itself. It writes position and normal
    (0x18 bytes a vertex) into a cache; `ls3d+65A70` then lights the vertices on the CPU from those normals, and the
    draw gets position, colour and UVs (FVF 0x142): no normals or bones reach the GPU. Two steps:
    - **28a, N weights on the CPU** *(done 2026-10-20: host/skin.cpp, mml.h skin_set and skin_get; the journal,
      MODDING "People's skinning", knowledge/notes/skinning.md)*: PoseLod hooked; a model a mod gives a skin (a
      file `models\<name>.skin.json` among its files: the marker is the file, not a flag in the .4ds, so the .4ds
      stays as every tool reads it; or skin_set) is skinned with up to 8 bones a vertex into the same cache, any
      joint of the mesh's subtree (past LS3D's 64), each bone with its own matrix at rest; every other model keeps
      LS3D's own code. Both builds, plain Direct3D 8 too. Seen on Tommy's weights smoothed to 4 bones a vertex
      (`tools/skin_smooth.py`): a bent knee's crease rounded in both labs. An exporter (Blender) is a separate piece
      of work.
    - **28b, on the GPU** *(done 2026-10-20: mml.h skin_gpu, MML_SHADE_SKINNED, mml/skin.hlsli; the journal; what it
      costs: Known gaps)*: while a mod asks, every person (a mod's skin or LS3D's own) is skinned by a vertex shader
      (the palette in a float texture the vertex shader reads, 8 bones a vertex) and lit as LS3D's CPU lit him (LS3D's
      own LightVertices choosing the lights, its sum repeated), the rest pose with the face's morph, MikkTSpace
      tangents; LS3D's CPU skinning, copies and lighting skipped. A rule's pixel shader gets the normal and the
      tangent, a rule's vertex shader the skinned inputs; the sun's map and the motion vectors take them. Both
      builds, the same picture; under a Direct3D 9 wrapper only.
    - **28c** *(done 2026-10-20: mml.h shader_constants, shader_vertex_data, MML_SHADE_VERTEX_DATA; host/vdata.cpp)*:
      the Discord's other asks for item 27: **a mod's own constants** (c160..c223 of both stages, per rule or every
      rule of the mod) and **its own vertex data** (a second stream mirroring each of LS3D's vertex pools: the mesh's
      normal, its MikkTSpace tangent, a float4 of the mod's, in LS3D's vertex order). Both builds; a lightmapped object
      drawn from a vertex set of its own is left out (Known gaps).
29. **The renderer's bottleneck at long view distances** (the owner, 2026-10-19: the whole city in view runs at
    about 30 fps on any machine, on two or three cores, though its triangles are few for a modern GPU). Not measured
    yet; the leads, from what is known of LS3D: one game thread does everything; every face group is a draw call of
    its own (362 to 497 a frame at the freeride's start with a 280 m far plane), through Direct3D 8 and a wrapper's
    translation; LS3D lights the vertices of what it draws on the CPU and refills dynamic vertex buffers each frame
    (Lock and Unlock per mesh; skinned people too, item 28); the sectors' and LODs' culling and the sorting run on the
    CPU too. First `profile` (the game thread sampled, named) and `shader.survey` (the draws, their kinds) with the
    camera's far plane pushed (`I3D_camera::SetRange`, `ls3d+B7B0`), to know which of them it is; then the fix that
    fits: lighting in the shaders of item 27 (static buffers, no CPU lighting), draws batched or instanced, work moved
    off the game thread where LS3D's data allows. A 64-bit process does not help a CPU-bound draw loop by itself.
    The way there is item 31.
31. **Everything on the GPU** (the owner, 2026-10-20: GPU skinning cost more than it saved, +0.9 ms a frame in 1.2
    and +1.3 in 1.0 with 48 people, because each skinned draw switched the device from the fixed pipeline to
    shaders and back and read its state with Get*; a rule shading every object cost some 4 ms a frame in 1.0 the same
    way). The fixed pipeline is left behind: every draw of the frame through shaders that stay bound, the state the
    game sets followed instead of asked, then the CPU's work moved to the GPU (skinning, lighting, vertex data that
    stays put) and the draws made fewer. What is known (knowledge/notes/game.md "How the game's world reaches
    Direct3D"): LS3D draws one face group a draw (362 to 497 a frame at the freeride's start), Direct3D's lighting
    off, the vertices lit on the CPU (FVF 0x142 or 0x242: position, colour, one or two uv), vertex fog, a handful of
    stage set-ups; objects drawn from vertex pools written when a place changes hands (host/vdata.cpp); people skinned
    and lit on the CPU when their bones or the sector's lights change (knowledge/notes/skinning.md). The sampler's
    first look (item 30): LS3D's visibility (`SetVisibleRecMainPass`, the portals) about 15 % of 1.2's game thread,
    the draws' calls into Direct3D 10 %, 1.0's vertex buffers' Lock 14 %.
    **How each step is measured** (item 30's tools, both builds, every step): MCP `bench` against the step before
    (and against the game's own drawing, A), in three still scenes (`state.time 0`) and one moving; `prof.counters`
    for the device's calls (draws, state calls by caller, Get*, locks, switches, the driver's time); `profile` for
    where the game thread goes; the picture against the game's (a difference per channel: mean, the worst, the
    image). A step is done when its picture is the game's and its own target is met in both labs.
    - **31a, the ground to measure on.** *(2026-10-26: the far scene's ground done in both labs: `render.set
      {whole_city: true}` draws the whole city, every block of the city's cache active, no occluders, no visual left
      out by its last LOD's distance, the game camera's far plane held at 5000 m, all given back by `false`
      (host/render.cpp); `render.set {occlusion, lod_quality}`, `camera.set {near, far}`, prof's `hot_ms` per visual
      class. The MCP `scene` tool: near, far, night, crowd, alike in both labs (seen); `bench {picture: true}`:
      each configuration's frame and their difference per channel; the baselines of four scenes in both clean labs
      and the reference shaders' price, in the journal (2026-10-26): far is draw-bound (31g), the crowd
      skinning-bound (31d), near visibility-bound (31h); the reference on every draw costs +4 ms near, +259 ms far.)* (1) Standard scenes, made by one call and alike in both builds: the
      freeride's start (near), the city with the far plane pushed to 1000 m and beyond (`I3D_camera::SetRange`,
      ls3d+B7B0: a call to set it, held while measured), the city by night (1053 lights), and a crowd of 48 walking
      people (the time going). (2) The picture compared: `bench` with `picture: true` takes each configuration's
      frame of the still world and gives the difference (mean and worst per channel, the pixels over a threshold,
      the difference as an image). (3) The CPU's work LS3D does per frame measured for every visual, not only
      people: LightVertices, the vertex pools' copies, PoseLod (`hot_ms` widened). (4) The baselines, recorded in
      the journal: each scene's frame, its game thread, Present, the GPU, the counters, the profile's top functions;
      and `bench` of the reference shaders (item 27) on every draw against the game's own drawing: the price of
      today's way, the number the next steps must beat.
    - **31b, the state followed, not asked.** *(2026-10-26, done in both labs: host/d3dmirror.cpp, the reference on every
      draw +258 to +52 ms in the far scene, +4 to +0.9 near; the Get* calls of a draw 0 (read once a frame), only the
      registers that differ and that the shaders read written. What is left is 31c's.)* The device's Set* calls (the outer links of item 30's counters, made
      a mirror) keep a copy of the state the game set: transforms, lights, material, fog, stages, samplers, streams,
      the vertex format. The shaders' constants come from it, each block written only when it changed (the view and
      the projection once a frame, the fog once, a draw's world). Measure: the host's Get* calls a frame 0; the
      constants' calls a draw; `bench` of the reference on every draw against 31a's (the 4 ms of 1.0 should mostly
      go); the picture unchanged.
    - **31c, shaders that stay bound.** *(2026-10-26, done in both labs: d3dmirror.cpp lends a rule's shaders,
      the game's given back lazily; the game's SetTransform kept while a vertex shader is lent; constants made once a
      state and compared only where a draw changes them. The reference on every draw: all 34 800 draws of the far
      scene through shaders, switches 0, the driver's time under the draws 12.7 to 7.7 ms; +258 ms in the morning to
      +5.5 (41.0 against 46.6) far, +0.23 near, +0.27 night, both builds; the picture: mean 0.23 of 255 far, 0.05 near.
      Not met: "equal or faster": one constants call a draw (4.9 ms far) and the host's work a draw remain; static
      geometry without a world matrix a draw (31f, 31g) is where it goes.)* With the GPU path on, every draw of the frame goes through shaders (the
      reference for each kind of draw the game makes, or a mod's rule); the fixed pipeline is not put back between
      draws, a shader or a constant set only when it differs from the bound one; the game's own fixed-pipeline state
      is still followed (31b) and becomes the shaders' inputs. The 2D pass (the HUD, the menus) and what the game
      draws outside the world keep the fixed pipeline, switched once at their start. Measure: `switches` near 0 a
      frame; the driver's time a draw; `bench` against the game's own drawing: equal or faster (the target: no
      price for being programmable); the picture the game's (mean under 0.5 of 255).
    - **31d, people skinned on the GPU, on that base.** *(2026-10-26, in both labs: the GPU's skinning follows the
      device through the mirror and lends its shaders; every person's palette in one texture, a row each, filled
      with one lock a frame (a lock a person before: 5 to 10 us each on 9Ex), the one before only for the motion
      vectors; the host's skinning shaders' constants made and compared as the rules'. The moving crowd: the GPU
      against LS3D's CPU skinning 1.0 -0.4 ± 1.2 ms (was +1.8), 1.2 -0.1 ± 0.5 (+0.9): even, not yet faster.
      LS3D's share gone (visuals.singlemesh 0.98 to 0.27 ms, skin.* to 0.2); what is left is the host's own work a
      person's draw (some 1.6 us and ten calls: the streams, the declaration, the palette) and the GPU's time
      (0.67 to 1.22 ms, the vertex texture fetches). Still world: +0.68 ms, the picture the same (0.13 %).)* Item 28b's palette and lighting in the bound shaders (no
      switch a person); LS3D's skinning, copies and lighting skipped. Measure: the crowd scene, CPU skinning
      against GPU: the GPU's faster (28b's +0.9 / +1.3 ms becomes a gain); `hot_ms` skin.* (LS3D's share gone).
    - **31e, objects lit on the GPU.** *(2026-10-26: weighed, waits: LightVertices about 0.3 ms of the night scene.)*
      The normals from 31's vertex data (item 28c's second stream), LS3D's choice of
      lights for a visual taken as for people (its LightVertices run on one vertex, or the sector's lights read),
      LS3D's lighting of objects skipped. Measure: LightVertices's time a frame (31a's widened `hot_ms`) to 0; the
      night scene (the most lights); the picture.
    - **31f and 31g, done together** *(2026-10-26, both labs: `render.set {batch: true}`, host/batch.cpp)*: each
      opaque group of a static I3D_object captured once from LS3D's own draw (its vertices lit by LS3D read from the
      pool with a NOOVERWRITE lock, put into the world, kept in the host's buffers: 31f), then drawn with every group
      of the same state in one draw (a batch a state: textures, stages, alpha test, depth and its bias, fog, samplers;
      the index buffer of the groups LS3D asked for this frame: its visibility kept exactly), LS3D's own call for the
      group not made (31g); the batches asked for so far drawn before anything LS3D draws itself (its order kept: a
      road's marks and decals on the batched ground). The whole city from 120 m up: 1.2 40.1 to 22.7 ms (34 800 draws
      to 5 100 and 922 batches), 1.0 40.1 to 22.8; near, night, the crowd even (their few hundred draws). The
      picture: far 0.27 of 255 in both builds, 1.03 % of the pixels over 8 (the silhouettes' edges: the vertices put
      into the world on the CPU), near 0.04, night 0.015. Left to
      LS3D: blended groups, environment maps, the backdrop, depth not written or tested, objects that move (twice in a
      second), objects with one such group (their layers keep LS3D's order), the people and every other visual class.
      *(2026-10-27: an object whose groups are all batched is not given to LS3D's I3D_object::m_AddFGroups while
      nothing it would do changes (`render.set {batch_objects}`, on with `batch`): its groups asked for at once, the
      batches drawn at their place in LS3D's sort; the whole city from 120 m up 1.2 21.96 to 18.48 ms, 1.0 21.90 to
      18.56 (the picture the batches' reference: 1.0 against LS3D 0.276 of 255, 1.04 %); near -0.05 ms, night
      -0.03 to -0.04, the crowd the same, in both builds. 10 262 objects, 26 800 groups a frame not through LS3D.
      The batches' memory held: a group not asked for in 30 s is dead (the city's streaming makes its blocks' objects
      again elsewhere), a batch a quarter dead is rebuilt, every 300 frames whatever its size: far, near and far
      again three times in 1.0 keeps 3.6 million vertices and 845 MB of address space free (it was 6.5 million and
      608 MB).)*
      Opt-in until it has been driven through the missions. Not done: the lightmapped objects (I3D_lit_object), a
      Reset on DXVK (the batches' buffers are D3DPOOL_DEFAULT), the rules' shaders on batches.
    - **31f, vertex data that stays put.** Each LOD's vertices uploaded once into buffers of the host's (positions,
      uv, normals: what the GPU needs, lit or skinned there) and drawn from them; LS3D's pools and their copies left
      unused for those draws. Measure: locks a frame and their time (1.0's 14 % of the game thread), the far scene.
    - **31g, fewer draws.** What stays the same from frame to frame merged: a sector's static face groups by
      material into one buffer and one draw, repeated models (lamps, trees, cars of one model) instanced. Measure:
      draws a frame, the driver's time, the far scene's frame (item 29's 30 fps).
    - **31i, the game's buffers renamed.** *(2026-10-27, done in both labs: host/vbrename.cpp, `vb.state`, `vb.set`,
      `vb.check`, `vb.selftest`.)* LS3D locks its vertex and index pools whole with no flags (1.2 lod::SetUV for the
      env-mapped objects, 1.0's pool lock ls3d+A9D0; 1.0's DrawIndexedPrimitiveList once for each person's shadow): each
      lock waited for the GPU. Every D3DPOOL_DEFAULT buffer the game makes (64 KB and more) gets a copy in memory
      (MEM_WRITE_WATCH) its locks are given, and copies of ours on the GPU the pages written go into at the Unlock, one
      the GPU no longer reads (event queries), drawn from then on; NOOVERWRITE and DISCARD kept as the game asked, rings
      given back. A/B against the game's own locks (`vb.set {rename: false}`), one lab at a time, a quiet machine: the
      menu 1.2 0.750 to 0.694 ms, 1.0 0.761 to 0.713; near 1.2 1.435 to 1.206, 1.0 1.548 to 1.264; the crowd 1.2 6.77
      to 6.16, 1.0 6.94 to 5.87; far 1.2 37.08 to 34.69, 1.0 39.77 to 36.88; far batched (1.2) 24.49 to 22.00. The
      picture the game's (the scenes' own flicker); `vb.check` 0 pages differing in both. With the GPU busy (other
      programs) far more: near 6.9 to 2.2 ms. The whole city: 176 buffers, 22 MB in memory, 40 MB of copies.
    - **31h, the visibility.** *(2026-10-26: measured on the batched far frame, 1.2: SetVisibleRecMainPass about
      13 %, 3 ms (near 15 %); it tests each child against the four planes again whatever its parent's result: an
      "inside" mask handed down is the first step. Before it: m_AddFGroups skipped for objects whole in batches
      (JOURNAL, 2026-10-26, "the request made cheaper").)* Not the GPU's work but the far scene's other bottleneck: LS3D's portals and frame
      walk on the CPU. After 31a's numbers: cached per camera cell, made cheaper, or occlusion moved to the GPU
      (queries, a depth pyramid). Measure: the profile's share of `SetVisibleRecMainPass` and the portals at 1000 m.
    Under a Direct3D 9 wrapper only (dxwrapper, DXVK), as items 27 and 28; plain Direct3D 8 keeps the game's own
    drawing. The order may change with 31a's numbers: a step whose share is small waits.
32. *(Done 2026-10-21: 32a to 32f, each seen in both labs; the ragdoll's own repository is next, the owner's.)*
    **The ragdoll's toolkit** (R; the owner, 2026-10-21: the ragdoll becomes a loader mod in a private repository of
    its own, and the loader gives it everything it needs first). What mafia-ragdoll's host and core do with raw hooks
    and addresses (its `hits.cpp`, `knock.cpp`, `getup.cpp`, `frame_life.cpp`, core.cpp's pedestrians) becomes host
    services for any mod, both builds, each with its bridge method, its offline test, MODDING and the Rust crate:
    - **32a, a person's hit before the game's** *(done 2026-10-21: mml.h hit_filter, human_hit, pedestrians_list;
      host/hits.cpp, host/pedestrians.cpp; MODDING "Hits before the game")*. A mod's filter on every hit a person takes, before the game reacts:
      C_human::Hit, the pedestrians' Hit, and a bullet on a pedestrian before the system's Hit wakes the element (a
      dead one would cry out). It sees the hit (type, dir, pos, damage, attacker, the part) and lets the game have
      it, changed or not, or takes it (the game's Hit does not run: a corpse's hit is the mod's). HUMAN_HIT and
      PEDESTRIAN_HIT tell a taken one as taken. And `human_hit`: the game's own Hit called on a person or a
      pedestrian (a knock-down by a body is the game's car hit with no car and no damage: its fall, its get-up).
    - **32b, bullets on a mod's shapes for a person** *(done 2026-10-21: mml.h bullet_shape; host/hits.cpp; a dead
      C_human's own collision follows his bones, a dead pedestrian's is out of the grid: knowledge/notes/game.md)*. A mod gives a person's body as capsules (a ragdoll's parts,
      wherever the body lies); the bullets' ray (collRayTest from the bullets' tick) tests them too, and the nearest
      nearer than the game's hit is given to the game as a hit on that person (his own collision object, the game's
      part test for a C_human: the blood, the part, the Hit, then 32a's filter). The exclusion list the bullets'
      tick keeps and a guard against the same stretch given again are the host's (mafia-ragdoll hung the game so).
    - **32c, a frame's release told** *(done 2026-10-21: mml.h frame_watch; host/framelife.cpp; MODDING "A
      frame's release")*. A mod watches the frames it keeps (a model, its bones); the host tells it
      before LS3D frees one (I3D_frame's and the meshes' Release reaching zero), so nothing is used after free.
    - **32d, traffic pedestrians as people** *(done 2026-10-21: humans.cpp and anims.cpp take an element; MODDING "Hits
      before the game")*. Their elements listed (with their model, place, health), their
      skeleton read and posed (human_skeleton, bone_set), handed back by human_get_up (getup.cpp's way: out of the
      wait, the collision back in the grid, pedAnimStart), and hit (32a's human_hit, pedHit).
    - **32e, drawing in the world** *(done 2026-10-21: mml.h draw_world; host/worlddraw.cpp; MODDING "Drawing in
      the world")*. Lines, boxes, spheres and capsules in the world's space, tested against the
      frame's depth or over it, from mods (each frame or held for a time) and from the bridge (`draw.world`): what a
      physics mod draws to see its bodies, joints and contacts.
    - **32f, seen in the game** *(2026-10-21, both labs: a corpse's skin follows bones written 8 s after his death;
      a dead pedestrian's element and model stayed 2 minutes beside the player, not given to a new pedestrian: its
      recycling not seen yet; bullets on a corpse: 32b)*. Whether a dead person's skin follows bones a mod writes after his death animation
      ends; what the traffic does with a dead pedestrian's element (kept, recycled: 32c tells it); a corpse hit by
      a bullet where the body lies, in both labs.

### Tier 2: the game's world as data, read and changed

6. *(Done 2026-10-16: 6a the list, the skeleton, poses; 6b animations, getting up, the pedestrians' hits, 1.0's
   fields; a model's (a prop's) animations with block 6b of the order, 2026-10-17; see "Done". What is left: Known
   gaps.)* **People, skeletons, animations** (R K F; S W as pushers). Every `C_human`, the traffic system's pooled ones too,
   as a list (the constructor's hook already sends `HUMAN_CREATED`; no list is kept); traffic pedestrians' elements
   and their own Hit (`0x4588D0`) as events; the bones by name, a pose read in one call (the 18 joints, the model
   root), written back before Render (item 3); handing a body back to the game (getting up); the game's animations
   and a mod's own (item 2) played on a person or a model, blended, stopped, their state read. 1.0's fields for
   bullets, getting up and trams (zeros today). Reference: the host's `listHumans`, `ragdoll.cpp` (`PoseSnap`),
   `getup.cpp`, `hits.cpp`; the scripts' `human_playanim`, `model_playanim`.
7. *(Done 2026-10-16: 7a, shots, explosions, cars blown up, deaths with their killer, vehicles entered and left; 7b,
   what a bullet struck, cars' crashes, falls, items, money; see "Done". What is left: Known gaps.)* **What happens, as events** (R W S C). A bullet's path and what it struck (the game's shot queue, `NewShoot`
   0x5A84A0), explosions (place, radius, force), a car striking a person or a thing, falls, deaths with who killed
   whom, a car entered, left or stolen, an item picked up, money changed, a mission's objective done, the mission
   won or failed: today only a hit on a `C_human` and the missions' opening and closing are told. Reference:
   `hits.cpp`, `knock.cpp`, core.cpp's shot hook.
8. *(Done: 8a 2026-10-16, the questions in `mml.h` (a ray, a sweep, the actors near a point, the collision's shapes, the
   ground under a point) answered by the game's own tests; the water's height (6a), the files each model came from and
   the `.4ds` read (6c), the drawn triangles around a place and cars' meshes posed (6d); see "Done". What is left:
  Known gaps.)* **The world's geometry and questions about it** (R S W K P F). The file each loaded model came from (hooked from
   the process's start: only the loader is there that early); the triangles of what the game draws around a point
   (cached, fed a few pieces a tick), the collision grids (static primitives, dynamic objects with their owners),
   cars' meshes posed with their parts, an index of every `.4ds` in the archives and its parser; one scan shared by
   every mod. Questions in `mml.h` (not only C++'s `game.h`): a ray, a sweep, what overlaps a box or sphere, the
   ground's and the water's height under a point, the actors near a point. Reference: `scenery.cpp`,
   `visual_meshes.cpp`, `collision.cpp`, `game_collision.cpp`, `model_index.cpp`, `model4ds.cpp`, `car_meshes.cpp`.
9. *(Done: 9a 2026-10-16, the frame drawn from a mod's camera, a world point on the screen and back; 8a of the order
   2026-10-17, the game's camera modes and a field of view it keeps; see "Done". What is left (its distance, an aim
   from another camera): Known gaps.)* **The camera** (V R K P). The game's camera read and set (position, orientation, field of view, near/far), its
   projection replaced after the camera's own update (VR's per-eye frusta), the view decoupled from the aim, a camera
   of a mod's own following its own rules (a skateboard's, a plane's chase camera), a free camera; a world point to
   the screen and a screen point to a ray (markers, aiming). Reference: `freecam.cpp`, `ragcam.cpp`,
   `scene_camera.cpp`.
10. *(Done 2026-10-16: 10a the freeride's money, health, the inventory and its rounds, items taken; 10b a mod's
    own items; 10c the statistics and the profile's progress; see "Done". What is left: Known gaps.)* **The game's state and progress** (C F P). Money, health, the inventory and ammo (read and changed), the
    mission's objectives and its outcome, the game's statistics (kills, cars stolen, distance), the profile's
    progress (chapters, freeride unlocks); a mod's own items in the items' table (a fishing rod, a fish).
11. *(Done 2026-10-16: 11a the scene's lights, 11b the car exhaust and `particles.def`, 11c the game's particles
    moved, 11d the weather; see "Done"; what is left: Known gaps.)* **The game's effects as data** (S W P). Particle emitters and the car exhaust (`0x4DEE90`) read, moved or
    replaced; `tables\particles.def`'s records; the weather's parameters; the scene's lights. Reference:
    `smoke_game.cpp`, `effects.cpp`, `frame_life.cpp`, `scene_light.cpp`.

### Tier 3: building blocks for new things in the game

12. *(Done: 12a 2026-10-16, props made, placed, attached, shown, removed; 2026-10-17 (block 6b of the order) their
    animations and physics; see "Done". What is left: Known gaps.)* **Props** (F K P R). Models placed in the world without being actors (a rod, a fish, a board), moved every frame,
    attached to a bone or a car's part and detached, shown, hidden, removed; with a collision shape when asked
    (the scripts' `model_create` and `create_physicalobject` are partial cases).
13. *(Done 2026-10-16: see "Done"; what is left: Known gaps.)* **Sound** (F K P C S W). The game's sounds and a mod's own (item 2) played in 2D or in 3D at a point or attached
    to a frame, looped, their volume and pitch changed live (an engine's note follows its revolutions), stopped;
    the music.
14. *(Done: 14a 2026-10-16, keys and actions kept from the game, the player locked, a car's physics replaced;
    2026-10-17, a mod's keys on its settings page and the game's airplane flown by a mod; see "Done". What is left
    (actions in the game's controls menu, riding a vehicle that is not a car): Known gaps.)* **Control** (K P F V). A mod's keys and buttons taken so the game does not also act on them; actions of a mod's
    own, bindable in the game's controls menu like its own; the player's movement handed to a mod (a skateboard
    moves him, the game's walking stands aside) and given back; a vehicle's physics replaced by a mod's (a plane's
    flight on a car's or an airplane actor's body: `C_airplane` exists); entering, leaving and seats of a mod's
    vehicle (the game's using-objects).
15. *(Done 2026-10-16: see "Done"; what is left: Known gaps.)* **Interaction** (F P C). Use-points with the game's own prompt ("Fish" at the water's edge), zones with enter and
    leave events, timers of the game's clock (they stop with the pause).
16. *(Done 2026-10-16: see "Done"; what is left: Known gaps.)* **The HUD** (C F P V). Pictures and textures in the 2D layer (an achievement's icon, a plane's instruments:
    drawing has text, lines and rectangles only), notifications in the game's style (its console, `console_addtext`,
    with a mod's own texts), markers at world positions, the compass's and the map's target.
17. *(Done 2026-10-16: see "Done"; what is left: Known gaps.)* **A mod's state in the game's saves** (C F). A mod's data written with each save slot and read back when that
    slot loads (and per profile), so its state follows the player's game, not only its data folder.
18. *(Done 2026-10-17: see "Done".)* **A tuning panel** (all). A mod's settings shown and changed live in the game: a page made from its
    `config.json` (sliders, check boxes, selectors from the menus' constructor), so dozens of parameters need no page
    written by hand.

### Tier 4: what only exists for 64 bits

19. *(Done 2026-10-18: the sidecar, its channels and shared textures, PhysX 5's first user: see "Done"; left: VR's
    question, and PhysX's GPU part: below.)* **The 64-bit sidecar** (the owner's decision; S R with PhysX 5, V if a runtime needs it): `mml-sidecar64.exe`,
    started and watched by the host, loads 64-bit mods (the same kind of manifest, built for x64), their faults
    isolated and their reloads hot as 32-bit mods'. Shared memory between the processes: channels a frame (the
    game's state out: actors, bones, car bodies; results back: poses, forces) and calls both ways for what is rare;
    Direct3D 11 textures shared across the processes, so a 64-bit side can draw or simulate into the frame. The
    first user and the test: PhysX 5 stepping a body the game shows, with a frame's round trip measured; the design
    is fixed against that measurement, not before. Whether the VR runtimes (OpenXR, OpenVR) take a 32-bit process
    is to be checked: OpenVR ships a 32-bit library; if OpenXR's runtimes do not, VR is the sidecar's second user.
19a. **What 32 bits cannot do: PhysX's GPU part** (the owner, 2026-10-18: the crates only showed that the way works; the
    test is what was impossible before). Particles (PBD: water, smoke as particles), cloth and deformable bodies (FEM
    soft bodies) on the GPU, in a 64-bit half, shown in the game (a shared texture, or meshes). Needs the CUDA Toolkit
    12.8 to build PhysX's GPU projects (`PhysXGpu`, a DLL beside the half) and a Volta GPU or newer to run.
    *(2026-10-18: NVIDIA Flow 2's smoke and fire done first, the owner's ask: `flow_smoke`, see "Done". PhysX's GPU part
    is built (CUDA from `tools/deps.py cuda`, `mml_physx_gpu`) and `physx_gpu` (water, cloth, a jelly) loads on the GPU
    in both labs. 2026-10-19: seen working in both labs (water, cloth, a jelly; MODDING "PhysX's GPU part"): the water
    no longer falls through the game's ground (speculative CCD, 8 iterations), its thin sheet is drawn as a wet film.
    Left: the film mirrors only the fog's colour (no reflection of the world: a screen-space reflection would), the
    sheet's edges are its particles' clusters (round blots, not a puddle's line), 32 768 particles (30 m3, the default)
    is a lot of water for a street.)*
19b. **Collision from the visible models** (the owner, 2026-10-18): the physics meets what the player sees, not the
    game's boxes, spheres and capsules. The host already gives the meshes the game draws (`scene_pieces` around a box,
    `actor_meshes` an actor's parts posed): the static world as their triangles, a prop as the convex hull of its
    `.4ds`, people and cars as their posed parts.

19c. *(2026-10-19: made, `dlss_nr`; NVIDIA's model itself not seen yet: below, "Known gaps".)* **NVIDIA DLSS 5 Neural
    Rendering over the game's own frame** (the owner, 2026-10-19: the game as it is, no ray tracing, with DLSS 5 NR;
    a guide for a friend's RTX 5060). NGX's DLSSNR through Vulkan in a 64-bit half, the frame, its depth, motion
    vectors and a mask from the graphics bridge, the picture back under the HUD; settings, a hotkey, a split screen.
    *(2026-10-24: DLSS as designed: the bridge's upscaler, `gfx_upscale`: the world drawn at the mode's render size,
    the jitter in the projection, the textures' mip bias DLSS's, the HUD at the frame's size; the devices ordered on
    the GPU under DXVK (shared fences), and DXVK in the dlss_nr pack; the frame's times in the log once a minute.)*

### Tier 5: the agent's own tools (to write and debug those mods)

20. *(Done 2026-10-16: see "Done".)* **Waiting for what happens** (A). The bridge keeps the last events (item 7's, missions, actors destroyed,
    programs ended, mods faulted) with a sequence number; `events.since {seq}`, `events.wait {type, filter,
    timeout_ms}`, MCP `wait` ("until the mission is loaded", "until he dies").
21. *(Done 2026-10-16: see "Done".)* **`native.call`** (A). Any game function called from the bridge by its address and convention (thiscall,
    stdcall, cdecl, fastcall; integer, float, pointer and string arguments; a fault guarded): a hypothesis in one call.
22. *(Done 2026-10-16: see "Done".)* **Hardware watchpoints** (A; from Later). Who writes or reads a field, on the bridge and MCP; the handler never
    reads the watched address (a recursion crashed the game once). Reference: `hwwatch.cpp`.
23. *(Done 2026-10-18: see "Done"; a body falling into the river and a road tunnel are in Known gaps.)* **Tests in
    the real game, as scripts of steps** (A). Python over the bridge (`tests/game/`): start, spawn,
    teleport, input, wait for an event, check a value, screenshot; pass or fail. First cases from the measuring mods:
    a car hits a person, a body falls into the river, an exhaust in a tunnel, a camera turned, a prop held in a hand.
24. *(Done 2026-10-17: see "Done".)* **Structures by name** (A). `inspect <addr> as C_human` (and other classes):
    fields named and typed from `game.h` and the decompile's layouts, kept in `knowledge/` as tables of offsets.
25. *(Done 2026-10-17: see "Done".)* **Crash triage in one call** (A; from Later): the named stack, the log's last
    lines and the last taps' calls.
26. *(Done 2026-10-18: see "Done"; driving to a place, the scripts' events to a loader's program and the people's
    models listed are in Known gaps.)* **Orders for the people made** (A, for test scenes). Walk or drive to a
    place, follow, attack, flee: the AI's own jobs and the mission commands that give them, as `world.*`; the
    scripts' events (`setplayerfireevent`...) to a program of the loader's; people's models listed.
30. *(Done 2026-10-20: the journal; MODDING "Measuring the frame".)* **Measuring without guessing** (A; the owner,
    before item 29): each frame's record (Present's blocking, the game thread's CPU, the GPU's span), the device's
    calls counted by kind and caller with the driver's time under the draws, the sampler's stacks checked frame by
    frame and made functions (the loader's by its PDB, 1.0's by the projects' function bounds), two configurations
    compared in one run with an interval (`bench`), a still world (`state.time`).

## Later

- [Mafia-RE source lookup and native hosts](MAFIA_RE_X64.md) (2026-12-20).
  Offline work covers local GAME and LS3DF source lookup, twin evidence, a PDB
  and retail ABI audit, an embedded x86 build and an x64 presentation adapter.
  Both have typed mission, actor, matrix, health, money and inventory bindings.
  Their shared state tracker reports death, boarding, exit, landing, item
  changes and money. Validate native gameplay callbacks in both ports. The x64
  adapter now uses [runtime discovery](DISCOVERY.md) and validates the installed files.
  Both registered labs reached freeitaly, reloaded C and Rust DLLs and
  started the sidecar. Both retail labs passed 25 live checks. Hf1 has a
  working viewport. Shutdown, Hf1 pedestrian pursuit and both restore
  paths passed live checks. Both labs passed automated profile and named
  save selection. Hf1 now reads AI segment records at the disk width.
  The Hf1 inventory reader passed Railway Crossing from retail and
  its own native Free Ride restore. Both widths have a paired game
  regression driver and a save manager fixture. Timers, actor zones and
  full-width crossings passed live. Model filenames and .4ds metadata
  matched in Free Ride. Scene lights, Dusk, native frame lifetimes and
  posed rigid meshes passed both live. Native collision queries, materials,
  water and Probe pass the paired scene test. Mod-owned props, model
  animations, 2D and 3D audio and music pass paired-10, including Hf1 Ogg.
  Car bodies, suspension contacts and Engine Note pass paired-12 in both
  ports. Paired-13 checked player locking and Hover from a sleeping car.
  Paired-14 passed the HUD and marker test alongside both retail builds.
  Paired-15 checked solver and contact events, including threshold isolation.
  Paired-16 checked mission programs and debug_text, including mod reload.
  Paired-18 verified temporary actors and final release of both models.
  Paired-20 checked road and footpath indices across two city variants.
  Paired-21 checked scripted orders, removed targets and AI driving.
  Paired-22 checked native use points, selection, cancellation and ownership.
  Paired-24 checked pedestrian identities, filtering and native damage.
  Paired-26 checked scaling through Bounce and native rail travel.
  Paired-27 checked 3D lines on both private DXVK runtimes. Also checked
  the Win32 path with the system D3D8 renderer.
  Paired-31 checked Developer Tools, native camera modes and owner cleanup.
  Paired-38 through -40 checked both landings with settled cars.
  Paired-44 checked the graphics bridge, owner arbitration and hardware fog.
  Paired-45 through -47 checked UI capture, deforming motion vectors and
  centred overlays with FSR Quality, DLSS Quality, DLAA and hot reload.
  Check software fog, hardware Frame Generation and Neural Rendering.
  Paired-48 checked independent CPU-skinned SNGM geometry on two people.
  Paired-49 checked stock menus, custom pages and mod settings.
  Paired-51 and -53 checked the profile, reset confirmation, statistics
  and the Telemetry example. Paired-54 and -55 checked SDK item ownership,
  persistent IDs and a populated story garage. Paired-57 and -58 verified
  the animation catalog, native playback, impact and get-up ownership.
  Paired-61 checked traffic exclusion and real box clearance. Both retail
  builds also passed three physical get-up obstacle repetitions.
  Paired-62 and both retail games passed the secondary-view, stereo,
  scoped visibility, sound and backdrop checks. Check facial SMMR and
  GPU palette data. Paired-64 and both retail games passed submitted
  draw observation, capture, hide/restore and buffer consistency checks.
  Shaders and shadows passed the four live builds. Bring draw
  collection to the ports. FSR passed concurrent view load and
  recovery after a delayed sidecar startup.
  Keep the mission load comparison in tests/game/mission_load.py. Hf1
  now resolves fallback collision names in a bounded batch. All four
  builds index block names and longer script register lists. The x64-only
  follow-up indexes changing scene names, resources and missing texture
  paths, lets GameInit finish vehicle settling and reads cached archive
  blocks on workers. All five Free Ride variants use the same path.
  Shared 64 KiB page plans passed three saved states and those five
  direct entries. Synthetic tests cover replacement, corrupt bodies
  and indices, and a missing donor. Hf1 checks the two logical archive
  cursors and native texture choices. Six saved states passed the
  synchronous return test, including a moving start. Hf1 retains large
  archive reads across same-scene restores and scopes scripted change
  reads separately. Measure through update four as well as the first
  tick. Compare first capture, repeats and same-scene restore separately. Keep the
  scene and device on their owner thread. Investigate remaining setup
  and sound costs without postponing simulation or playback.
  The [Hf1 RAM library](MAFIA_RE_X64.md#hf1-archive-resources-in-ram)
  prepares complete immutable archive files at startup. Compare immediate
  and ready-library loads with the previous page reader. The
  [prepared resources](MAFIA_RE_X64.md#prepared-hf1-resources) now
  include detached models, opaque images, the indicator map, PCM,
  Vorbis streams and per-entry placement vectors. The earlier
  `--compare-ready` and `hf1_scenes.py --music` runs have a different
  scope. Keep repeated selection, loose-file precedence, buffer
  refill and playback shutdown checks separate from entry timings.
  Use the [Hf1 entry test](MAFIA_RE_X64.md#hf1-first-frame-and-player-control)
  with a fresh process per selection. The [December 22 comparison](JOURNAL.md#december-22-hf1-final-entry-comparison)
  covered both prepared paths in alternating order over 103 saves and
  immediate selection over the same list. All 103 showed the first
  world update. Of 95 observed controlled frames, 38 arrived within
  five intervals at 60 Hz after preparation. All 55 saves with
  streamed city blocks remain above this bound.
  Preserve the measured start at the actual selection and record the
  first frame, unlocked dispatch, controlled frame, subsequent gaps,
  lighting and block completion, and process exit code. Keep the
  prepared control for paired comparisons. Prioritize visible parts
  of streamed blocks. Reduce the impact of deferred work on subsequent
  frames, especially when scripts apply a change on the second tick.
  Keep the actor and collision state local to the
  mission and always respect script locks. Separate further timing
  work on vehicle and pedestrian initialization from the remaining
  OpenBin and collision costs. The owner handles mission-to-mission play.
  Exercise Win32 device loss explicitly after the wait fix. Check text,
  geometry placement and HUD updates in gameplay.
  File overrides, timed internal input, key and action capture have two-width
  stand-in coverage. Both menus opened Load Game with the emulated mouse.
  Hf1 now confines the Windows pointer to the focused game client.
  Keep the interactive focus and release test in tests/game/hf1_cursor.py
  separate from unattended background runs.
  Keep the [Garage and Harbour tests](MAFIA_RE_X64.md#garage-single-waypoint-crash)
  and [chase regression](MAFIA_RE_X64.md#saved-chase-routes) on Hf1 as
  loading changes. Check the duration from the load request through the
  first submitted gameplay frame, progress paints and earlier submissions.
  Keep the 103-entry sweep, obstructed walk and in-process session
  checks in [Hf1 transitions](MAFIA_RE_X64.md#hf1-transitions-to-the-first-presented-scene).
  Check [desktop startup](MAFIA_RE_X64.md#hf1-desktop-startup) with
  `hf1_startup.py --runs 5` after changing the x64 factory or launcher
  only for a user-requested interactive run. It activates the window.
  For unattended work use a managed windowed background launch.
  Separate time to engine attachment from time to the working menu.
  Measure a fresh Windows boot separately when available.
  Include `hf1_scenes.py --transitions` when changing presentation.
  Keep menu-only submission independent of world ticks. Time the first
  submission without a transition delay, during warm-up and after it.
  Keep the per-close sound balance and two steamship releases in
  the repeated city transfer test.
  Keep the Hf1 texture handover bounded by file, device and texture
  lifetime. Run the six-city `--session --check-maps` regression when
  changing the transfer or asset watches. Measure fresh entry, scene
  replacement and same-scene restore separately.
  Check episode changes, geometry on the first presented frame and
  directory overrides before accepting further speedups.
  Check x64 dump reporting separately. The inspection summary truncated
  addresses and omitted the AMD64 registers for PID 3180.
  Check scaled viewports and add mod-owned menus.
  The sidecar, outer-scene render callbacks, reset lifecycle and projection
  also have offline coverage. The world_marker C++ example uses actor
  motion, transforms and projection. Test the traffic and actor lists
  against real missions. Skeleton and frame access now include pose batches
  and puppet. Camera arbitration and orbit_cam have offline coverage.
  Continue with game menus, traffic movement takeover,
  city streaming around an overridden eye and gameplay services. Keep retail
  addresses isolated. Use `sdk.capabilities` to identify missing SDK services.

- *(Done 2026-10-17, block 9c: restore points; see "Done".)* **State snapshots for experiments** (a car's state is
  there: `car.save` / `car.restore`): the game's own save and load used as a restore point, to repeat an experiment
  from the same moment.
- *(Done 2026-10-17; see "Done".)* **Rust mods**.
- *(Done 2026-10-18; see "Done".)* **The knowledge base for 1.0**.
- *(Done 2026-10-18; see "Done".)* **Ghidra behind MCP**.
- **Publishing**: CI for the offline tests.
- **Every format of models, textures and animations** (the owner, 2026-10-20: if it costs no speed; not now). The
  loader already answers the game's own file opening from the mods' `files\` (files.cpp, dtaOpen): a texture of
  another format (PNG, TGA, DDS with its mipmaps and block compression), a model (glTF, FBX, OBJ) or an animation
  (glTF's, FBX's, BVH) converted once, when the game opens it, into what LS3D reads (its BMP and TGA, .4ds, .5ds),
  and kept converted in the mod's data folder: nothing changes in the frame, the cost is the first load's. What LS3D
  cannot hold (more bones a vertex, normal maps) goes through items 27 and 28.
- *(Done 2026-10-21; see "Done".)* **The game's videos**.
- **Motion vectors without a mod** (the owner, 2026-10-20): a bridge method that asks for them and draws dlss_nr's
  check view (the frame before moved by them against this one) over the frame, so an agent checks them with no mod
  enabled (today only dlss_nr asks for them and shows them).

## Taken out or changed

2026-10-14, the first review (the owner: the roadmap was the agents' work and may hold absurd items):

- **"The time of day"**: the game has no clock. Day and night are separate scenes (the freeride's `freeitaly` and
  `freeridenoc`; a mission's own); `GAME_NIGHTMISSION` / `C_game::SetNightMission` (0x47B590, `C_game + 0x2D44`)
  only switch what lights do at night (cars' lamps), not the sky (MafiaOnline's notes agree). Night is the night
  freeride: the start takes it (done, 2026-10-14).
- **"A knock-down that always works"**: a ragdoll mod's own work, on items 6 and 7.
- **"Scenarios run by the loader"** (a file of steps the loader plays): a second scripting engine inside the game for
  what a script outside does with the bridge; what was missing is waiting for an event (item 20). Now item 23, in
  Python.
- **"LuaJIT script mods"** and **"`lua.eval` for agents"**: argued as "a hypothesis tried in five lines without
  building a DLL", which `mem_read` / `mem_write`, `tap`, the script machine and hot reload now cover; the one thing
  missing, calling any game function by its address, is item 21. Dropped for good by the owner (2026-10-17: a
  Lua runtime would serve people writing gameplay scripts, not the agents who write the mods here); LuaJIT is no
  longer pinned in `tools/deps.py`.
- **"The 64-bit sidecar"** was taken out as having no user, and put back the same day by the owner: modern libraries
  (the latest PhysX first) exist only for 64 bits; item 19.

2026-10-14, the second (the owner: the toolkit for a ragdoll, water, smoke and VR mod; old tasks kept, duplicates
merged, sorted by importance):

- **"mafia-ragdoll on the loader"** (Later, original 2026-10-14 decision): the monolithic port task was taken
  out of this repository; its host/core needs became items 1, 3 to 9 and 11 as services for any mod.
  The later ragdoll port lives in mafia-ragdoll-mml, with the original source retained as reference.
- **"Events to MCP as they happen"** and the events for mods: the mods' events are items 6, 7 (people, what happens);
  the agents' stream is item 20, which carries them too.
- **"Profiling"**, **"Hardware watchpoints"**, **"Crash triage"** moved up from Later (items 5, 22, 25): water and VR
  need the frame's budget measured; watchpoints and triage are how engine work is debugged.
- **"Orders for the people made"** moved down to the agents' tools (item 26): none of the four mods needs it, test
  scenes do.

- **The goal widened** (the owner: "something silly too: fishing, skateboarding, a working airplane, achievements;
  the toolkit must be strong enough for anything a user thinks of"): what such mods need and the four engine-deep
  ones did not became items 2 (a mod's own files in the game), 10 (the game's state and progress) and Tier 3 (props,
  sound, control, interaction, the HUD, a mod's state in the saves); animations joined item 6, queries item 8,
  the game's events item 7, a mod's own camera and world-to-screen item 9.

2026-10-17, the Rust crate:

- **"A `#[mml_mod]` entry macro"**: an attribute macro needs a proc-macro crate of its own (syn, quote) in every
  mod's build for what one declarative macro does: `mml::entry!(load)` makes the three exports around a plain
  `fn load(host) -> Result<(), E>`.

## Known gaps

- **Radeon Free Ride and Frame Generation (2027-01-01).** The four
  [tester logs](JOURNAL.md#2027-01-01-radeon-free-ride-log-review) show
  provider 4.1.2 on an RX 6600. Two end during the first second in the
  full city. The local RTX 3070 runs provider 3.1.6. Heavy automatic FSR
  Quality and Off transitions passed with the three supplied mods. Retest
  the 26-mod combination on the affected PC, keeping the route and quality
  fixed. Compare Auto, `fsr_version=3` if offered, and Off. Preserve a
  matching dump and driver details if the failure returns. Qualify native
  DLSS-G on a supporting GPU separately, including late replies, quality,
  multiplier changes, reload and exit. The presentation stand-in covers
  output scheduling only. Exercise the original scripts, weather and
  drawing mods together. The local probes share all nine reported sites.
  Verify any mod that consumes an entry without forwarding it.

- **Other x64 entry points (2027-01-01).** The three normal Mafia 2027
  launchers and Hf1 with its menu argument passed the optional
  [x64 ASI route](X64_STARTUP_PLAN.md). It selects MML's private DXVK.
  Keep validating new game layouts, launchers, competing ASI hosts and
  custom renderers individually. Preserve existing wrapper files and
  launcher integrity requirements. The stock Mods game exited abnormally
  on window close even without MML. The adapter can protect only the
  active game. [Original request](JOURNAL.md#2026-12-24-unchanged-x64-launch-requirement).

- **Large unpacked distributions (2026-12-24).** The archive warm-up cannot
  prepare loose files as archive entries. On one package it also competed
  with the game for minutes. The new converter removes much of the CPU
  cost for high-resolution textures. Even with repeated pixel cache hits,
  file reads, decoding, mip generation and GPU work remain. Measure those
  separately. The archive worker can still exhaust its headroom on this
  package. Keep the two unavailable preload capabilities explicit when off.
  Investigate remaining sound and animation misses before claiming asset
  parity. The Win32 ASI set, retail Fusion Fix, ReShade and MKV intro still
  need individual x64 equivalents or validation. A synthetic texture test
  does not establish a safe memory budget for gameplay.

- **Intermittent lab results (2026-12-23).** One background start
  reported foreground activation. The Win32 port missed the first-shot
  deadline in one order test and the hit deadline in another. A traced
  repeat passed all 27 checks on both ports. Keep the shot, hit, actor,
  background and clean exit assertions. If this recurs, capture the
  line of sight, actor positions and event sequence at the failure.
  See the [paired observations](JOURNAL.md#2026-12-23-transmission-control-and-final-discovery-checks).

- **Engine changes outside known layouts (2026-12-23).** The tested
  [x64 derivatives](MAFIA_RE_X64.md#mafia-2027-archive-comparison) passed
  gameplay checks on copied base assets. New instruction sequences, object
  layouts, renderer entry points or worker lifetimes can require new evidence.
  Retain explicit rejection of ambiguous matches. Validate extra package
  content and launcher-specific settings separately.

- **Win32 mod compatibility, 2026-12-22.** A PE32 mod on Hf1 sees the
  actual game ID. Ragdoll 0.1.74 rejects that string during its load,
  even with the legacy manifest accepted. Keep diagnostics visible.
  The [24 process-local calls](COMPAT32.md#coverage) still require native
  code. The physical wheel test needs an actual bound controller.
  One Mafia-RE x86 session ended with zero ticks and no dump. Investigate
  if this recurs. Its repeat and the paired suite reached gameplay.

- **Retail validation, 2026-12-22.** Keep separate test configurations
  for the published Ragdoll hotkeys, development builds, legacy water
  controls and the current world-ray path. The January 1 rendering
  control test checks the declared panel layout and passed both layouts
  in both games. Planar reflection, painted sky and flat-water brightness
  assertions still need their appropriate fixtures. Both labs passed 32
  world-ray checks. The 5 km depth fit exceeded the requested texel size in one
  view on each build at the 16384 texture limit. At 1 km the depth cases
  passed. The three-second MCP screenshot timeout can expire during
  shadow surveys and changes of renderer settings. See the December 22
  [retail rerun](JOURNAL.md#2026-12-22--retail-validation-rerun).

- **Hf1 x64 confirmed crash, 2026-12-22.** In profile 4 save 275
  (mise11-vila), a [scripted passenger exit](../knowledge/notes/game.md#hf1-villa-passenger-exit)
  leaves vehicle action 6 pending with no car. A standing jump can then
  crash at Game.exe+197e8f, even with FPS unlock and fast loading off.
  Clearing the action by resetting controls was diagnostic only.

- **Hf1 x64 measured differences, 2026-12-22.** At 16 vs 0.5 ms on
  engine `1e36c18c8520`, stairs showed transient peaks of 48 mm for
  the actor and 91 mm for the camera relative to the actor. On-foot
  aiming peaked at 18.82 mm for the actor and 0.053 mrad for aim.
  Follow camera mode 7 peaked at 2.68 mm relative to its target.
  On `42e6e93dd720`, six vehicle stops spanned 60.9 mm. The peak
  path difference over the first 3.08 s was 8.73 mm comparing 16 ms
  with hitch phase 4. Repeat on the same scenes and separate transient
  differences from lasting changes in gameplay.

- **Hf1 x64 FPS coverage still open, 2026-12-22.** These cases need
  evidence before claiming parity. Compare the 16 ms reference with
  144, 240, 500, 1000 and 2000 simulated updates per second, variable
  intervals and stalls. A 500 us test step measures simulation behavior.
  Actual display throughput needs a separate measurement.
  - Check short projectile segments, range, simultaneous shots, shotguns,
    moving targets, cover, glass penetration, grenades and explosions.
    Check contacts and actor state directly while `BULLET_HIT` is unavailable.
  - Compare collisions, damage, sub-millisecond impact effects, jumps,
    rollovers, wheel loss and automatic reversing across cars and surfaces.
    Include repeated contacts and bouncing props.
  - Exercise camera modes 10 and 11 in missions, AI decisions and random
    draws, pursuit, traffic, combat, race logic, timed scripts, cutscenes,
    time scaling, pause, transitions, HUD, sound, weather and long-run drift.
    The 103-save loading checks cover entry into play only.
    See [frame pacing](FRAME_PACING.md) for the existing tests.

- **Hf1 lamp with dog data, 2026-12-22.** The [tunelx7 record](../knowledge/notes/hf1_scene_findings.md#the-lamp-with-a-dog-actor)
  in mise09-mesto uses C_dog on a model lacking joint f. Its explosion
  handling can read through a null joint at Game.exe+3e213. Confirm
  the live binding in slot 190 or 205 without an explosion first.
  The failure path was identified by inspection, with no observed crash.

- **Offline test copies, 2026-12-25.** Sidecar startup now reclaims
  recognized abandoned copies. The multiple-instance and Unicode fixtures
  can still copy runtime files before startup. Exclude live directories
  from future fixture staging while retaining the sidecar source payload.
  The old 10.1 GiB accumulation was measured on 2026-12-21.

- **Daylight sky before DLSS (2026-12-17).** Renegade's returned trace
  shows white sky at the prepared input and zero NR delta on masked sky.
  The local player copy without volumetric_fog retained blue sky with
  and without MML, including separate checks of 5 km draw distance,
  batching and SR Balanced. The December 17 Sky Diagnostic identified
  deliberate FP16 atmosphere clipping in both labs and the player copy.
  Returned 17:45 audit finds the white area at world, zero new whites
  from the atmosphere across 41 captures and no masked NR change. His
  returned scene (7bf7d923) adds ambient light25 to the same Backdrop
  sector as backdrop. Zeroing light25 alone restored the sky. Verified
  both directions in the player copy with stock mission companions, the
  returned flares and SR Balanced, plus both labs. Pending player check
  with his own companion files and NR. Keep this data fix scoped to his
  exact scene. Do not mix it with the older copy's loose rmorf.bin.

- **Ragdoll test coverage (2026-12-15).** The native drop test now waits for
  the target to settle and requires a new contact after release. For a moving
  target, record the trajectories of both shapes and check whether they
  intersect before treating a missed drop as lost collision. Keep the existing
  moving car and hidden truck tests independent.

- **Physical steering wheel (2026-12-15).** The labs had no attached DirectInput
  controllers. On a PXN V10 Pro record capabilities, steering bindings, active
  effects and blocked starts during mute and release. Verify actual torque,
  device reconnection and switching cars with the client and host on one clock.

- **Active screenshot stream on shutdown (2026-12-11).** A 1.2 diagnostic run
  exited with a stream still active. The stream slot's COM release reached the vertex
  buffer rename hook during CRT destruction after its map state was destroyed.
  The test runner drains streams before closing the game. The loader still needs an
  explicit graphics teardown sequence for active streams.
  [Camera motion audit](JOURNAL.md#2026-12-11--texture-retirement-across-camera-turns-and-continuous-movement).

- **FSR 4 Radeon validation (2026-12-10).** The temporal FSR example
  passed both retail games on the RTX 3070 with AMD's FSR 3.1.6 provider.
  Run the same preset, resize and restart checks on a supported Radeon
  to qualify the FSR 4.1.2 provider on hardware.
  [FSR implementation and validation](JOURNAL.md#2026-12-10--temporal-fsr).

- **Non-finite loose bodies in mise11-mesto (2026-12-07).** The shared
  swept-vehicle contact path now preserves manifolds of up to four points
  and runs Jolt's reducer on larger inputs. The retail replay exercised
  single-point sweeps with finite results on 1.0 and 1.2. Keep the optional
  first-failure trace available for any recurrence in the owner's session.
  [Reproduction and fix](JOURNAL.md#2026-12-07--non-finite-rigid-bodies-during-vehicle-contact).

- **Thompson contact at a ragdoll's left thigh (2026-12-07).** The live snapshot shows a
  dropped Thompson above the road, a deep external collider overlap on the left thigh
  and repeated contacts with a ragdoll. The native events preserve the original drop and
  subsequent hits. The contact recorder now identifies the first and deepest manifold
  for a dropped weapon, by participant, subshape and solver step. The original street
  incident still needs that trace.
  [Incident receipt](JOURNAL.md#2026-12-07--parallel-jolt-and-the-thompson-contact).

- **Casings cross the road under a wheel (2026-12-07).** Both retail builds reproduced
  the crossing. An instrumented replay recorded a wheel contact, loss of upward support
  and matching native and Jolt floor elevations. Preserve the active contacts when a
  wheel drives a millimetre-scale body over a one-sided road surface.
  [Road replay](JOURNAL.md#2026-12-07--weapon-contacts-wheel-crossings-and-5000-casings).

- **Dense casing performance (2026-12-07).** The expanded Jolt buffers preserve
  contacts in the fixed 5,000-body load. The isolated Rust dynamic contact velocity
  step matches the reference's velocity and impulse output. The benchmark has no
  verified speed advantage. Measure the live cache and independent constraint batches
  before replacing the native solver path.
  [Capacity and Rust measurements](JOURNAL.md#2026-12-07--weapon-contacts-wheel-crossings-and-5000-casings).

- **Ground penetration (2026-12-07).** The reported ground contact failure still needs an incident
  trace. Mafia10Fixes records the solver history, actual contacts, static surface queries and model joint
  around a detected core segment crossing. Use the first divergent step to distinguish scene coverage,
  initial pose, solver contact and the model handoff.
  [Recorder and validation](JOURNAL.md#2026-12-07--ragdoll-ground-contact-recording).

- **Frame spikes during grouped vehicle impacts (2026-12-06).** The matched Phantom
  replay still produces long frames in both the current and pre-update ragdoll DLLs.
  The latest build peaked at 28.1–31.4 ms over three repeats on system Direct3D 8.
  Automatic DirectInput enumeration now runs off the game thread. The 1.0
  stock clear-road control also reproduced intermittent 53.8–57.7 ms frames,
  mostly during scene rendering. A later 72.5 ms frame attributed 32.6 ms
  to native allocation unlocks and 9.0 ms to a vertex-buffer lock. The
  installed D3d8to9 path uses the loader's existing buffer renaming and
  excludes DDrawCompat's global busy-wait hooks. The remaining frame-pacing
  spikes include a 77.6 ms frame with 6.0 ms of rendering. Trace those
  separately and qualify any future system Direct3D 8 buffer-lifetime
  change against the matching frame-clock traces.
  [Direct3D wait attribution](JOURNAL.md#2026-12-06--long-frames-attributed-to-direct3d-buffer-waits).

- **Model contact coverage (2026-12-06).** The rigid path now includes native mission props and
  road and rail vehicle proxies. The skeletal path also supplies canine model surfaces. A skeletal
  face spanning multiple parts currently follows one segment. More detailed deformation needs a
  shared representation across the joints. The native solver still owns vehicle motion and wheel
  forces. Models outside the active scene or with unreadable geometry retain the native backend.
  [Model physics contract](RAGDOLL_INTEROP.md#physical-model-paths).

- **Breakable scenery fragments (2026-12-07).** The native `C_crash_obj` path now offers
  detached geometry to the rigid provider. The Little Italy booth exercised five original
  fragments, their contacts with one another and Tommy's ragdoll, and their restoration to
  the native grid on provider withdrawal on both retail builds.
  [Phone booth validation](JOURNAL.md#2026-12-07--phone-booth-fragment-physics).

- **Loose rigid models (2026-12-07).** Newly admitted loose classes inherit the
  common geometry, projectile and shadow receiver policies. The live acceptance
  case checks an open model, the native shot response, contact with the street,
  and restoration of native colliders and shadow modes on provider withdrawal.
  The current Little Italy trace captures an intermittent ground crossing of
  the base after the fixed booth collider has left the solver. Keep this
  regression open until solver evidence identifies the later crossing.
  [Shared contract](RAGDOLL_INTEROP.md#physical-model-paths).

- **Moving vehicle contacts with loose bodies (2026-12-07).** The loose-item
  layer uses swept relative contacts on the same collision geometry. Jolt
  receives the missing constraints for individual pairs, with casts for angular
  motion. The existing wheel-to-road casing penetration remains open.
  [Fixture and timing](JOURNAL.md#2026-12-07--loose-rigid-contacts-with-moving-vehicles).

- **Ragdoll comparison with December 5 (2026-12-06).** Both retail builds verified the
  taken projectile event, police forearm contacts, Phantom hood, driver extraction and
  the Clark's Motel dog. The truck fixture finishes the native seat transition before
  measuring contact. The lying-spine fixture checks the constraint after the solver
  reports sleep. The random shotgun spread and traffic population still vary between
  launches. [Exact-build comparison](JOURNAL.md#2026-12-06--ragdoll-release-comparison-in-the-retail-labs).
  The owner observed changed pedestrian falls during ordinary Free Ride impacts.
  A matched gameplay comparison is pending. The published December 6 pair is
  available in the 1.0 lab for comparison.

- **Device clients for the SDK (2026-12-06).** The isolated SDK build passed 17 live checks on
  each retail build with the test client. It exercised stereo texture handoff, scoped analog input,
  native wheel contacts and slip, and Jolt grips with release on reload, tracking loss and fault.
  Test OpenXR swapchain submission, physical controller tracking and headset audio with an actual
  headset client. Test the mapping from native wheel telemetry to wheel motor output with a
  force-feedback device. PR 3 also asks for category-filtered logging and reproducible binaries.
  Validate those separately with a disabled-category benchmark and hashes from two independent
  builds. [Existing VR and ragdoll contracts](RAGDOLL_INTEROP.md).

- **VR SDK input arbitration rerun (2026-12-13).** The installed retail
  lab pair passed the stereo, wheel telemetry and grip checks. A 1.2
  capture case still observes actor heading movement after general
  capture rejects all 12 camera samples. Isolate the source of the
  movement with a stationary control and a completed active input
  burst before changing engine input handling.
  [PR review and receipts](JOURNAL.md#2026-12-13--external-prs-and-vr-sdk-review).

- **External VR hook order (2026-12-06).** MafiaModLoader and the VR mod's optional
  render hook share the same 1.0 LS3DF render entry. The joint VR runtime and order
  remain unverified. The separate Developer Tools ASI passed Freeride and world-stage
  rendering in both load orders on the 1.2 dxwrapper lab. [Review receipt](JOURNAL.md).

- **Racing line oscillation (2026-11-30).** Native Fair Play telemetry
  shows oscillations in the saved path on the climb and finish straight,
  plus steering reversals while tracking a smooth planned arc elsewhere.
  The brake replanner now generates its line from the corridor and
  regenerates control options over the entire changed span. Its first
  five-minute native check had essentially the same lap time and needed
  a release alternative. The path-relative preview removed the
  reversal on the 19 s arc in a fresh native drive. A fresh
  Countryside Bolt-Thrower plan finished all 46 gates in 86.814 s
  with preview tracking. It missed the historical 32 s gate 15
  limit by 1.647 s. The approach and Falconer transfer remain open.
  Isolate the remaining sources of planned oscillation. See
  [the steering audit](RACE_STEERING.md#path-relative-steering-preview).
  The [85.094 s Fair Play audit](JOURNAL.md#2026-12-02--fair-play-reference-geometry-and-trajectory-qualification)
  found the weave in the cold seed's inherited guide. The preparation
  moved the reference with station-wise pavement midpoints. Keep the
  pavement envelope, the guide and gate-to-station mapping independent.
  The [experimental joint planner](JOURNAL.md#2026-12-02--shared-joint-search-reference-and-cross-route-rule)
  separates those inputs and interpolates its guide offsets in metres.
  Its native Fair Play witness stopped after 25 of 52 gates. Forest
  added heading variation to the realized path. Keep it opt-in while
  working on independent-release tracking and contact validation.
  The [tracking-informed seed trial](JOURNAL.md#2026-12-02--tracking-informed-whole-route-seed-profiles)
  supplies a clean independent-release Fair Play witness for the next
  planned-line review. Keep the existing geometry and contact audits
  active during repeatability checks on all three fixtures.
  The [corridor-chord trial](JOURNAL.md#2026-12-02--geometry-only-review-of-chords-through-linked-bends)
  improves the Fair Play forecast through the linked kerb section.
  Its exported standing forecasts add counterturn. Keep the
  proposal family opt-in and measure early lateral preparation and
  exact swept wall clearance.
  The [continuous fit with endpoint coverage](JOURNAL.md#2026-12-02--continuous-fit-with-endpoint-coverage)
  has a clean native Fair Play witness with less counterturn in the
  three forecast windows. Countryside still loses wheel surface
  support after gate 7 on the nominal model release. The two Forest
  seeds that finish the model exceed the registered native window.
  Apply the [cross-route rule](../AGENTS.md)
  to every production fix. Local reproductions diagnose shared
  behavior. Use fixed route and acceptance data to compare full drives
  on all three fixtures and more than one car.
  The optional rolling-sector handoff compares time and crossing speed
  in the same model trace and scores a legal continuation to the common
  guard. Qualify it against the fixed work and native release checks
  in the [development plan](AUTOPILOT_DEVELOPMENT_PLAN.md#0-freeze-the-evidence-and-acceptance-protocol).
  Qualify the reproduced curve and the archived tracking regression
  before using whole-route lap deltas for promotion.
  The [linked full-throttle coverage trial](JOURNAL.md#2026-12-02--linked-full-throttle-proposal-coverage)
  exercises the linked continuation on all three fixtures. Keep the
  trial opt-in. The [autonomous throttle discovery](JOURNAL.md#2026-12-03--autonomous-throttle-discovery)
  uses the autopilot's measured pedal interruptions across the full lap.
  The experimental search tries full throttle and retains the reference
  if it finds no confirmed gain. Keep nominal speed as a proposal
  input and test that changes to it preserve the selected pedal commands.
  New independent joint searches use [physical pedal feedback](JOURNAL.md#2026-12-03--physical-pedal-feedback-on-fresh-joint-plans).
  The [line-agreement run](JOURNAL.md#2026-12-03--guide-forecast-and-native-path-agreement)
  finished all three native routes on permitted surfaces after removing
  the legacy steering cap. The three native finishes used a single
  release per fixture.
  Fair Play still departs from the cyan line by up to 2.541 m and the
  optimizer can prefer a faster model rollout that departs from its guide.
  The [tracking selection trial](JOURNAL.md#2026-12-03--tracking-error-in-the-joint-search)
  retains trade-offs across matched model releases measured by peak,
  weighted RMS and time. Native blue-line error improved on Fair Play
  and Countryside. Forest's balanced plan and pace challenger both
  regressed against the native tracking reference. Keep native tracking
  qualification open. Feed the registered native horizon into
  future comparison requests and preserve the native witnesses before promotion.
  Measure changing wheel loads, slip, bank and grade.
  Use the [line agreement contract](JOINT_RACE_ARCHITECTURE.md#optimize-controls-and-physical-states-together)
  to measure signed tracking errors on the full routes. Use the same
  active guide for steering and braking and preserve the road guard through
  planned pedal edits. Keep native line agreement open until the repeating
  divergence is resolved on the registered fixtures.
  The [five-minute Fair Play audit](JOURNAL.md#2026-12-03--fair-play-pedal-switching-and-forecast-weaving)
  also found weaving in the displayed forecast while the native car
  followed it closely. Include adjacent-tick pedal reversals and linked
  exit pace in qualification and require a body-contact result in
  addition to wheel legality before certifying a near-wall pass.
  The current sector pass begins with a 300 s standing-approach search
  whose finish and only scored metric are the native timing plane and
  crossing speed. Compare with the held-out manual 198.181 km/h entry
  before working through the corners in driving order.
  The [run-up timing audit](JOURNAL.md#2026-12-03--faster-search-for-the-fair-play-run-up)
  packed CUDA launches and reused exact duplicates. The
  [parallel run-up replay](JOURNAL.md#2026-12-03--parallel-rust-validation-of-the-standing-run-up)
  reached the same 203.078 km/h candidate in 146 s, down from 184 s.
  The [release-built solver](JOURNAL.md#2026-12-03--release-build-and-five-minute-fair-play-run-up)
  reached the previous best candidate in 90 s and found 203.895 km/h
  within the five-minute search. The
  [exact screen cache](JOURNAL.md#2026-12-03--exact-screening-work-in-the-fair-play-run-up)
  reached the same 203.895 km/h candidate in 264 s, down from 287 s,
  and reduced individual CUDA rollouts by 24 percent in a five-minute
  search. The [1,500 m trial](JOURNAL.md#2026-12-03--fair-play-1500-m-standing-approach)
  reached 205.858 km/h on its slowest release at the same timing
  plane. The [ten-minute search](JOURNAL.md#2026-12-03--ten-minute-fair-play-run-up)
  reached 206.084 km/h from the same three standing releases. It
  added line proposals for losses likely to affect speed at the
  timing line and kept distinct candidates in confirmation slots.
  Use the [archived 78.865 s lap](JOURNAL.md#2026-12-03--trackmafia-archive-and-local-fair-play-witness)
  as a measured trace from Mafia 1.0. The [rolling kilometre trial](JOURNAL.md#2026-12-03--fair-play-rolling-kilometre)
  starts at the native 190 km/h crossing and scores the continuation
  across the timing plane. Require a verified native handoff, line
  agreement and clean contacts before presenting the sector as passed.
  The [rolling speed-loss audit](JOURNAL.md#2026-12-03--fair-play-rolling-speed-loss)
  traced the first brake command to new guide curvature and the next
  pace loss to fixed spatial commands and a primary brake ramp in the
  secondary-pedal preview. Validate the preview against the measured
  actuator mode through matched linked bends on the registered asphalt
  fixtures. Preserve fast and trackable candidates until that comparison.
  The [sector exit audit](JOURNAL.md#fair-play-sector-exit-speed-audit)
  measured repeated gear requests through clutch recovery, unnecessary
  service brake at the hairpin exit, and a late road-guard intervention.
  Validate gear selection using the executed pedals and measured clutch
  recovery, together with a regenerated linked exit and full-route pace.
  The [powered exit proposals](JOURNAL.md#fair-play-powered-exit-proposals)
  found an earlier throttle onset through the linked hairpin and gained
  0.428 s natively over the same sector. Compare gear recovery and the
  backend command divergence with matched observations before promotion.
  The [braking and gear reversal audit](JOURNAL.md#fair-play-braking-and-gear-reversals)
  reproduced adjacent-tick pedal reversals with the gear held and the
  road guard inactive. The
  [continuous longitudinal preview](JOURNAL.md#fair-play-continuous-longitudinal-preview)
  calculates brake reach over the regenerated guide and eliminated the
  adjacent-tick reversals at the Fair Play failure interval in a clean
  native replay. Require repeatable pace, line agreement and clearance
  from matched releases over the full routes. Validate the preview
  distance and gear recovery on the other asphalt fixtures and more
  than one car before enabling this controller for shared driving.
  The [exit pace refinement](JOURNAL.md#fair-play-exit-pace-and-recorded-sector)
  replanned paired approach and exit geometry through observed
  braking and gear changes. It improved the Fair Play sector on
  three measured inputs and two native passes. The late exit and
  finish speed differences remain candidates for matched refinement.
  Follow the owner's [six-item rolling-sector review](AUTOPILOT_DEVELOPMENT_PLAN.md#fair-play-rolling-sector-review)
  in order. The [rolling wheel forecast and control review](JOURNAL.md#fair-play-rolling-wheel-forecast-and-sector-controls)
  confirms the overlay correction and a direct downshift on Fair Play.
  The combined 19.560 s policy travels farther inside at the right-hand
  kerb, reduces the following counterturn and finishes at 137.94 km/h
  without late guard braking. Retain the 20.111 s film for reproduction
  and the three frozen moving entries for matched comparisons. Check
  the remaining course changes and the later gear reversal. The cold
  five-minute search reached 19.724 s in the game and lost its matched
  time chiefly through the first linked exits. Keep the 1 km comparison
  for longer searches from the same measured entry. The 15-minute
  2 km search exposed a seam regression after the initial splice. Use
  the [overlapping sector checks](AUTOPILOT_DEVELOPMENT_PLAN.md#overlapping-moving-sectors)
  before unattended sequential optimization. The full Fair Play survey
  now has a six-window layout from the rolling entry to the finish.
  The [sector pilot](JOURNAL.md#2026-12-04--fair-play-sector-pilot-and-checkpoint-cursor)
  caught and fixed a stale run-up action cursor in the CPU checkpoint
  collector and a brake-preview dependency beyond the protected
  steering guide. The full pilot also exposed release sensitivity and
  a body impact with legal wheel materials. The corrected 86.471252 s
  native Fair Play baseline passed all joins and body checks. The six
  one-hour refinements produced a clean 86.345023 s native lap.
  The [repeat preflight](JOURNAL.md#december-6-repeat-preflight)
  verified the five qualified entries, the first resumed checkpoint and
  a short CUDA search for another six one-hour windows.
  The [overnight result](JOURNAL.md#overnight-fair-play-result) measured
  a 0.054 s gain from the same captured release. Continue with the
  [owner-led review](AUTOPILOT_DEVELOPMENT_PLAN.md#owner-led-sector-review)
  from lap start to finish. Spend five minutes searching the active
  sector and use its overlap to verify the exit. Apply shared fixes
  and replay the assembled lap to check for regressions.
  The [first-sector review](JOURNAL.md#fair-play-first-sector-entry-shifts-and-linked-exit)
  verified the temporary upshift loss and a faster gear hold through
  the linked exit. The start weave and positioning for the following
  link remain open. The previous clean full native lap remains the
  baseline while the new policy awaits native finish qualification.
  The [matched start test](JOURNAL.md#matched-fair-play-start-weave-test)
  ruled out a meaningful time difference on the filmed input through
  the clean first-corner exit. The other releases exposed unstable
  gear selection and pace loss with candidates that passed the gates.
  The [hairpin review](JOURNAL.md#fair-play-hairpin-exit-through-the-following-acceleration)
  scores to the end of the following powered run. Re-evaluating the
  exit gears after a faster hairpin made the gain consistent on seven
  measured states. Matched pace screening is available to the moving
  search, with Rust confirmation of the CUDA order.
  The [rotation review](JOURNAL.md#fair-play-hairpin-line-braking-and-rotation-review)
  gained exit speed on eight states by refitting the line around an
  earlier downshift. The tested late-apex and parking-brake policies
  lost pace through acceleration. The larger rotation under power
  seen in the manual trace and the next-link live pace remain open.
  The [braking and link review](JOURNAL.md#fair-play-braking-rotation-and-following-link-pace)
  tested 1,512 coupled steering and brake proposals. The clean finalists
  lost pace. The manual trace instead gained most of its time in the
  following link. Refitting that link recovered pace on all eight
  model inputs with the approaching hairpin preserved. The native
  section held full power through the link and gained 0.435 s. The
  remaining gap at the hairpin exit and the pace beyond the guard
  remain open.
  The [cold fixed-work comparison](JOURNAL.md#fair-play-cold-fixed-work-comparison)
  independently found full power through the link on eight entries.
  Its first-gear engagement, return to power and exit speed through
  the preceding hairpin still limited its pace at the guard.
  The [15,000-trial review](JOURNAL.md#fair-play-15000-trial-branch-review)
  captures intermediate times in the resident CUDA rollout and pairs
  related guide and gear edits. Allocate further work according to
  each branch's measured contribution to the first-sector objective.
  The current [first-sector target](JOURNAL.md#fair-play-first-sector-target-at-15000-evaluations)
  is 19.223372 s at 752.452 m from the timing line. The archived path
  crosses unpaved ground in the current lab survey at 625 to 662 m.
  Keep the asphalt-and-kerb rules while improving the approach,
  exit speed and continuation within the 15,000-evaluation allowance.
  The repeated native cold control took 19.698 s, with allowed materials
  and no impacts through the guard. The [telemetry audit](JOURNAL.md#fair-play-first-sector-telemetry-attribution)
  isolates excessive guide-based lateral demand on one hairpin release
  and separates the second link's path-length loss from its pace loss.
  The [five-minute direct-brake search](JOURNAL.md#fair-play-five-minute-cold-search-with-direct-braking)
  completed the same guard in the 1.2 lab. Its fastest native sector
  was 20.236 s at 132.74 km/h. The cold search still leaves pace in
  the 150–100 km/h part of the braking zone and in the acceleration
  after the hairpin. Replan the pressure release, turn-in and exit
  together and keep both measured ghost references.
  The [seed and pedal composition fixes](JOURNAL.md#fair-play-retained-search-seeds-and-coupled-brake-proposals)
  keep the joined policy available against its refit and prevent stale
  brake feedback inside an explicit pedal replacement. A clean native
  cold result reaches the sector plane in 20.080 s at 135.64 km/h.
  Stronger braking is available in a coupled diagnostic. Carry it
  into a later, faster exit before promoting a new sector policy.
  The [gear-hunting audit](JOURNAL.md#fair-play-gear-hunting-under-partial-throttle)
  makes automatic shifts depend on the applied pedal pair, recovered
  clutch coupling and progress when full throttle returns. A fresh
  standing search and native Fair Play run confirmed clean passage
  through the first guard and the 3→2→1→2 sequence. The sector still
  trails both ghosts. Archived full-route Forest and Fair Play policies
  need replanning under the new controller before live qualification.
  The [first-sector replan on the fresh approach](JOURNAL.md#fair-play-first-sector-replan-from-the-new-standing-approach)
  reached the guard in 20.270 s at 149.13 km/h. Its time beats the
  manual ghost by 0.058 s, with 0.64 km/h less exit speed. The archive
  leads by 0.433 s. Keep the two verified parents and all seven recorded
  entries when refining the following acceleration and linked bends.
  The [fresh direct-shift review](JOURNAL.md#fair-play-fresh-line-and-countersteering-after-a-direct-downshift)
  verifies the simultaneous brake and clutch and the direct selection of
  first gear in the game. The legal candidate still loses speed on full
  throttle and diverges from its guide. Include the return from sideslip
  in the line and control search and check the measured exit and guard.
  The [contact-limited braking review](JOURNAL.md#fair-play-contact-limited-braking-and-matched-release-screening)
  obtained a clean native direct downshift without wheel lock. The new
  policy still lost pace and diverged from the guide. Keep the existing
  pace reference and use the measured exit to constrain subsequent
  searches for guide fidelity and retained speed through the guard.
  The [controlled-drift review](JOURNAL.md#fair-play-signed-drift-target-and-yaw-aware-recovery)
  adds a signed slip target and curvature-based yaw correction to the
  moving search. The native finalist recovered from the drift on
  allowed surfaces. Keep elapsed time, exit speed and guide error
  in the criteria for selecting a drift policy over the pace control.
  The [grip search](JOURNAL.md#fair-play-grip-continuation-from-the-measured-hairpin-exit)
  refitted the acceleration from protected hairpin exits and reopened
  braking and the apex. Next evolve distinct exit positions, courses
  and powertrain states together with their lines and controls. Compare
  time and speed through the common guard on matched 190 km/h releases.
  The [grip exit review](JOURNAL.md#fair-play-grip-exits-and-continuous-power-through-the-guard)
  keeps continuous power and shorter control intervals in the search.
  The [powered-link review](JOURNAL.md#fair-play-powered-link-after-the-hairpin)
  screens the first acceleration split and the guard together. Use
  matched wheel and pedal traces to recover time on the legal link
  from the hairpin to 500 m while preserving exit speed.
  The [wheel forecast review](JOURNAL.md#fair-play-wheel-forecast-and-powered-exit-course)
  traces the correction to the limiting wheel, refits the preceding
  course and checks the initial survivors against all recorded inputs.
  The [overlapping bend review](JOURNAL.md#fair-play-overlapping-bend-search-with-matched-crossing-speed)
  screens linked shapes using interpolated guard speed and time on CUDA.
  Preserve the measured gear schedule as an alternative during refits.
  Carry the two native-clean policies into the next overlap. Reuse the
  live contact survey for matched forecasts and keep the extra rejected
  entry in the Rust and CUDA edge parity review.
  The [second-sector transition](JOURNAL.md#fair-play-transition-into-the-second-sector)
  exposed a sharp guide kink downstream of the previous scored horizon.
  The moving join can now preserve the incoming guide and controls while
  screening a smooth blend to the next guide beyond the committed previews.
  The finalist kept the ten matched first-sector prefixes and ran to the
  next window finish in 32.205 s without native body or material rejection.
  The [first-sector pace comparison](JOURNAL.md#fair-play-first-sector-pace-before-advancing)
  takes priority. Rebuild the historical quick hairpin approach using
  the current brake actuator and measure the following legal acceleration
  before resuming second-sector optimization.
  The [coupled brake and exit review](JOURNAL.md#fair-play-coupled-brake-and-powered-exit-review)
  passed eleven measured entrances in Rust and CUDA and drove a clean
  19.428 s sector. Carry the standing approach state into the sector
  comparisons and keep the first-sector target at 19.223 s.
  The [standing acceleration review](JOURNAL.md#fair-play-standing-acceleration-review)
  found the existing 1,502.9 m search ahead in a matched five-minute
  comparison. Replan the 190 km/h handoff through the timing plane
  and first-sector guard on measured entrances. The later join passed
  all eleven matched entrances and crossed at 206.069 km/h in the lab.
  The [powered continuation](JOURNAL.md#fair-play-powered-continuation-after-the-faster-handoff)
  passed twelve entrances and gained 0.233 km/h at the guard on the
  matched native entrance. The [energy-guided line](JOURNAL.md#fair-play-line-fits-guided-by-powered-corner-losses)
  passed thirteen entrances and drove a clean 19.376 s sector. It
  carried the gain through the following window on all thirteen
  replays. The [hairpin split audit](JOURNAL.md#hairpin-speed-against-the-archived-78865-s-lap)
  found a 6.50 km/h deficit at minimum speed and a 2.35 km/h deficit
  at 500 m. Reopen the linked brake, apex and acceleration solve from
  measured approaches and compare through the first-sector guard. The
  brake policy finishes releasing before the spatial throttle command.
  A feasible earlier return requires joint line and continuous pedal
  refinement from measured approaches. The [motion-seeded review](JOURNAL.md#hairpin-fits-seeded-from-simulated-motion)
  gained time through the post-hairpin acceleration plane on fourteen
  matched releases. Four of those gave back the gain by the guard.
  A fresh native release rejected the candidate in the following bend.
  The expanded screen includes that state and retains the 19.376 s
  sector as the pace control. The [velocity-aware review](JOURNAL.md#velocity-at-the-shared-guide)
  produced a clean 19.352 s diagnostic. Both paired native releases
  carried the gain through the acceleration plane. The result at the
  end of the extended window depended on the release.
  The [continuation review](JOURNAL.md#continuation-bottlenecks-after-the-rejoin)
  uses the first wheel forecast at the onset of an edge intervention
  and excess nominal service brake on matched clean replays to refit
  the later course and controls. The Fair Play screen recovered both
  rejected releases and passed all seventeen measured states. A fresh
  Fair Play game run stayed clean and exposed another late-brake
  episode. Adding that release to the screen kept eighteen of eighteen
  legal and removed the repeated impulse in the matched replay.
  Another clean game run reproduced the change and gained time and
  speed through the following bend in the matched replay. The steering
  guide still diverged from the accurately replayed motion in that bend.
  Keep the full following window in pace and exit-speed qualification.
  The [pace loss audit](JOURNAL.md#pace-loss-against-the-archive-on-common-survey-planes)
  measured the archive's unpaved shortcut separately from the clean
  acceleration and linked bends. Long coasting at zero nominal lateral
  reserve escaped brake-only repair. A refit drove through the later
  bend under full power in the 1.2 lab and gained 0.140 s and 14.40 km/h
  on the matched fresh entry. Refit legal lines with a powered
  exit through matched windows and score gear choices over the linked
  sector and continuation. The [first-sector approach review](JOURNAL.md#alternative-braking-approaches-to-the-first-timed-sector)
  combines guide, brake release and power return. Its fastest primary
  trace stayed 0.038 s outside record pace and passed eleven of twenty
  entrances. A fresh game pass was legal at 19.382 s and gained 0.050 s
  in the exact matched comparison. The [observed continuation review](JOURNAL.md#continuation-selection-from-the-measured-hairpin-state)
  chooses a prepared legal exit from the measured driver and vehicle
  state. A qualified base with prepared fallbacks covered all 20 model
  entrances. Two fresh native states selected different continuations.
  The refined pass gave a clean 19.325 s at 144.49 km/h. The first sector
  is still 0.102 s and 2.02 km/h behind the archive. Keep screening speed
  and time through the later gate when improving the hairpin approach
  and exit. The measured decisions took 1.825–1.994 s with the clock
  paused. The selector needs a
  bounded execution path before real-time qualification.
  The [powered bend review](JOURNAL.md#powered-bend-after-the-first-acceleration)
  refits the line and steering through a full-throttle bend from the
  next observed acceleration state. Retain the protected approach and
  compare entry, apex, sector exit speed and the later guard together.
  The [residual proposal experiment](JOURNAL.md#december-6-residual-proposal-experiment)
  is opt-in. The equal-budget test gained only 0.00142 s on average
  at the sector and did not improve wall time.
  Require full-route results on all three
  asphalt fixtures and more than one
  car for shared qualification.
  Measure the effect
  of long-running cases across complete proposal waves before
  changing matched screening.
  The [Fair Play tick audit](JOURNAL.md#2026-12-02--matched-fair-play-rollout-divergence)
  traced the timing divergence to a spatial pedal interval near a
  stop and corrected roughness transport in the observed path. The
  [speed-based brake release trial](JOURNAL.md#2026-12-02--speed-based-brake-release-through-linked-bends)
  clears the near-stop case. Both native drivers applied the expected
  pressure on Fair Play and Countryside. Forest has one clean native
  finish with a state-dependent brake interval. Its repeatability and
  the shape of the faster Fair Play forecasts still block promotion.
  The [shape and pace comparison](JOURNAL.md#2026-12-02--measured-shape-and-pace-frontier)
  retains verified shape alternatives and uses them in refinement.
  The [independent release audit](JOURNAL.md#2026-12-02--independent-releases-and-local-trajectory-measurements)
  confirms the Countryside improvement on nine measured starts.
  Forest has multiple legal finishes inside its native replay horizon.
  The faster Fair Play policies that finished every release still
  widen the kerb passage. Use linked-window measurements in selection
  and repeat qualification on new measured releases.
  The experimental [protected refinement parent](JOURNAL.md#2026-12-02--protecting-the-refinement-parent-from-local-regressions)
  survives local regressions in faster exploratory branches.
  Qualification of a new reference remains a separate step.
  The [matched slot comparison](JOURNAL.md#2026-12-02--matched-cost-of-the-protected-refinement-slot)
  kept the same protected policies in both archives on all three
  fixtures. A fixed slot changes the pace and local shape trade-offs.
  The [selective slot trial](JOURNAL.md#2026-12-02--selective-use-of-the-protected-refinement-slot)
  covered all three fixtures at the same budgets. Its quickest
  Countryside and Forest candidates lost held-out finishes. The
  selector mostly used archived comparisons and still needs paired
  proposal evidence from a common approach.
  The [paired continuation trial](JOURNAL.md#2026-12-02--paired-continuations-from-a-shared-measured-entry)
  supplies that comparison on all three fixtures. The
  [six-window repetition](JOURNAL.md#2026-12-02--brake-interval-divergence-and-new-paired-entries)
  reproduced the large timing error on Fair Play and Forest.
  Spatial edits held the brake on near a standstill and amplified
  the CPU and GPU differences in time to release. Some Fair Play
  pairs improved local shape and pace and completed every parked
  release. Repeat with speed-dependent brake proposals and a
  regenerated linked approach and exit before changing slot allocation.
  The [standing feasibility correction](JOURNAL.md#2026-12-02--continuous-feasibility-targets-at-route-branches)
  removes the single-slice junction excursion without reducing
  the surveyed corridor. The refined Countryside plan passed the
  native route. Most of its guide remains inside the central half.
  Qualify wider linked entry and exit proposals and check the
  remaining heading changes in long curves.
  The [control potential audit](JOURNAL.md#2026-12-02--control-potential-before-shape-ranking)
  found that the wider Countryside finalists retained the
  72.2 km/h feasibility target on most of the survey. Compare
  each shape family's pace after matched coupled refinement.
  The [matched control stage](JOURNAL.md#2026-12-02--matched-control-search-for-distinct-guides)
  supplies equal control proposals to clean initial guide families.
  It revisits windows where the starting geometry differs and
  exports one resulting policy per family for independent checks.
  The fleet test compares the HUD target as an exact binary value.
  A one-ULP difference across the game bridge rejected a Forest
  receipt. The HUD displays the value to milliseconds.

- **Fair Play corner tracking (2026-11-30).** The
  calibrated Rust vehicle reproduces the Fair Play apex miss within
  about 0.15 m of the native position at the apex. The miss begins before any
  braking or steering clipping. The current search can accept a
  complete rollout while its steering guide and driven path differ
  by metres. Fair Play uses the restored geometric line-following
  controller with the braking and straight-line geometry improvements.
  Validate native wheel positions and exit speed through linked
  corners across cars and routes. See the turn-in causality
  entry in [the journal](JOURNAL.md#fair-play-turn-in-causality).

- **Racing physics across vehicles and surfaces (2026-11-28).** The
  1.2 racing exporter and Rust CPU/CUDA contact kernels now carry
  surveyed material through each wheel's tyre force and roughness.
  Broader validation is still needed for other vehicles, damaged
  tyres and nonplanar contacts. Mixed materials match the observed
  bridge response, but small earlier state discrepancies can still
  change the planned line later in a full-route rollout.
  The 30-car overnight field records separate native calibration,
  powered preflight, model search and clean full-route evidence for
  each vehicle. Review the skip reasons and native-model differences
  before treating the results as vehicle-transfer validation.
  All ten dry-asphalt calibration failures passed export and powered
  preflight after switching to the native material lookup. Full-route
  validation for those cars and contact masking for unlisted surfaces
  remain open.


- **Ragdoll test ordering after an in-place load (2026-11-25).** The teleport setup for
  `getup.same_mission_load_releases_ragdoll` passes on a fresh freeride. After a preceding case and the
  runner's in-place restore, the teleport reports the requested position while the puppet starts near
  the saved pose. This reproduced with the previous loader and with the camera SDK update.

- **Ragdoll at the sill and trailing limbs during extraction (2026-11-22):** port 0.1.58 extends
  the physical grip through the end of a blocked pull while the palms stay within reach. Both builds
  cleared the Wright Coupe Gangster's front passenger entrance with the body across the seats and
  either state of the opposite door. A separate passenger-only body was extracted before the
  original drive-from-passenger choice moved Tommy behind the wheel, also on both builds.
  The 0.1.57 owner report retained the completed entry and inspection after exit. Its Action-time
  state remains unknown. Body contact with a moving door remains open. See the loader journal and
  local `build/ragdoll-cross-seat-0158/` traces.
  Port 0.1.59 checks the resolved native vehicle before reservation and rechecks the path during
  the animation and at completion. In both labs a body entering after reservation triggered
  cancellation and extraction before Tommy completed entry. The paused Falconer incident and
  replay are recorded in the loader journal and `build/ragdoll-native-entry-0159/`.
  A 1.0 Wright passenger-to-driver run on 0.1.59 still left a lower leg and foot caught in the
  bodywork after the grip released. Tommy remained outside. The trace is in the same folder.

- The supplied Mafia 1.0 Community Modpack passed its carjack with all four original ASIs, MML and ragdoll. Investigate the separate external Fusion Fix startup exit on this build. Its ASI exited both with and without the old widescreen plugin, and its full upstream package also exited in a separate 1.0 lab without MML. The MML Fusion Fix port ran in the 1.0 lab.

- **Vehicle skid-model cleanup crash (2026-11-16):** owner PID22132 on validated host A795A2FA...
  faults at native1.0 Game+111AA4 while closing mise19-pauli. Wheel index1 retains a shlaif01.i3d
  model whose vtable is zero; its virtual Release reads address zero. Dump, log and matching binaries
  are preserved. A disposable-buffer experiment exactly matches the corrupted fields/header to native
  local-matrix calculation with a receiver 0x68 before the damaged model. UpdateWMatrixProc inlines
  that same writer. A stale HUD car was then observed after taxi-to-Pauli loading: world_near uses it
  after native deletion, and a disposable SDK-call fixture produces the exact damaged words. Both
  pre-fix labs fail the native deletion/mission-close lifetime tests. The host repair clears the borrowed
  reference and passes4 checks per build, full offline/MCP regression, and the owner's taxi-to-Pauli
  lifecycle check. Host BD3BD3C4... is installed in both labs and Mafia10Fixes; diagnostic removed.
  The original occurrence's writer stack remains absent.
  Normal replay success is not attribution evidence. See [evidence](../knowledge/notes/crash-20261116.md).

- **Live allocator/recovery hang (2026-11-15, captured):** owner PID32624 stopped after a guarded
  Jolt-step failure. Retained TLS fault stack shows constraint destruction/Clear faulting in the native
  heap SList helper; Faulted then blocks allocating JSON from the affected allocator. Three x86 snapshots,
  including full memory, confirm the unchanged wait. The first guarded exception and earlier heap writer
  remain unknown. Lab ASan caught a separate stale read in `Ragdoll::Apply`. A focused fixture verifies
  the pending destructor-notification fix on both builds. After repairing stale scene-frame reads and
  bounded name overreads, combined host/port-ASan completes100 car/body cycles with zero reports and
  zero guarded native errors. Focused native regression passes22 assertions per build. The validated
  host is now installed in the owner copy, with startup/lifetime checks and a verified backup. The first
  guarded exception and the relation of these defects to the owner incident remain open. See
  [incident evidence](../knowledge/notes/hang-20261115.md).

- **Pedestrian teleport at impact, 2026-11-14**: the second trace records a 2.4 m intermediate
  native model rewrite and at most 0.185 m between consecutive post-world pelvis samples.
  At capture time the visible displacement was unassigned. Subsequent draw observation isolated
  one pre-physics native dodge rewind (see the separate fixed mechanism below). This does not assign
  every earlier incident. See knowledge/notes/teleport-20261114-1637.md and STATUS.md.

- **Owner's intermittent pedestrian-to-car teleport** (2026-11-11): fixed two concrete port defects:
  the native sweep restored a position already committed by its hit handler, and a same-tick pose
  change was lost when ragdoll initialization selected the previous tick. A controlled 1.5 m pose
  change reproduced the latter; the corrected transition passes in both builds. The reported
  incident had no pre-hit pose sample, so its exact cause remains unproven. The owner then reported an
  unnatural fall and another teleport on the updated mod. Both had zero initial skeleton gap; first
  solver displacements were 0.0414 and 0.0017 m. These numbers do not explain the visible anomaly.
  The port now retains up to 128 samples per contact over 3.5 s, before/after tick and render-begin
  pose application. `ragdoll.handover` reads them even after recovery; default state stays compact.
  2026-11-12: the owner narrowed this to an apparent right-corner-to-left-corner transfer. Five initial
  contacts had zero initial pose gaps. An added post-world matrix observer retained six more contacts
  from the owner's confirmed recurrence, all with zero previous-world/pre-hit and initialization gaps.
  Their post-world pelvis matrices match physics; the last body begins accelerating about 48 ms after
  creation. This does not prove that the mesh pixels followed those matrices, or establish the cause.
  Bounded per-body car contact records now include normal, depth, car axes/origin and dropped counts;
  observer port 2F791D64... is installed in owner PID 21276 generation 3, pending another recurrence.
  Same-model native corner runs in the labs have not reproduced the exact reported transfer.
  Evidence: build/pedestrian-handover-20261111 and build/pedestrian-teleport-20261112.
  Do not call the intermittent report resolved.

- **Traffic pedestrian without ragdoll (2026-11-14)**: the `civil31.I3d!` model name was passed to
  the native-asset SDK without conversion, so calibration failed and the native death animation
  took over. SDK now resolves this alias to `civil31.4ds`. Skeleton equality and actual ragdoll
  creation on a test actor with the exact marked name pass in both labs. Fix installed in the
  owner's copy. Two incidents have matching pre/post hit positions and later displacements of
  6.19 m and 6.86 m. The exact movement interval remains unresolved. The installed ragdoll
  observer now records native and physical positions independently and persists large candidate
  changes. Both builds passed the observer fixture with a simulated pose change, with and without
  a physical body. Evidence: build/pedestrian-no-ragdoll-20261114 and build/pedestrian-trajectory-20261114.

- **Bumper-camera car collision (2026-11-14, fixed)**: ragdoll used the visible-mesh list, so a
  camera-hidden vehicle root could leave the physical world with no car shape and select OnHit's
  fallback impulse. SDK actor_meshes_ex(HIDDEN_ROOT) supplies native visual geometry independently
  of root visibility. Both labs verify preserved visibility behavior plus real truck/corpse contacts
  under the bumper camera. Owner PID 19940 has a registered 3000 kg TruckBx00 with its root hidden.
  Installed host 1BEB2DD9... / port 97B7E11E...; build/vehicle-hidden-root-20261114. Shapes use per-part
  convex hulls of the loaded native mesh, not a box proxy. A separate native-animation root rewrite
  was captured (5.202 m root movement versus 0.095 m physical movement). Its rendered effect remains open.
  Owner reported another immediate-at-impact teleport at 16:04 on 2026-11-14. Evidence retained;
  the current contact's tracked initial pose gap is zero and after-world pose error <=0.0158 m.
  This does not explain the visible report. knowledge/notes/teleport-20261114-1604.md.

- **Pedestrian dodge rewinds before car impact (2026-11-14, fixed in the ragdoll port):** matching
  draw and contact traces record a 2.388 m visible jump before the first physics step. An A/B test in
  both builds reproduces a roughly 2.4 m rewind from the native animation-start sweep. The port
  sweeps from the last accepted root, preserving collision with obstacles ahead and native pose
  handover. Earlier uncaptured or post-handover movements remain separate investigations.
  See knowledge/notes/pedestrian-dodge-20261114.md.
  On November 14, PID 27624 loaded port 87379006..., generation 2; sixteen live checks passed per build,
  including the corrected living-pedestrian get-up fixture. November 15's newer port is recorded in Done.
  Earlier unmatched/post-handover reports remain open; a short owner replay is not blanket acceptance.

- **Engine gain/timbre after pause** (2026-11-12): cause isolated in a standalone synthetic-tone
  reproduction: DSBCAPS_LOCDEFER Stop/Play restores old effective gain AND rate while getters report
  the newer values. The owner correctly rejected the earlier gain-only workaround; it is removed.
  Native Init now selects LS3D's existing software-buffer path when hardware 3D capacity is zero,
  preserving real hardware/EAX providers. Actual buffers retain spatial/frequency/volume controls.
  Standalone acoustic regression and five native-allocation assertions per build pass. FF4E79EC...
  installed in both labs and Mafia10Fixes PID 10752. The owner's long recording retains the 161 Hz
  line after pause; 80 Hz..20 kHz post-pause/post-throttle bands agree within 0.09 dB. Lowest-band
  variation and approximate layer-fit residuals are documented; no identical-waveform claim.
  Mission and exact sounds/music/cars/dialogue 1/0/1/0 restored, paused. Owner listening check of
  this replacement is pending. knowledge/notes/audio.md; tests/dsound; build/engine-pause-20261112.
  Separate stutter report below remains open.
    Owner-requested EAX launch on 2026-11-13: game-local DSOAL/OpenAL Soft installed in Mafia10Fixes;
    PID 24008 verifies native EAX3 flags 0x300002 and both live property interfaces. Native software-only
    setting disabled with backup and owner-authorized elevation. Acoustic EAX A/B and pause regression
    on this provider remain pending (build/eax-20261113); no host change or lab deployment in this step.

- **EAX environment fidelity** (2026-11-14): owner reports accumulating indoor rumble and similar
  outdoor echoes. Both native updaters select/blend sector sound blocks and submit a custom EAX3
  environment; the active provider is pinned DSOAL/OpenAL Soft, not a host reverb implementation.
  PID 19940's Primary sector readback has 1 s decay, 300 ms early-reflection delay, 100 ms additional
  late delay, diffusion 0.4 and explicit echo depth 0. Native sector delay values agree. This does
  not reproduce or explain the reported indoor event. Capture an affected sector/source/parameter
  sequence and its audio before assigning fault or tuning. No settings/binaries changed.
  knowledge/notes/eax-environments.md.

- **Sound-dependent gameplay / speedrun audit** (2026-11-13, original 1.0 logic): engine start
  has a real sound-position gate with a 300-ms margin; camera-distance sound disabling uses
  60/110 m thresholds. Matched background DSOAL EAX3 on/off tests give 3119/3120 ms medians,
  three trials each; no instant start or repeatable EAX3 gain established. Native channel eviction
  saving the incoming buffer's cursor for the victim reproduced silently in background; byte/ms
  queue mismatch verified in code. Naturally triggered strategies, resume consequences, other cars
  and mission/dialogue timing remain open. Do not fix these research targets without an owner request.
  Further research: background bridge only, no computer-use/window activation (owner clarification).
  knowledge/notes/audio-logic.md; build/eax-20261113. Temporary lab provider/config removed, labs closed.

- **Mission-transition hang** (2026-11-14, Mafia10Fixes 1.0): PID 21004 ended through Windows after
  a long nonresponsive load; AppHangB1/cross-thread, no fresh exception dump. Last scene mise18-mesto,
  no next open line. Historical cause remains unestablished. A separate, controlled scheduling test
  proved native Ogg Close can kill its reader while it owns rw_data's shared critical section,
  deadlocking ov_clear/dtaClose. Three induced-hang snapshots captured; exact test PID 9596 closed.
  Cooperative stop/join implemented with native refill/backend/EOF semantics retained. Controlled
  archive-lock regression, 32 immediate closes, and native buffer policy checks pass in BOTH labs
  (12 checks/build). Also 100 eight-stream cycles and six restore loads/build. Installed in owner
  EAX copy: controlled close passes, 12 alternating scene loads finish, flags 0x300002 retained;
  final host BB4B59FD..., owner PID 5332 paused at save 495, both labs closed. Do not require a rare-event
  route replay or equate this induced defect with the original event. knowledge/notes/hang-20261114.md;
  build/hang-20261114-113358; build/ogg-shutdown-fix-20261114.

- **sound.compat timeout metadata**: MCP call_value inserts timeout_ms into method params; the strict
  read-only sound.compat rejects any nonempty object, including this transport metadata. Ordinary {}
  diagnostic queries work. Observed in the Ogg regression; no tool behavior change in this fix.

- **Audio stutter during the owner's run** (2026-11-11): preserved profiler state, p95 35.287 ms and
  maximum frame 84.196 ms, with ragdoll callback cost about 0.361 ms/frame. No audio output/underrun
  timing was captured. Concurrent lab and offline GPU testing is a possible confounder, not an
  established cause. Both labs and the test stand-in were stopped; no audio fix is claimed.

- **Launch completion with core disabled** (2026-11-11): MCP game_launch waits for core's `player`
  command even after host start.state is done. A valid native run with only ragdoll loaded therefore
  times out. Host restore successfully restored the saved mission; its optional MCP player result is
  null. Add readiness independent of core before treating this timeout as a game/start failure.

- **Source of a stale 1.0 vehicle shadow receiver** (2026-11-09): the observed crash at
  `C_game::Done+0x669` is guarded in both builds. The original cause of the invalid ForAca vtable
  remains unknown. See the journal entry for PID 15344 and the two-blast lab replays.

- **1.2 lab forced ExitProcess** (2026-11-09): a direct call to the LS3DF ExitProcess import returned
  `0xc0000409` (WER parameter 7, MafiaModLoader.asi) with and without the ragdoll loaded. No new loader dump
  was written. This is a separate failure from the solved 1.0 Jolt destructor access violation. The normal
  game-menu exit has not been shown to reproduce this lab-only observation.

- **Intermittent get-up continuity sample** (2026-11-08, deprioritized 2026-11-22): one repeated 1.0 check recorded a 0.721 m
  horizontal step; the earlier and final runs passed. A timestamped follow-up trace had a largest step of
  0.063 m and a correctly fitted native trajectory. The failing run did not retain timestamps or state for that
  step. Its cause remains unknown. Evidence: build/ragdoll-joints-20261108.
- **Native D3D8 screenshot with RTSS** (2026-11-08): the owner's active Mafia10Fixes process continued ticking
  and answering memory queries while MCP screenshot timed out waiting for Present. Native D3D8 capture exists
  in host/screenshot.cpp; the overlay/hook interaction is unconfirmed. Use provided images and memory for the
  current ragdoll investigation. No computer use (owner instruction); capture-tool repair is separate work.
- **RTSS focus-return hook scan (fixed 2026-11-08):** both dumps at RTSSHooks+12AB prove the scanner adds
  thunk+6 to our x86 absolute FF 25 operand as if it were RIP-relative, exactly reproducing both invalid
  read addresses. Chain thunks now use equivalent FF 24 25 abs32 (no-base/no-index SIB), retaining atomic
  pointer relinking and all CPU state. Actual RTSS recognizer deterministically faults on the old encoding
  under SEH and returns normally on the new one 20 times. Stand-in chain/mid-hook regression: 23 checks;
  30 activation-message cycles pass in 1.0, 1.2 and native Mafia10Fixes. Owner reports manual focus return
  works but stresses the previous rarity; acceptance is based on exact reproduction, not a short idle run.
- **Same-mission restore and props** (2026-11-02): a native load into the same mission need not run
  PropsMissionClose; bridge-created props remain registered/alive. Restore does not currently rewind that
  separate host-owned prop registry. Native tests must explicitly remove their exact created props rather
  than assuming restore cleans them. Two leftover off-map fade fixtures per lab were identified/removed;
  the residency fixture now cleans its prop explicitly. Broader prop/save semantics are not changed here.

- **Window resize scope** (2026-10-31): ordinary windowed mode only. A border drag commits after release;
  continuous drawing inside Windows' native modal sizing loop is not implemented. Exclusive fullscreen and
  graphics-bridge borderless mode retain their existing presentation behavior.

- **Agent instruction size** (2026-10-30): AGENTS.md exceeds Codex's default 32 KiB instruction budget; read it
  fully from disk. The early warning and docs/AGENT_SETUP.md explain the larger budget setting. The native Mafia
  connection is now verified after restart (both labs launched, input and image blocks checked, both closed), so
  client activation is resolved. The terminal helper remains text-only; use native image results for visual QA.

- **The water: what is left** (2026-10-28; updated 2026-10-30, `mods/examples/river_water`). The game's old
  bridge-shade layer has been identified as the untextured watercity.stin frames and is already hidden by
  `shade: frame:water*.stin*` (knowledge/notes/water.md); the earlier instruction to find its texture was stale.
  The moving wall/water gap is fixed (2026-10-30): the pipelined DLSS picture was a frame older than the water
  pass's mask, depth and reflection. Negative-order graphics passes now run before the upscaler; water is -120,
  composited with the current world before DLSS. Upward free-camera motion checked at 10 FPS in both builds,
  DLAA in 1.2 and Quality in 1.0, pipeline on; the owner confirmed the fix. A separate static reflection-foot
  repair samples contact texels without blending the adjacent sky; that alone had not fixed the motion problem.
  Underwater scenery is no longer transmitted: a uniform virtual depth (default 10 m) replaces incomplete bed
  depth, scene colour and subsurface geometry shadows. Both builds checked with a prop above/below the surface.
  Water shadow direction is selectable (2026-10-30): Water > Shadows from > Sun (default, visible backdrop sun)
  or Scene light (the light used for the original baked shadows). Both actual shadow directions and menu choices
  checked in 1.2 and 1.0. The new SDK shader_shadows_from request selects the shared map's direction; independent
  maps for simultaneous consumers wanting different suns are not implemented. The latest active explicit request
  wins, legacy requests do not override it; missing visible sun falls back to the scene light.
  Shadows now use LS3D's posed materials each frame, including alpha tests and complete railway models (owner
  verified both wagons). Blocker-dependent PCSS softness is available. The old 0.25 s mesh scan is diagnostic only.
  3D waves (2026-10-30): a grid-clipped, distance-tessellated surface uses the FFT's height and horizontal
  displacement, with a separate water depth buffer for crest occlusion. Both builds checked at low/grazing views
  and in wireframe; GPU geometry counters confirm actual displaced rendering. Settings: 3D waves and Wave height.
  Contact attenuation uses fresh reflection depth and is view-dependent; it cannot pin cut wall feet without that
  reflection. The reflection camera remains on the mean plane. Displaced water now supplies temporal depth and
  previous-wave/camera motion before DLSS, with matching jitter; the owner confirms reconstruction works well.
  Owner follow-up (2026-10-31): in perfectly calm/flat water, fast camera motion with DLSS makes reflections
  drift as if a static picture received the surface's strong motion vectors. Queue a separate temporal repro:
  hold wind/height at zero, compare DLSS off/on and camera translation/rotation, inspect reflected-object versus
  water-surface motion and disocclusion/history masks. Surface depth/motion alone may not describe reflected
  radiance. Investigate after the current visual/material block; do not claim the cause is confirmed yet.
  Auxiliary renders skip LS3D's audio update block; the owner confirms sound no longer stutters.
  Painted sun/cloud reflection is accepted by the owner (2026-10-31): sky-depth HDR expansion before roughness
  filtering, soft `sun_radius` support (18 degrees default), no independent analytic disc. Offscreen water now
  conservatively skips the full surface/FFT and reflection; asynchronous visibility is invalidated by camera or
  displacement-setting changes. The owner resumed the saved 19-to-5 FPS case with infinite draw distance.
  The current world-ray path has a separate 30 FPS gate at native 1440x810. The first CPU profile measured
  about 280 ms in source collection at a 384 ms frame. A controlled single-lab A/B now isolates the largest
  remaining cost to collecting about 16,000 native reflector draws every frame (133 to 139 ms). The same
  view renders at 55.9 FPS with stock water. Remove redundant static source replay through verified native
  state and content revisions, then compare the full-resolution GPU transport on equivalent hardware queries.
  Local tree work and part of instance placement now use bounded CPU workers. In the 1.0 lab, compact
  indexed decode and bounded staging also address expensive CPU reads from native buffers. Keep producer
  reads on the game thread and cap x86 staging when building the retained static source path.
  Native index revisions now prove nearly all index reads in the sampled 1.2 bank view, reducing the
  observed geometry-copy stage to about 7 ms in 1.2 and 10 ms in 1.0. Native revision lifecycle tests
  passed in both labs. In 1.2, a fresh-water diagnostic without DLAA averaged 4.41 FPS, with 63 ms
  waiting for D3D11; with DLAA the D3D9 bridge still times out in the bank view. Native group replay
  and the full-resolution GPU transport remain separate priorities.
  A reversible DXVK run keeps DLAA and water active with zero Wait11. Ordinary managed-texture
  revision stamps reduced collection from 536–561 ms to 74–79 ms in the moving 1.2 bank view.
  The latest bounded texture upload and parallel TLAS run measured 3.34 FPS and 619 ms p95.
  Geometry and texture counters isolated a 21.10 MB per-draw attribute/material update.
  Shared mesh attributes pass WARP equivalence, and exact material interning reduced a
  sampled table to 0.56 MB. One moving 1.2 DXVK/DLAA checkpoint reached 6.66 FPS at
  166 ms p95. FVF reuse passed mirror checks in both labs and the late DXVK CPU
  shadow wait is gone on the GPU-fence path. A later 16384-square shadow copy
  took 178 ms on Vulkan; the shared R32F alias now removes it on supported DXVK
  with exact samples and the native-copy fallback retained. Shared packed BLAS
  and compact attribute leases cut frozen packing and placement from about
  10 ms to 2.9 ms with pixel-exact water. A source-domain opt-in excludes
  geometry beyond the existing optical and waterline reach. The frozen
  1.2 comparison dropped 3,903 native draws with pixel-exact water. A
  moving 1.2 DXVK/DLAA run reached 8.49 FPS and 136.53 ms p95, with 109.13
  ms median game-thread CPU. Host-owned background finalization overlaps
  the native bridge on 1.2. A moving comparison reached 8.69 FPS and
  135.68 ms p95, at 102.65 ms median CPU. A volatile pose tail now keeps
  stable BLAS prefixes available for exact partial uploads; sampled
  upload medians fell from about 14 to 7 ms. Owned material/placement
  staging cut the native collection median to 47.94 ms in a later
  comparison. The same worker now also builds the current waterline
  from checked plane heights. The latest 1.2 candidate sampled 10.45 FPS
  with zero late frames and pixel-exact water in the fixed comparison.
  Unresolved mesh preparation uses an 8 MiB owned staging budget and
  the existing two mesh build workers. Both labs have this version.
  Current-revision texture slot reuse passed both labs, with unchanged
  frozen pixels. Private retired packed-archive reuse passed both labs.
  In 1.2 A/B/A/B it reduced packed geometry from 8.3–9.8 to 2.7 ms,
  with 10.12/10.52/10.28/10.58 FPS and exact frozen water pixels.
  The one retired slot is capped at 32 MiB and uses sole ownership plus
  exact stable content revisions. Eight-mesh worker grouping preserved
  pixels but its in-process interval included zero, so it was removed.
  Native static packet reuse remains a CPU target. An explicit metadata-only
  prototype preserved native hashes but deferred warm-state restoration
  still gave 10.29/10.21/10.30/10.15 FPS in A/B/A/B. Its SDK and host changes
  were removed. The 30 FPS gate is open.
  The full native-city x64 Vulkan fixture matches software and hardware
  traversal bit-for-bit across 3,499,200 transport float4 vectors at 1440x810.
  Fractional anisotropic cube sampling differs from D3D11 on Vulkan.
  D3D12 preserves that sampler exactly and gives exact software/hardware
  transport at 17.97/12.15 ms with GPU-shared native images. Rare DXC/FXC
  arithmetic differences remain. D3D11-created NT textures pass two-frame
  GPU-fenced roundtrips in every required format and full captured extent.
  The full isolated GPU relay now returns all 3,499,200 transport float4
  vectors per arm to D3D11 exactly, with the output wait queued only after
  successful submission and signal. This is not production integration.
  SDK cross-process producer/consumer helpers now pass four x86/x64 GPU
  roundtrips, immutable replacement, mutable inputs and generation restart.
  SDK DXR bounds construction is GPU-only and preserves the native fixture.
  The persistent x64 water worker and same-frame fallback are connected
  behind an unsaved opt-in diagnostic. Separate allocation/content revisions,
  persistent NT texture ownership and one deferred flush remove the initial
  live driver waits. A bounded preceding-frame completion wait avoids repeated
  software work while a hardware result is pending. Paired full-river
  1440x810 DLAA output improves 11.024 to 11.629 FPS, only 5.5 percent.
  Seed about 23 ms plus actual transport about 30 ms already exceeds the
  full-frame budget. The owner requested an optimization architecture review
  and a stop to new experiments/integration. Evaluate a shared authoritative
  water surface and conservative GPU intersection hierarchy against the
  complete residual frame budget before more micro-optimizations. See the
  journal audit. Hardware remains opt-in. The 30 FPS gate is open.
  Actual-fixture attribution now gives material/radiance-query bypass 3.754 ms
  versus its adjacent full 12.891 ms, while wave bypass gives 9.767/14.971 ms.
  These output-changing ceilings put transport material evaluation ahead of
  a wave-only rewrite. Native primary seed repair costs about 24 ms in the
  full-river 1.2 view before spatial bounds. The ordered seed now checks a
  GPU-built wave interval and rejects whole quads proven behind opaque depth.
  Covered pixels matched bitwise in the same-frame seed comparison. The
  sampled seed is about 16–17 ms full and 6 ms behind the road. Primary
  intersection still needs less work per ray to reach the full-frame budget.
  The exact tap-address optimization is in the shared sampler. An opt-in DXR
  facet path retained every result of the full-size city fixture while cutting
  transport from 18.856 to 12.665 ms with the sampler change. Check native
  frame time, cross-build stability, and grazing-edge and motion parity before
  considering the facet path for normal use.
  Native tests show 11.27–11.64 FPS on the full-river 1.2 DXVK view and
  7.48 FPS on 1.0's 9Ex path. Temporary 1.0 DXVK GPU ordering reached
  14.60 FPS at the same 1440x810 with four samples. Exact revision matching
  reuses the whole facet acceleration structure while its inputs are stable.
  With spatial bounds on the same native setup the full-river medians are
  74.31 ms in 1.2 and 123.71 ms in 1.0. Holding source behind the road raises
  1.2 from about 17 to 36 FPS, while the full view remains GPU-limited.
  The compact facet worker now keeps each original sample but schedules the active rays
  in GPU queues. Paired native frame medians are 67.15 ms in 1.2 and 118.60 ms in 1.0.
  Staging upward hit selection and opaque shading reduced 1.2 worker trace from 25.81 to
  18.41 ms. Both labs passed same-frame transport comparisons in motion. The latest
  serial release medians are 64.61 ms in 1.2 DXVK and 97.56 ms in 1.0 9Ex at native
  1440x810 with the opt-in hardware facets. Temporary 1.0 DXVK on the preceding host
  reached 74.71 ms. The 30 FPS gate remains open.
  Source inventory associates 88 percent of current 1.2 draws with city cache blocks.
  The host keeps content revisions stable across writes that match the published bytes. The
  native resource probe reduced false invalidations from hundreds to tens in both builds.
  The retained source path still needs final membership, binding and material validation.
  The C++ and Rust offline retained-cache replay agrees on ordered output for both native
  instance archives. Refreshing only dirty groups is much cheaper after the data is known.
  Language choice had little effect on that interval. The new cache is being developed
  in Rust. The same-frame native probe skipped 33 preparation calls and 73 observer
  draws for one sector block in both builds, with matching effective material and
  geometry inputs. The subsequent live cross-frame parity probe matched native
  draw order and effective inputs in both builds through moving, hidden and
  reappearing props. The integrated trial replayed over 6,600 native rows
  per warm frame in each build. The SDK consumes Rust's retained material
  templates with current owned meshes, skipping repeated Add preparation.
  Packed receipt validation costs about 1.3 ms after capture, and hot reload
  clears and rebuilds the cache. The 1.0 stream-out diagnostic confirms
  current-marker rejection and same-frame full fallback on late writes.
  The branch collector skips complete current subtrees, with exact
  ordered native parity across moving and hidden props in both builds.
  An owned mesh batch supplies up to 7,600 warm rows without retaining
  their normalized host buffers. The Rust ordered delta planner stages
  2–6 percent of accepted placement/order/material buffer bytes. Both
  remain trial paths without a repeatable whole-frame gain.
  A same-phase native comparison confirms that grouped owned allocation
  revisions reproduce every direct range check. It remains an opt-in
  proof of ownership with comparable postflight cost.
  The Rust ordered topology tape also matches current native traversal
  and draw publication, including partial repair after a local topology
  change. Its in-place repair removes some repeated native traversal,
  but the current proof offsets most of that saving. The tape remains
  isolated while the larger source and GPU costs are addressed.
  The x86 Rust planner reproduces current ordered mesh and material
  IDs and primitive ranges. Live same-frame audits match the prior
  publication in both builds, with lower sampled worker staging time.
  A temporary 1.0 DXVK run removes the 9Ex CPU handoff wait and reaches
  60–66 ms at native size. Current source and worker join are still
  expensive. The planner and bridge comparison remain isolated.
  The opaque waterline cache matches the full current model in both
  builds, but its frame timing does not improve reliably. Native source
  attribution points to per-marker proof and consumer replay plus the
  remaining ordinary native preparation as the larger CPU targets.
  Live owned GPU pages and consistent full-frame savings remain open.
  Rust's spatial DXR probe preserves all four-sample output bytes while
  reusing 837 previous bottom-level GPU addresses in an archived transition.
  Serial moving-view tests in both labs do not establish a full-frame gain
  because the existing flat structure already avoids most builds there.
  The probe stays isolated. Primary wave intersections, current shadow
  work and native collection remain the larger timing targets.
  Native 1.0 rigid source preparation now batches the pool publication boundary.
  The matched probe reduced both buffer-tree scans from about 13–14 to 4 ms
  per collection. Both labs passed source and device state checks.
  A retained native texture bank would move the original trilinear taps to
  hardware. The fixture saved about 1.9 ms with one-byte final differences
  at 123 water pixels. See the frame architecture review in WATER_REFLECTION_PLAN.md.
  The matched native frame has about 19.10 ms outside water, so a 20 ms
  water-only result would still exceed the full GPU budget.
  Source replay, the synchronous same-frame shadow receiver readback,
  late caster submission and GPU transport remain above the 30 FPS budget.
  The water shadow replay preserves full native transport with only 9.57%
  of the original map's tiles. Live conservative receiver tiles and
  native stencil preserve the sampled water view, but do not improve
  frame time while caster traversal/submission stays complete.
  The x64 Vulkan capability and shared-texture probes preserved complete
  RGBA32F seed and result texels and directly accessed both R32F shadow
  extents. A standalone x86/x64 GPU roundtrip preserves all four slices,
  and the full transport shader compiles with ray queries. The original
  native material fixture passes on Vulkan, including mip-aware alpha,
  compact attributes and coplanar order. Next gates are complete frame
  publication and transport, native motion parity and end-to-end frame
  time with all four samples.
  Ordered water seed raster already passed native visual comparison in 1.2.
  See WATER_REFLECTION_PLAN.md for the quality gate and JOURNAL.md for measured progress.
  Finite receiver triangles and tighter light-camera box steps reduce unrelated caster draws without reducing
  range or quality; both builds passed integrated tests. The initial mid-frame attempt exposed missing native
  IGraph render-property and viewport restoration; both are now preserved, validated against both binaries.
  Long-distance receiver-only consumers fit the map from SAME-frame opaque depth, then intersect the actual
  finite water geometry. Near-sector visuals, world shader rules and view-pass consumers retain early shadows.
  Start-view same-run A/B: 109.65 to 56.39 ms, -48.6% +/-0.146 ms; captured frames pixel-identical. Disabled DLSS
  also releases motion replay now. Main city and moving-camera reflection costs remain; batching was evaluated
  (56.15 to 27.35 ms) but left off because its silhouette differences violate this task's visual requirement.
  Details/evidence and the earlier failed experiment are preserved in WATER_RENDER_PLAN.
  Shadow hide rules now cover the light camera too, excluding baked watercity.stin shade from casters. A shared
  tracked device mirror and shader-read constant masks remove redundant per-caster device queries. Receiver-fit
  coverage replaces water's fixed 120 m shadow boundary while retaining density (up to the device's texture cap).
  The measured 35--40 FPS camera and ongoing stage timings are in docs/WATER_RENDER_PLAN.md. Engine visibility,
  reflection and required device ownership waits remain costs to investigate; this is not an ideal-optimum claim.
  The reflection costs a whole second drawing of the scene (7.1 ms in 1.2 at the embankment, the GPU's mostly):
  narrowing its culling to the water's part of the screen, or a smaller picture, not tried. Water at another level
  (the fountain at 2.4 m) reflects the sky (one reflection view: the plane the screen shows most of). The night's
  water, rain on it, wakes of boats and splashes are not done (the owner: no physics; a visual first).
  Drawn by a graphics pass over the finished frame, the water covers what the game draws translucent over it (car
  glass, particles, smoke) and writes no depth for them: the right place is the game's own drawing of its water,
  after the opaque world and before the translucent (a Direct3D 9 shader rule with the reflection, the ripples and
  the scene so far as its textures: no Direct3D 11 at all, no bridge's wait). At grazing views the ripples' normals
  lift the reflected rays so much that a wall's reflection gives way to the body's colour near the waterline: to
  be looked at (masking of facets turned away, the slopes' filtering along the view).

- **menu.value on a settings selector** (2026-10-30): setting Water's shadow selector to 1 returned 0 and did not
  change it in either build. start.cpp SafeSetValue calls the generic game menu setter, whereas the mod page's
  MenuPageValue dispatches by control kind. The real menu interaction works (1.2 cycles on click; 1.0 opens a
  dropdown, then the option is clicked). The generic bridge setter needs investigation and a separate authorized
  tool fix; it was not changed as part of water rendering.

- **The motion vectors cost a third of a far frame** (2026-10-26, item 31a; seen in the 1.2 lab with dlss_nr on, the
  whole city from 120 m up: about 35 000 draws a frame, 91 ms). `profile`: host/motion.cpp's MotionAfterDraw and
  DrawAgain about 17 % of the game thread, its per-draw hash lookups (the visuals' `Key` and the skins' `SkinKey`
  maps, `_Find_last`) 11 % self. Fine at the freeride's start (500 draws), not at a far view: a lookup a draw kept
  flat (an index stored on the visual, or one table probed once per visual) is the fix; measured on a clean lab
  first (dlss_nr and fusion_fix off).
- **The reference shaders' picture: what is left** (2026-10-26, item 31a; both builds alike). In the far scene 0.87 %
  of the pixels differ by more than 8 of 255 from the game's: thin edges (the vertices transformed in the shader
  against the fixed pipeline's, the depth at near 0.05 and far 5000) and the bridge's shadow on the water (the owner
  told what it is), which the reference draws otherwise: a shadow's draw state not yet read (shader.survey).
- **The whole city's far frame: what is not looked at yet** (2026-10-26). Whatever the game hides by other rules
  than the city's blocks, the occluders and the LODs' distances (a frame's own hide distance, the portals of
  sectors other than the street's) was not searched for: no far object was seen missing (the owner compared the
  frame, 1.2 and 1.0), and LOD quality 100 adds only finer LODs (892 draws more, no new object in the picture's
  difference). The depth buffer's precision at near 0.05 and far 5000 was not looked at (no fighting seen).
- **The game's own bugs: what host/fixes.cpp leaves** (2026-10-25, knowledge/notes/game.md; always on). The options
  are written only when the game quits by its menu's Quit (not at Alt+F4 or a closed window: the game's own way).
  1.0 writes HKEY_LOCAL_MACHINE where it reads it: in the 1.0 lab the write is refused (RegCreateKeyExA 5, no
  registry virtualization for that process) and nothing is kept; a player's 1.0 keeps its options through the
  VirtualStore (the owner's) or as an administrator. The loader's own write guard (the run's `resolution`,
  `fullscreen`, `adapter` given their registry's values back in that write, host/start.cpp) is seen in 1.2 only, 1.0
  never writing there. A Sniper Mode key that does conflict with another is still reset at the load (the game's
  intent). The key names were seen in a Russian layout and a joystick in the system's Russian; another language's
  font (a Czech or Russian edition) keeps DirectInput's names whenever they are in its code page. Not yet seen on
  the tester's machine. The empty traffic slot (C_traffic_car::AI, a policeman asking for a car): the stub is in both
  labs' memory, the crash's condition was not made again.
- **Stale index owners at exit: guarded in 1.2; lifetime origin unassigned** (seen in the tester's crashes of 2026-10-25: four of five at the
  menu's Quit, LS3DF+0x5AC2E in C_IBManager::m_FreeAllIBuffers from IGraph::Close; knowledge/notes/game.md "The exit
  crash"): the game is closing anyway, but each leaves a dump of hundreds of MB that a player then sends.
  The 2026-11-03 tester dump, inspected 2026-11-06, confirms a single stale index-slice owner slot in reserved
  memory at shutdown. Custom river_water was absent. On November 6, host/fixes.cpp added a final-driver-cleanup-only
  guard: validate all three owner words and writable memory before clearing, while retaining native buffer cleanup.
  Two native 1.2 tests deliberately decommitted an allocated slice owner's page; both hit the guard without a dump,
  and the second's process handle confirmed exit code 0. Unit tests and both builds' address checks pass.
  The configured tester copy exited cleanly without this patch after city -> menu -> Quit, so the original trigger
  remains intermittent. Creation/free attribution is still required to fix the earlier lifetime violation.
  Candidate is installed in lab 1.2 only; the tester copy and 1.0 are unchanged (1.0 lacks these owner stores).
- **AI detour with node index -1 fixed in both labs** (tester crashlogs.zip, October 29):
  gameplay crash at Game+1007B2 in ai_path::GetSpecNodeC during mise18-mesto. The captured one-waypoint route
  has node index FFFFFFFF; native code reads table base 569CF00C minus 30 bytes, hitting PAGE_NOACCESS.
  Both builds now send that one-waypoint case through the existing plane-based detour arm. Native tests
  generated a detour around a parked car with index -1 and exercised the original solver with a valid index.
  The tests reproduce the route state from the dump in freeride. The original mission sequence remains
  a separate reproduction case. See knowledge/notes/game.md.
- **ASI mods that write Game.exe without VirtualProtect: only the pages they write are opened** (2026-10-26,
  host/asi_compat.cpp): libMafiaCountrysideMap 2.0's countryside map works in 1.2 (seen in the lab: Tab in the
  countryside freeride). The page stays writable for the run (such a plugin writes again later); a plugin that
  writes the game's data while the game reads it on another thread is not made safe by this. Not seen with another
  such plugin, nor in 1.0 with a real one (this one supports 1.2 alone: 1.0 is the offline test's).
- **`vb.set {rename: false}` under `render.set {batch: true}`: 0.57 % of the far frame's pixels differ** (2026-10-27,
  1.2, host/vbrename.cpp): at the silhouettes (worst 213 of 255), stable in each mode. The batched picture with the
  renaming is batch.cpp's reference exactly (0.271 / 0.228 / 0.187 of 255 against LS3D's, 1.02 %), and `vb.check`
  finds every buffer's copy drawn equal to what the game wrote in both modes: the A mode alone (a measure's
  baseline) draws otherwise there. Not found why; without batches both modes' pictures are the game's.
- **A presaved 4096x4096 map drew invisible on 9Ex** (2026-10-26, knowledge/notes/game.md): the packs'
  `fullmap_1.565` as the Tab map's texture was drawn and showed nothing in the 1.2 lab (9Ex, our dxwrapper's
  managed textures in video memory), while the same file showed in the tester's copy on DXVK and the .bmp showed
  in the lab. Suspect: MmlManaged (third_party/dxwrapper/patch.py) with how LS3D fills a presaved texture. Not
  isolated: an A/B in the lab with the presave (MmlManaged on and off), then the texture's levels read back.
- **Gamepad hotplug** (host/joyplug.cpp). A physical Keychron controller arrived after native enumeration and
  before notification registration in Mafia10Fixes on 2026-11-10. The startup check and its retry cover that gap.
  Both labs reopened real attached devices after a synthetic drop with zero notifications. A physical reconnect
  after registration and the fallback poll thread (no CM_Register_Notification: Windows 7, Wine) still need
  direct verification. The running mission's force feedback effects stay on
  the old IJoys until the next mission's load. `input.actions` shows a joystick's button names (IJoy's, in the
  system's code page) as the game's language's (a Russian system's "Button 0" came out as "Êíîïêà 0"): converted with the wrong
  code page.
- **The graphics bridge on Direct3D 9Ex waits for both devices each frame** (2026-10-24): 9Ex has no fence and no
  keyed mutex, so the game's thread waits for Direct3D 9's work before the passes and for Direct3D 11's after them
  (event queries): the CPU and the GPU take turns, which a GPU-heavy frame pays for (a player's RTX 5060 laptop at
  2560x1600 held near 30 fps in every DLSS mode). Under DXVK the two devices are ordered on the GPU (shared fences:
  the dlss_nr pack ships DXVK's d3d9.dll for it). For 9Ex itself the way would be D3D9On12 (Direct3D 12 fences under
  Direct3D 9: IDirect3DDevice9On12's Unwrap/ReturnUnderlyingResource), through dxwrapper: not tried.
- **DXVK's hand-over still costs the game's thread** (2026-10-24): each hand-over flushes DXVK's command stream and
  waits for its CS thread and submission thread to have submitted everything (FlushRenderingCommands,
  LockSubmissionQueue: the interop's only way to put a submission of ours in its order), about 0.7 ms a frame at
  1280x960 on the RTX 3070 (`gfx.state` timing.hand_ms), two a frame (and two more with frame generation). Not the
  GPU's time: that is ordered by the fences.
- **The world drawn smaller: pretransformed draws** (2026-10-24, gfx_upscale): a draw with screen-space vertices
  (XYZRHW) between the world's start and stage 1 is not scaled with the viewport. None was seen in the freeride's
  picture in either lab (the lens flares and the 2D come after stage 1), but the world's draws were not surveyed by
  their vertex format: a mission's effect drawn so would sit at the frame's size in the render size's corner.
- **Fusion Fix's remaining omissions** (2026-10-25, mods/fusion_fix). Not ported: WriteSettingsToFile (the
  registry's settings in savegame\settings.bin: with an empty file the game started at 800x600, the tester's case),
  ConsoleGamma and SMAA (shaders on d3d8to9's device at LS3D's render's end: for the loader, graphics passes to be).
  Seen in both labs at 1920x1080 and 2560x1080 (`game_launch` resolution): the HUD and radar round and in the
  corners, the FOV Hor+ (and the game's own Vert- back when the mod unloads), the pause menu, the radar's map (the
  game's own map's name and transform: a countryside map plugin's whole map on the radar too, 2026-10-26), the
  free camera, the settings applied live, a hot reload. Not seen: a cutscene's borders, the credits' missing line,
  every menu at a wide screen (the main menu's panels, the garage, the race's), the eyes at a mission's load, the
  scratches, a pad's dead zones, the borderless window (whether the labs ran in a window was not looked at), the HUD's texts at 1.1's layout
  (no 1.1 here). The pack's layout: back to Ultimate ASI Loader as dinput8.dll and dxwrapper (D3d9to9Ex 0) over DXVK
  (2026-10-25: as d3d8.dll Ultimate ASI Loader loaded the tester's ASI mods into Setup.exe, which they stopped). Seen
  in a copy of his folder with his mods: Setup.exe's dialog, the game, the brightness drawn in a window; fusion_fix's
  part `ijoy` (a pad's dead zones) not found there (one of his mods patches IJoy.dll first); his
  libMafiaCountrysideMap2.0.asi faulted once at the start (caught, the game went on; since 2026-10-26 its writes
  are let through: host/asi_compat.cpp). Not seen there: frame
  generation's caps, the memory with his textures. The trees' leaves look white in that copy whatever the layout
  (without his ASI mods, his maps\, DXVK, on 9Ex alike; green in the 1.2 lab): his game's own files, not looked into.
- **Frame generation on a full-screen device** (2026-10-25, the RTX 5060 friend's log of 2026-10-24: 800x600 full
  screen, "the showing on the game's thread: a full-screen device"; he saw 20 fps and a long input lag with frame
  generation): a full-screen device gets no showing thread (host/gfx.cpp: one swap chain alone shows there), so the
  generated pictures are shown on the game's thread, the waits between them on it too, and the interval they are
  spaced over is measured from one Present to the next, the waits in it: the game's rate falls to its own over
  (pictures + 1). Measured 2026-10-25 with that way forced in a window (`gfx.state {"show_thread": false}`, 1.2 lab,
  RTX 3070, the stand-in): 2x the game 93 fps on the thread, 53 on the game's thread (shown 186 / 106); 4x 46 / 21.5
  (shown 185 / 86): the tester's 20 fps. Done the same day: Setup's full screen is made a borderless window while a
  mod has "gfx": true (host/fullscreen.cpp); seen on a third monitor in both labs (9Ex) and in the pack's layout on
  DXVK. Not seen: the Reset path (LS3D resets with its full screen's parameters after the options' resolution: made a
  window again there, untested), the game's exclusive full screen without a gfx mod since `game_launch`'s
  `fullscreen` (a monitor and the focus taken). DXVK numbers its adapters otherwise than Direct3D 9 (`adapter` 0, 1
  and 2 all gave the primary monitor there: the borderless window always lands on it under DXVK).
- **Frame generation on Direct3D 9Ex costs the game's thread its waits** (2026-10-25): the showing never holds the
  game (its own thread, its own Direct3D 11 swap chain), but on 9Ex the frame is handed to Direct3D 11 by waiting on
  the CPU for Direct3D 9 to finish it and for Direct3D 11 to have read it (no fences: the 9Ex gap above), 1.9 + 1.0
  ms a frame measured at 1280x960 (the game capped at 60: 57.2 fps with 4x against 59.8 without; at 90: 75.6 against
  88.7 at 1920x1080). On DXVK none (89.2 against 88.7). The way out is the same as the 9Ex gap's.
- **DLSS on an RTX 50 with the upscaler** (2026-10-24): the render-size world, the mip bias and the GPU-ordered DXVK
  path are seen on the RTX 3070 (SR alone, frame generation's stand-in); DLSS-NR at the render size, DLSS-FG itself
  and the frame rate on the friend's RTX 5060 laptop wait for his next logs (the log's minute line now says whether
  the CPU or the GPU holds the frame).
- **DXVK fails to renew a fixed-function vertex constant buffer** (2026-12-06, Steam 1.2, RTX 5060 Laptop):
  two `mise15-mesto` crashes in DXVK 3.1.1 at `d3d9.dll+0x4A9D5` follow a failed 64 KiB allocation.
  `D3D9ConstantBuffer::Alloc` dereferences the empty replacement slice. DXVK 3.2 retains that code.
  The DLSS pack builds DXVK 3.1.1 with the local recovery patch. The source change waits on the D3D9 submission
  fence before reusing storage. Four injected failures passed on each game build and the packaged DLL passed
  a clean load of the affected 1.2 mission on the RTX 3070. Validation on the affected laptop and the source of
  the memory pressure are still open. See the 2026-12-06 Renegade entry in the journal.
- **The Vulkan graphics bridge can stop during Lucky Bastard** (2026-12-07 follow-up, RTX 5060 Laptop):
  one run lost the Vulkan device after the mission loaded and another timed out waiting for the bridge's copy.
  GPU-ordered submission needs a way to distinguish a late ring slot from a dead device while preserving the
  shared texture handoff order. Railway and Lucas checkpoints loaded with the existing renderer on RTX 3070,
  and all 18 supplied racing models loaded as native props. The affected laptop's asset mapping and GPU loss cause
  are open. The December 7 and 9 downloads add device loss about six seconds after load with both NR + Quality
  and NR + Ultra Performance. The Quality loss has no showing or Frame Generation textures. A separate
  December 9 timeout disabled the bridge before a normal game exit. Trace the timed-out submission's direction
  and ownership before implementing recovery. For device loss, compare the same save and renderer settings on the
  laptop with each texture pack and record memory budgets at the failure.
  [Run correlation](JOURNAL.md#2026-12-10--renegades-december-7-and-9-lucky-bastard-logs).
- **A dedicated DXVK texture upload buffer can fail to allocate** (2026-12-07, Steam 1.2, RTX 5060 Laptop):
  The December 10 texture audit found 4,769 MiB of managed D3D9 image storage in the local railway fixture.
  DXVK already evicts to non-local memory. The tested lower local budget shifted allocation to that heap.
  The full-resolution streaming stage needs lossless backing for cold textures and matched timing and
  first-use pixel checks. [Texture residency audit](JOURNAL.md#2026-12-10--lucky-bastard-texture-residency-audit).
  **Texture disk cache (restart)** is now an opt-in loader rendering setting for the patched x86 DXVK.
  It moves eligible managed 2D textures' CPU copies to temporary files and keeps their existing mapping policy.
  GPU residency, the x86 mapping budget, and scene prefetch are separate work. Measure disk use and loading
  latency alongside commit before recommending the setting for a texture pack.
  [Opt-in disk cache trial](JOURNAL.md#2026-12-10--opt-in-dxvk-texture-disk-cache).
  Track x86 address fragmentation, system commit and each GPU memory heap separately. Qualify against
  scene transitions and a larger fixture with distinct textures. Filename deduplication does not establish
  useful capacity on the railway sample. [Headroom design](JOURNAL.md#2026-12-10--memory-headroom-for-larger-scenes).
  Opt-in `MML_DXVK_MEMORY_TRACE=1` now samples these counters during texture creation as well as rendering.
  The local Renegade railway and Lucas Bertone checkpoints passed in both cache modes. The Lucas comparison
  showed 4,755 MiB less growth in system commit with essentially the same address-space and DXVK heap use.
  Full-city Free Ride in the same copy activated 315 blocks and reached 4,416 MiB of DXVK non-local
  allocations with the cache enabled. It provides a heavier local comparison for streaming work.
  The per-scene sampler trace and bounded prefetch replay add a qualification workload for this fixture.
  Its two in-place reversals required up to 934 MiB absent from the previous view. Plan prefetch using
  prepared sector source sets and keep the current allocations where coverage or readiness is unknown.
  [Texture working-set replay](JOURNAL.md#2026-12-10--texture-working-set-and-prefetch-replay).
  Cross-checked the native SDK's texture sets against the first reversed scene on both builds and Renegade's
  heavy pack. The full native preparation took up to 1.85 seconds on the wide fixture and still missed used
  textures. Build a cached material index around streamed block lifetimes and retain unclassified resources.
  [SDK coverage and the MSE startup fix](JOURNAL.md#2026-12-10--sdk-texture-source-coverage-on-a-camera-turn).
  The opt-in SDK now indexes active blocks from static material slots and main-world texture binds. Its
  budgeted prefetch collects request fences without blocking on the GPU. The next qualification is to
  correlate actual upload success and first-draw use per resource through a cold turn and a block transition.
  Leave eviction disabled until that passes with frame pacing and first-use image checks on both builds
  and the heavy pack.
  [Regional texture SDK](JOURNAL.md#2026-12-10--regional-texture-index-and-prefetch-sdk).
  Isolate cold transition and memory stalls with native visibility. The forced 5,000 m benchmark reaches
  255 ms with the SDK disabled and spends the bulk of its time drawing the full city. The local railway
  checkpoint's post-load windows peaked at 43 ms. Keep these workloads distinct when qualifying eviction.
  [Frame attribution](JOURNAL.md#2026-12-10--attribution-of-the-255-ms-regional-texture-stress-measurement).
  Native-visibility cold camera transitions now correlate individual early requests with
  draw-driven transfers and the first presented view. All early requests in the local test
  found their images already uploaded. The first Renegade view still contained 525.7 MiB of
  managed images outside the early request set. Keep those resources protected. Qualify
  with textures that actually require restoration after a controlled release, and verify
  the first draw under pressure on both builds before enabling eviction.
  [Native transition audit](JOURNAL.md#2026-12-10--native-visibility-texture-transition-audit).
  The opt-in prototype now proves an allocator release and pixel-identical mip restoration
  for RGBA8 and DXT1 via both prefetch and first bind. Parallel lab proof used isolated
  D3D9 devices. The loaded Renegade checkpoint also passed on its game device.
  Add fence-based retirement and ownership over exact per-texture eligibility before
  trying a region's real assets. The prototype's synchronous drain is for measurement.
  [Controlled reclamation audit](JOURNAL.md#2026-12-11--controlled-dxvk-managed-image-reclamation).
  The fence-based trial released an allow-list of real world textures on 1.0, 1.2 and
  Renegade. Early prefetch completed before the first relevant draws on uninterrupted
  approaches. A narrow retention set missed four textures on an abrupt turn, and a
  late approach trigger missed textures on all three installations. The SDK audit now
  measures real draws against active-block retirement and predicted upload deadlines.
  Prioritizing restoration when the last active block association disappears reduced
  misses on the retail labs. Renegade still recorded 159 deadlines missed, mainly
  textures admitted after the first-use scene or absent from the queue. The native
  camera and LOD visibility audit reduced the heavy fixture to two missed deadlines.
  Both came from cached world bounds that had yet to be resolved or diffuse bindings
  missing on lightmapped objects. With both sources indexed correctly, the heavy route
  has no approved retirement candidates. The scene catalogue now associates pooled
  template materials with all their native placements before active block handoffs.
  The former readiness miss is absent in both retail lab replays. Placement-specific
  bounds now identify candidates on both lab routes and the longer heavy checkpoint
  replay. Controlled release and prefetch freed 63.94 MiB in DXVK across 15 images
  on Renegade's checkpoint. The SDK's paced live planner separately reclaimed
  23.68 MiB at peak with heavy textures. The final paired replay joined 48
  real first-use scenes across the three installations without a readiness
  miss. Heavy restore submissions peaked at 3.42 ms of CPU time in one
  scene. Players can opt in through the loader's DXVK memory page. Qualify
  unknown-resource headroom and native Frame Generation pressure before
  making retirement the default.
  [Native retirement audit](JOURNAL.md#2026-12-11--fence-based-retirement-of-selected-native-textures).
  [Camera motion audit](JOURNAL.md#2026-12-11--texture-retirement-across-camera-turns-and-continuous-movement).
  [Regional residency audit](JOURNAL.md#2026-12-11--regional-texture-retirement-audit-without-image-releases).
  [Native visibility audit](JOURNAL.md#2026-12-11--native-visibility-bounds-for-regional-texture-retirement).
  [Bounds and material source fix](JOURNAL.md#2026-12-11--native-bounds-and-lightmapped-diffuse-sources-in-the-texture-index).
  [Native block handoffs](JOURNAL.md#2026-12-11--texture-ownership-across-native-block-handoffs).
  [Placed bounds and live trial](JOURNAL.md#2026-12-11--placed-texture-bounds-and-a-live-sdk-retirement-trial).
  Reproduce the shared-memory limit with his 2K pack and frame generation on compatible hardware before
  counting the disk cache as a fix for the reported crash.
  [Memory traces](JOURNAL.md#2026-12-10--memory-traces-on-renegades-texture-pack).
  The Chinatown dump identifies a 16 MiB staging allocation failure in the packaged recovery DLL, followed by a
  null dereference in `DxvkBuffer::assignStorage`. The new build retries, can upload in bands and leaves managed
  textures dirty if the pooled allocation also fails. Three injected failure cases passed GPU readback and the
  clean build passed the local Chinatown smoke run. Validation on the affected laptop is still open. See the
  texture upload allocation recovery build entry in the journal.
- **The game faults at its exit in LS3DF+0x5AC2E** (from +0x5BA73, the index buffers' release in drvClose; 2026-10-23
  and 2026-10-24, the RTX 5060 friend's DXVK game, after the session): not reproduced in the labs, not looked into.
- **MCP tools take an unknown parameter without a word** (2026-10-23): `mem_write {"type": "f32", "values": [2, 2,
  2]}` wrote three u32 2s (the parameter is `as`): a taxi's scale became denormals and it vanished. The tools should
  refuse a parameter they do not know.
- **High x86 dump memory-map addresses are sign-extended** (2026-11-06, mcp/src/crash.rs). The tester's
  92CA3CF4 owner slot is in a MEM_RESERVE region with base FFFFFFFF92C6D000. `crash_inspect` looks up the
  unsigned 32-bit address and reports it missing. Normalize x86 MemoryInfoList bases before lookup. The
  triage above used a separate read-only dump parser to verify the actual region. Tool code remains unchanged.
- **A far actor is filmed in an empty world** (2026-10-23): `camera.set {follow}` on a tram 580 m from the player
  showed a ground plane and a few props: the city's sectors are drawn around the player. Not looked into.

- **The 64-bit half outlives a crashed game** (2026-10-22): after the game died mml-sidecar64 kept running and kept
  the dead Game.exe's process object alive, so the next start of that folder quit at once (seen three times). The
  sidecar must end when its game ends (wait on the game's process handle). And a crash's dump fails when the address
  space is spent (0 bytes, 0x8007001F: no memory left in the process to write it): a dump written from outside (by
  the sidecar) would not.
- **A game on DXVK hangs in its exit after a crash** (2026-10-22): the game's own exception filter (after ours) ends
  the process with the CRT's exit; ExitProcess kills the other threads, and LS3D's release of its device then waits in
  DXVK's d3d9.dll (SleepConditionVariableSRW) for a thread already gone: the process stays with one thread forever
  (the player's "freezes"; ended here by terminating that thread). To do: a crash, once reported, ends by
  TerminateProcess (no DLL's detach run), as Windows' own error reporting does.


- **The game's videos** (2026-10-21): (1) a real `BIKk` file is not seen played in a lab (none at hand: RAD's
  compressor shows its licence at its first start, the owner's to accept; FFmpeg's decoder reads `BIKk` by its
  source, the public samples are BIKb, BIKf and BIKi). (2) The sound's start is not corrected for DirectSound's
  output latency (some tens of ms). (3) A device lost during a video (plain Direct3D 9's exclusive full screen left)
  is not handled: the frames are not drawn until it comes back. (4) Plain Direct3D 8 (no dxwrapper) leaves the videos
  to the game's own players. (5) The options' volume is not applied (the game's Bink path does not either). (6) HDR
  (PQ or HLG) streams are not tone-mapped: the GPU's video processor gets their matrix and range, not their transfer,
  so they show flat; none was tested. (7) The DXVA2 path and the copy path are seen only on a GeForce (RTX 3070) and
  under DXVK's d3d9.dll; another vendor's driver may refuse a shared texture or a P010 surface (the CPU's path then,
  logged).
- **Measuring** (item 30, 2026-10-20): (1) *(fixed 2026-10-20: the journal)* the loader's crash filter was set
  again every frame. (2) A return address after a call through a vtable is
  kept unchecked: a stale one there still counts in a function's total. (3) The GPU's span includes its waits for
  the CPU's commands; a frame's GPU work alone is not measured. (4) The machine's other load moves frames by up to
  0.3 ms between segments: `bench`'s interval holds it, but a quiet machine narrows it tenfold; the power plan and
  the CPU's clock are not read. (5) `bounds.csv`, `bounds_10.csv` are the Ghidra projects': `ghidra_cli.py bounds`
  again after functions are made there. (6) The sampler's least interval on a timer is 1 ms (Windows' high
  resolution timer); shorter ones keep a core busy.
- **People skinned on the GPU** (item 28b, 2026-10-20): (1) it does not speed up the plain game: each person's draw
  switches the device from the fixed pipeline to shaders and back (measured with 48 people, about 300 draws: +0.9 ms
  a frame in 1.2, +1.3 ms in 1.0, the CPU's own part down to 0.2 ms): item 31 (every draw through shaders that stay
  bound, the state followed, not asked; 31d). (2) A LOD with an environment map of modes 2 to 5 or lit flat stays LS3D's
  (`why_cpu`). (3) `geom.capture` of a person the GPU skins reads the drawn buffer, which is no longer filled (the
  rest pose instead). (4) The lights' places in the mesh's space are taken when LS3D would light again (bones or the
  sector's lights changed), as LS3D's own colours are.
- **A rule's vertex data on lightmapped objects** (item 28c, 2026-10-20): some I3D_lit_object draws come from a
  vertex set of their own, split for the lightmap (in the city: no LOD record, BaseVertexIndex 387 against the mesh's
  1992, 134 vertices against 133): their order is the lit object's, not yet read, so their second stream stays zeros
  (`why_left_out`, 13 of some 460 draws in the city's view). A LOD of the same count of vertices is taken as the same.
- **The shader rules' constants** (item 27, measured 2026-10-20): each draw a rule takes asks the device for about 60
  states (the transforms, the fog, the stages, the eight Direct3D lights, the material); over every object (about 750
  draws, reference.hlsl) that is some 4 ms a frame in 1.0. The states that change once a frame (the view, the
  projection, the fog) or once a visual could be kept; a person's draw without a rule already reads 25 (CoreConstants).
  Item 31b.
- **The demo's LS3D names** (2026-10-20, `tools/kb_demo.py`, knowledge/notes/external.md): 1255 of the demo's 3109
  functions have no place in LS3DF (qhull, DirectShow, the editor's code, tiny ones folded away); a function 1.2
  rewrote much (I3D_singlemesh::PoseLod, 47 % like 1.0's) pairs only through a hand-checked name of both builds
  (`names.csv` and `names_10.csv` alike), so 1.2 lacks a few. The demo's prototypes go into 1.2's project only where
  MafiaReverse gave none, and only into functions whose prototype is not set already (`sync` keeps one set before).
  The repository carries none of the demo's names (its licence): a machine without the demo has the twins only.
- **dlss_nr** (2026-10-19): DLSS 5 NR's own picture has been seen once, on a player's RTX 5060, far too dark: the
  mod gave the model linear values where it takes gamma ones (fixed, as RTX Remix does; not yet seen again).
  NVIDIA's `nvngx_dlssnr.dll` refuses every GPU but an RTX 50 (Blackwell), and the labs have an RTX 3070. Everything up to NGX's answer is seen in both labs (the
  Vulkan device on the game's adapter, NGX started, its verdict, the round trip of the frame, the inputs as debug
  views); the feature's creation and evaluation, their image layouts and the picture's look wait for an RTX 50 (the
  owner's friend's 5060). The motion vectors are the bridge's (2026-10-20: the camera's and what moves by itself,
  people as wholes; see "The motion vectors" below); pipelined a frame behind since 2026-10-23. Stage `other_gpu` (the game on a CPU's own graphics beside the GeForce, as a player's
  RTX 5060 machine ran it) is not seen: the labs' machine has NVIDIA GPUs only.
- **A thread without TLS in a player's game** (2026-10-19): the Mafia 1.2 of a player's mod pack (Freeride Deluxe,
  the 4 GB patch, a Czech retail release; Windows 11 24H2, the game on "AMD Radeon(TM) Graphics") had a thread made
  with SkipThreadAttach that died in dxwrapper's hooks; the same package ran on the player's clean game. Fixed where
  it can be (dxwrapper built with `third_party/dxwrapper/patch.py`, the crash filter and the taps without TLS; both
  tested offline by such a thread, the release dxwrapper dies there as it did for the player), but not yet run on
  that player's mod pack, and the thread's maker is not known (no dump: the old crash filter died too). dxwrapper's
  upstream (elishacloud/dxwrapper) has the same code on master: an issue or a pull request for it waits for the
  owner's go-ahead. The same player's clean Steam game ran the fixed package (its logs: no crash).
- **The graphics bridge on DXVK** (2026-10-19): made and seen in both labs with DXVK 3.1.1 (`tools/deps.py dxvk`): the
  frame, the views and their passes, the 2D pass, the sun's shadow map. Not seen: ReShade's Vulkan layer on top (the
  player's setup; it is installed system-wide, not tried in the labs), a DXVK older than 3.x (its interop interfaces
  are from 2.1; `gfx.state` says what is missing), DXVK's own `d3d8.dll` instead of dxwrapper's (the bridge needs a
  9Ex device underneath: off, and it says so).
- **The motion vectors** (host/motion.cpp, 2026-10-20): a wheel's spokes spinning show at their edges in the check
  view; billboards move as the camera; translucent draws keep what is behind them (a car's shadow decal mismatches at
  its edge either way); where a person's arm passes close over his body a few pixels hatch (two surfaces at nearly
  one depth: the draw again's LESSEQUAL picks either). People's limbs have their own motion since the same day
  (smCopySkinned's copies; seen in both labs, a walking copy of Tommy, `dlss_nr` debug 1 and 5, and under DXVK in
  1.0 with the city freeride's crowd at 30 to 40 m: 21 LODs known, 80 draws again, 0.011 ms of copies). Seen in both labs, 9Ex and DXVK (the freeride's traffic,
  the player's car driven, `dlss_nr` debug 1, 5, 6).
- **The developer tools' block** (2026-10-19): seen in both labs, but not yet the distances `triggers` draws (a
  mission waiting on a GETACTORSDIST) nor the `names` and `web` views looked at closely in 1.0.
- **PR 2 diagnostics through the SDK** (2026-12-06). `scene_wireframe` changes the fill mode for each
  main-world triangle draw and restores it afterwards. `debug_text` dispatches formatted messages
  through `SCRIPT_DEBUG_TEXT` after the mission interpreter returns. Both builds passed the dedicated
  Developer Tools fixture with camera ownership, flight, ammunition and unload restoration.
  See [the SDK guide](MODDING.md#world-wireframe-and-mission-script-diagnostics).

- **The sidecar** (2026-10-18): a channel has no way to wait for a new version (a 64-bit half reads it when `FRAME`
  wakes it, as `side_picture` and `physx_crates` do, or polls); PhysX's measure did not need one (its poses were whole
  1 ms before the frame read them), a heavier step might. A channel is gone when both halves have closed it, so its
  versions start again after a reload of both. A shared texture has no lock or fence between the processes: the halves
  keep to the rule of two textures written in turn (docs/MODDING.md). Textures can be made only once the graphics
  bridge runs (a mod with `"gfx": true` on at the start); the formats are the ones measured on one GPU (an RTX 3070).
- **PhysX 5 CPU crate example** (2026-10-18 baseline): `PhysX5` remains the CPU target; the later
  `physx_gpu` example already builds/uses GPU PhysX via pinned CUDA components (item19a). Vehicle and
  CharacterKinematic libraries are in the source but not built (a line of `CMakeLists.txt` each). `physx_crates` is one
  way: the crates do not push the game's people and cars back (they are kinematic to PhysX), and the people and cars
  are the game's collision shapes, not their models (item 19b). A crate flung farther than the widest region of
  statics (64 m) or through the world leaves the pile.
- **NVIDIA Flow in `flow_smoke`** (2026-10-18):
  - The first start on a machine waits for NVIDIA's driver to compile Flow's several hundred compute shaders (5 minutes
    the first time in the 1.2 lab, 100 s in the 1.0 lab; again whenever the sidecar is rebuilt: 110 s in the 1.0 lab
    on 2026-10-19). Since 2026-10-19 Flow keeps a pipeline cache of its own in the mod's data folder
    (`third_party/flow/patch.py`, `vk_pipelines.bin`, 8.4 MB): the sidecar rebuilt again, Flow started in 0.49 s from
    it. What is left: the first start in each game folder (each has its own data folder) and after a new driver.
  - The gas at half size (2026-10-19, the default) is brought up by four taps weighted by the depth: a thin thing
    in front of the gas narrower than two pixels (a wire, a lamp post far away) takes the gas's colour of what is
    behind it at its edge. Measured on one scene only (the freeride's start, a fire and a smoke); the ray march's
    cost did not fall to a quarter (0.56 to 0.25..0.33 ms: Flow's per-block work does not scale with the pixels).
  - This Flow consumer uses bone capsules rather than the native posed-skin source interface; clothes' shapes
    are not part of its current collision representation. Host scene-source support does not change it automatically.
  - The meshes' collision (`flow_smoke.collision {"mode": "meshes"}`) is off by default: the owner found it still
    behaving strangely after the bodies were made solid behind their faces; what is wrong was not found yet.
- **An actor made over the open river sleeps** (seen 2026-10-18, 1.2): a car spawned there is drawn but its model
  frame's stamp (`+0x13C`, what C_game::Tick wakes a sleeping actor by) stays -1, so it floats where it was made
  instead of falling in; a person put in the air there stands (a standing NPC does not fall). A ragdoll or a water
  mod moves such a body itself. Why the stamp is not set was not looked for.
- **Orders for people** (host/orders.cpp): a person with a script of his own only (a C_entity: spawn's, the
  missions' NPCs); the traffic's pedestrians are another class, not ordered. A mission's NPC whose own script has
  ended is refused (the game ticks him no more: act state 2, out of C_game's lists; putting him back would make him
  one of the temporary actors, which the game deletes as its own). An order replaces his program: a mission NPC's own
  script is gone for the rest of the mission (it is not saved and put back). A drive's outcome is measured by the
  place (the car within `radius` of the place or of the road's end), not read from the game's chase record (it is
  gone when the command ends); `enemy_car_moveto`'s `natvrdo` and a drive by someone not at the wheel were not
  tried, nor `enemy_car_hunt`; neither are the scripts' events to a program of the loader's (`setplayerfireevent`...)
  nor a list of the people's models (`spawn` takes a model file's name). `attack` is the game's own aim: in the labs
  the first hit came 5 to 30 s after the first shot. `human.drive` is the game's chase drive (C_sledovacka, the
  police's and Sergio's), not the traffic's: started with the car facing away from its way's first leg (a parking
  lot, a car turned round), it turns on full lock across the pavement and cuts back to the way through what is
  there (2026-10-18, 1.0: about 20 crashes, Tommy beside him from 200 to 56, pedestrians run down); started on the
  road facing its first leg, the same 800 m drive gave three light knocks on posts and no one hurt
  (`knowledge/notes/game.md`, "Drives"). Since then the car is backed round first and the game's own unsticking kept
  short (`start`, `calm`); what is left is the game's: the driver cuts corners (it changes its target within 20..40 m
  of a node), stops about 4 m short of a `stop` and stands there with a collision foreseen until the unsticking moves
  it on (ORDER_ENDED about 5 s later), and a car truly stuck (one spawned into a wall) is unstuck again and again
  without end (9 times in 2 minutes: `unstuck`; `retries` do not help it). The knocks on the posts of one street
  (1.0's whole city, x -1774, z 130..220, surface 19) were looked into briefly only: in the small city there is
  nothing on that curb line (rays along x -1773..-1777, no actors within 50 m); the whole city was not looked at.
  `camera.game` follows a car only: a person on foot (an NPC walking) has no camera of the game's to put on him.
  The same drive in both labs (2026-10-18, a taxi, 3.2 km across the city, `speed` 16.7) once went 18 to 20 m/s
  for 12 s through the tunnel east of Little Italy in 1.2 only, over its road's 13.3 and over `speed`, when the
  two games' worlds were in other phases (each its own freeride start); only the chase's way round an obstacle
  (TickDriver, `+0x208` 1, its limit 1000) drives faster than the road, and the watcher did not record the
  driver's fields then. Started from one save in both labs it went at most 13.9 m/s in both and was not seen
  again. Two drives from one save still part by up to 34 m: the driver's speed factor (`+0x1C8`, 0.65..1.0) is
  drawn anew every 5 s from the game's own random numbers, another in each process.

- **A game folder no ANSI code page spells** (a Cyrillic name on a 1252 system, a CJK one on a 1251 system): the
  game, the loader and the mods' own files work there (both labs, 2026-10-17), but **dxwrapper does not**: its
  `d3d8.dll` stub looks for `dxwrapper.dll` by an ANSI path, shows "Could not find DxWrapper.dll functions will be
  disabled!" and the game draws on plain Direct3D 8, where the loader's Direct3D 9 services (the graphics passes,
  the shaders on the game's drawing, the scene views) are not offered. Not the loader's code; a player whose folder
  is named in the system's own code page (Cyrillic on a Russian Windows) is not affected. Paths longer than
  MAX_PATH are not handled anywhere (nor by the game).
- **The frame's drawn items** (host/draw.cpp): 4096 for every mod together, first come first served: a mod that
  draws much can leave none to the mods after it (now told: the log, `draw.state` `dropped_last_frame`); no share
  per mod.
- **Trigger view** (mods/examples/debug_views, triggers): the scene is walked for areas every 3 s (3.6 ms that frame in Old
  Prison); people with a script (C_entity) are read only for the areas they test, not drawn; a detector's radii are
  every DETECTOR_INRANGE of its program, not the one it waits in; a use point in a frame's space was not met (its
  matrix is applied as the game applies it, not seen).
- **Restore points** (host/saves.cpp, `restore`): a point is the game's own save, so it holds what the game saves:
  what it does not (a sound playing, a particle in the air, the camera's smoothing, a mod's state it did not put at
  GAME_SAVING) is not put back; mods are told GAME_LOADED with slot 599. Made in a mission in play only (not in the
  main menu or the pause menu); a load waits for the pause menu to close. Saving in the middle of a cutscene, a car
  chase's scripted part or a race was not tried; neither were the extreme freeride and the racing. A point is of its
  build (1.2's will not load in 1.0) and is loaded into the profile selected. 1.0's slot 599 is known free only
  because its missions are 1.2's (its texts do not name the freerides' saves): a save found there stops the points.
- **Mafia10Fixes garage incidents** (2026-11-09 and 2026-11-10). The prior guard covers one vehicle-shadow
  receiver during save cleanup. A later live hang stayed in heap validation while closing an enemy shadow
  in the mission tick. The next day's dump records a separate failure in the loader's per-mod profiling
  after a garage blast. A later load crashed in `C_actor::ResetPlacement` under `C_game::Done`.
  Another blast was followed by a software shadow rasterizer crash. Comparison with intact geometry
  identified a rotation and flag write into the shadow's index array. The SDK pose writer now checks the
  frame's layout before writing. In three live garage replays the check rejected a non-frame pose target
  after the second blast and the game kept running. An owner replay then logged that rejection and
  crashed about 1.5 seconds later while rasterizing another shadow with an out-of-range vertex index.
  Both game builds now reject the affected shadow before rasterization and log the first rejection.
  The writer behind the later corruption and its relationship to the other crash signatures remain open.
- **Vehicle orientation through the bridge** (2026-11-11). `vehicle.body` documents `forward` and
  `up`, but its JSON handler consumes only `pos`, `velocity` and `turn`. The SDK body API has axes.
  A rollover fixture must verify the resulting native orientation. The bridge gap remains open.
- **Crash triage** (host/stack.cpp, host/crash.cpp, `crash_triage`): the stack is the sampler's walk and check
  (2026-10-21), not an unwind. A call through an object or a register loaded otherwise than from a fixed place (a
  vtable's) cannot be checked: kept, so a leftover of such a call stays when no checked frame above it takes it out.
  A call that goes back through the system into the game (a window procedure called by DispatchMessage) is not
  followed: the system's frames above the first frame of the game's are not scanned, and the game's frames past
  them are held and dropped unless a frame above leads to them. A tap on a function stands first in its hook chain:
  its callers' calls lead to the tap's thunk (not in a module) and stay unchecked. A frame's name by a PDB needs the
  PDB of the image that crashed (its GUID is matched against the dump's; without a dump it is trusted); the game's
  are named by the knowledge base (1.0's by its own names, its twins', else `FUN_<start>` by the bounds). The log's
  line and a mod's fault (`MOD_FAULTED`) carry the host's rough check (a direct call's target within 32 KiB below a
  frame kept), not MCP's. Not yet seen on a crash in the labs (offline only, the stand-in game: the labs were busy).
  A crash on a thread whose stack the filter cannot see (a stack overflow's guard page) has only the faulting
  address. The dump keeps the memory around the faulting thread's registers and three pointers deep (enough for the
  tester's traffic crash: the manager, its slots, each slot's car), not the heaps: an object reached only from another
  thread or a global (beyond the globals themselves) is missing unless MML_FULL_DUMP=1 was set before the game
  started. A dump that fails is written again without those ranges. A hang
  is not a crash: `where` stays the tool for it. A fault that kills the process without an exception (a fast fail)
  writes nothing.
- **The structures** (knowledge/structs, `inspect`): st0rm94's fields are carried to 1.2 only where the paired
  functions touch them (690 of 1329 stay 1.0's: the AI's, the police's and other classes whose functions were not
  paired, and fields only read through a pointer elsewhere); a carried field is the accesses' majority, not seen one
  by one (those of C_actor, C_human, C_car and C_Vehicle read the same in both labs). LS3D's classes (I3D_frame...)
  have no vtables in the table (their constructors are in LS3DF, not read) and their st0rm94 fields were carried
  through Game.exe's accesses only: `sector`, `mesh` on a model frame read values that are not pointers (seen in
  1.0, the build he reversed). C_Vehicle's 1.0 vtable was not found (its constructor has no paired twin); embedded
  C_Vehicle has no size. An object's class is told by its vtable only (an actor's kind is not used). The SDK's
  `vehInertiaA`, `vehInertiaB` are left out: 1.0's GetRVelMassJ reads the body's matrix pair there (vehMatrix's
  offsets) where 1.2's reads the pair after it (`knowledge/notes/vehicle_physics.md`). Found with `gaps`, not named:
  G_Camera `+0x08` held the player (1.2, in a car).
- **A mod's own files** (host/files.cpp): seen in the 1.2 lab with a menu's picture only; a model, a sound, an
  animation and a table of a mod's were not loaded in the game (they come through the same `dtaOpen`: about 720
  models, 240 sounds and 50 tables a freeride's load); in the 1.0 lab only the menu's picture was seen. A table the game reads only at its start, and which tables those are, was not listed.
  What opens files without rw_data is not answered: the Bink videos (binkw32 opens its own), the saves
  (`dtaOpenWrite`, not hooked). A name longer than 259 characters with the mod's folder is left out (rw_data copies
  names into MAX_PATH bytes). The build's `files\` copy and `deploy` add and replace files, never delete one that
  is gone from the source (clean `build/x86/out` or the game's copy by hand). The presaved textures are recognised
  by their names' form as LS3DF 1.2 builds them (read in its decompile); 1.0's LS3DF asked the same name for the
  menu's picture (its code not read).
- **The graphics bridge** (host/gfx.cpp): left of item 3 besides 3c: the sky's own sun (the scene's lights feed the
  sun and the ambient light since item 11a), antialiasing of our own (a mod with `"gfx": true` turns the game's multisampling off),
  the frame's depth as a Direct3D 11 depth buffer for libraries that test against one (mafia-ragdoll's
  `BuildSceneDsv`), the readback of a pixel's depth (its `Aim`). Plain Direct3D 8 (no wrapper) has no bridge. The
  passes run in the mission's world only, not in a menu's scene. At most 64 passes. Measured on one NVIDIA RTX 3070.
- **Scene views** (host/view.cpp): the lens flares kept out of a view and the sound listener detached while it
  draws are done as LS3D's code reads (QueueVisual, the scene's +0x284), not seen in the game: no flare was on screen
  in the freeride where the views were tried, and the sound was not listened to. A view is drawn only in the mission's
  world (not a menu's scene), on the game thread, before the frame (its passes get it at once). A pass run over a
  view (`gfx_pass_views`) costs a wait for each device more per view (a frame-sized mirror with `depth_pulse` in it:
  4.3 ms of CPU in the 1.0 lab): one wait for all the views of a frame is not done. The sky is told by its view
  matrix being the camera's backdrop view, bit for bit (it was, every drawing, in both labs). `MML_VIEW_OWN_SECTOR`
  (a camera in another room) was not tried. The first two or three reloads of `rear_mirror` added 2..13 handles each (taken to be
  Direct3D's own warming up: views made and taken back by mode changes added none); then 0.
- **Interaction** (host/interact.cpp, item 15): zones are spheres; the traffic's pedestrians (not C_humans) are not
  watched by them.
  A use-point is on foot only (the game's using objects are; nothing offers one in a car), its reach a horizontal
  circle with the game's own 1.5 m up or down; the menu's line is the label as it is (no icon, no hint of what
  comes). A label's text id stays for the game's life (one a distinct text: the same label gets the same id).
- **The HUD** (host/hud.cpp, item 16): **the radar was not seen with a mark**: the game draws its radar from the
  mission's radar map where the mission turns it on (the HUD's flag 0x80000), and none of the freerides tried does
  (setting the flag in `freeitaly` made DrawAll read a null: the loader never sets it); which missions show it was
  not looked for. The map has no target of its own: SETCOMPASS's SetPlayerNaviPoint (1.2 0x58F160) writes a global
  nothing reads, so the compass is the only target. Markers are drawn over the world, not hidden by walls; a marker
  on a frame gives the radar and the compass that frame's origin (its `pos` offset is for the screen only). A
  device lost and made again (alt-tab, a new resolution) was not tried with pictures (LS3D's own textures, the HUD's
  among them, come back by its texture manager).
- **A mod's state in the saves** (host/saves.cpp, item 17): ProfileDelete's hook was not run in a lab (it deletes
  a profile's saves: read in the code only). The saves were made in the tests by calling SaveGameSave from the
  bridge, not at the game's own save points: in 1.2 the save made so at the start of "Old Prison" loaded into a
  Game Over (the game's file shrank from 3733 to 1215 bytes; restored from a copy); the mod's state came back all
  the same. Found 2026-10-17 (block 9c): SaveGameSave's argument 0 keeps only the temporary actors (the scripts'
  AUTOSAVEGAME), which is what that save had; a whole save (1) of Old Prison's start loads in place and the mission
  goes on (`restore`). A save in the story is made by the scripts (SaveGameFromScript, which calls SaveGameSave): not tried.
- **Control** (host/control.cpp, input.cpp, item 14a): **actions of a mod's own in the game's controls menu**
  are not made: the menu's rows are fixed binding slots the profile saves (60 in 1.2); growing them means the
  bindings' vector, the held/pressed arrays and the profile's copy (`G_LoadSaveClass + 0x1F4`), not read yet. A mod
  binds its keys through its settings (`hotkey`, `key_down`) and captures them. **Seats and the using-objects of a
  mod's vehicle** are the game's car's (`actor_seat`). **The airplane** (`C_airplane`, block 8c) is flown by a mod
  but nobody rides it: it has no seats or using-objects; the player aboard would be a person standing in a moving
  vehicle as in the tram (C_human +0x98 its owner, his model in its frame, TestMoveCollInOwner), not tried with a
  plane. Given back to the game, a plane flying its route turns back to it from where it is (its AI steers to the
  route's point): read in AI_fly, not seen (the Extreme's plane stands idle until a script starts it, and
  `airplane_start` needs a route's number of the scene's web: not looked for). Its AI's own collision test (AI_fly's
  sphere test) is left out with its flight; the mod tests its way itself (`world_sweep`). In a replaced step the wheels are not run (their suspension and turning stay as they were) and the
  sectors are not relinked by the host (a car flown 60 m drew fine; far flights not tried). The player's lock is
  the scripts' (a mission's own lock and unlock act on the same flag).
- **Sound** (host/sound.cpp, item 13): **heard by no one yet**: every check was made on LS3D's and DirectSound's
  state (playing, the position moving, the buffer's frequency and volume), none by ear; the owner listens once
  (`engine_note`, `sound.play`). No panning of a 2D sound (I3D's ambient sounds have none; ISND_sound's SetPanning
  would need a sound of the ISND layer). The cone of a 3D sound is all round. LS3D's IShow leaks 3 handles a track
  played and stopped (the game's own music too: the same Stop, Close, Release as C_game::DestroyIShow). A mod's own
  `files\sounds\` file was not tried (the open goes through dtaOpen, as a texture's). The music's volume is set when
  it starts and with `music_set`: a change of the options' music volume while it plays is not followed.
- **Props** (host/props.cpp, items 12a, 6b): a model of a mod's own `files\models\` is opened by the same cache that
  `files.cpp` answers, but was not tried; a prop on a car's part (a wheel, a door) was not tried, only on the car's
  model. A prop in the world is linked into the room at its place on each `prop_place` with a position (6 stones a
  frame showed no cost in the labs; not measured with `profile`). **Animations**: one channel (LS3D's model has
  eight, blended by weight; the mission's list steps a model only while its channel 0 plays); a mod's own
  `files\anims\` file was not tried. **Physics**: the game's box from the model's bounds, nothing finer; a physical
  prop lies still, in the air too, until it is pushed or given a velocity: the taxi driven into one at about 4 m/s
  was stopped by it and did not move it; bullets and explosions were not tried on one; a person walking into one
  was not tried. Its friction (the scripts' 0.45) is not offered. A physical prop moved is made again a frame
  later, at rest (its velocity is not carried).
- **The weather** (host/effects.cpp, item 11d): the 16th parameter of LS3D's switch (a flag, bit 0x200) has no
  keyword in the scripts and is left out; `weather_reset` leaves `on` as it was (the scene's own reset). The rain's
  sound is not reached (whether the scene's weather plays one was not looked at).
- **The particles** (host/effects.cpp, item 11c): one hook at a time; a particle unlinked by one of LS3D's direct
  calls of SetParent (five in LS3DF, not through the vtable) has its end found only by a five seconds' silence (its
  frame may be reused before: `first` is then missed); a pinned particle (frame flag 0x80) is not told. The pooled
  effects were counted (thousands of moves in the city) but not looked at on the screen: which effects they are
  (fire, steam, leaves) was not told apart.
- **The exhaust and particles.def** (host/effects.cpp, item 11b): one exhaust hook at a time (the last mod's); a record
  changed after a mission's load shows from the next one (the emitters copied it); the emitters themselves (LS3D's
  I3D_emitor, their parameters) are not reached. `exhaust_fx` draws its puffs as 2D squares over the frame (no depth
  test): a smoke mod draws in the 3D world (the render events, the graphics bridge).
- **The scene's lights** (host/lights.cpp, item 11a): found once a mission (13 ms in the 1.2 lab: not repeated),
  so lights made later (a car's lamps: 39 to 44 lights between two launches of the same freeride) need
  `lights.list {"rescan": true}`; the list holds frames that LS3D may free (each read guarded, each change checks the
  vtable). The sky's own sun (its quad in the backdrop, mafia-ragdoll's `FindSkySun`) is not read: `scene_sun` is
  the directional light's direction. Not done of item 11: particle emitters, the car exhaust (0x4DEE90),
  `tables\particles.def`, the weather's parameters.
- **The game's state** (host/state.cpp, item 10a): the money is the freeride's only (the story keeps none); health
  written does not pass the game's hit (no wound, no sound), and a death is not written. Not done of item 10: the
  game's statistics, the profile's progress (chapters, the freeride's unlocks), a mod's own items in the items'
  table. (A mission's objectives and outcome were dropped: the story is linear, see "The order of work".)
- **Questions to the world** (host/collide.cpp, item 8a): the static mask is 0 (every primitive the game does not
  always pass, 0x20): the bits the bullets pass besides (0x200000 half the time, 0x400000) are not named. The water
  (world_water) is the collision's faces of surfaces 31 and 44: shallow water (44) was not met in a test, and the
  river has no bed in the collision (a mod's own depth is its to choose). A
  traffic pedestrian's objects are owned by the pedestrian system (`actor` is it, not a person), and `world_near`
  lists actors only.
- **Shaders on the game's own drawing** (host/shaders.cpp, blocks 7a, 7b): only under a Direct3D 9 wrapper (plain
  Direct3D 8: no service); shader model 3 is assumed by the contract (ps_2_0 sees 32 of its 76 registers). Only
  what LS3D draws face group by face group (objects, people, lightmapped objects, billboards) is offered: the sky's
  backdrop, particles, the HUD and the menus are drawn otherwise. The draws carry no normals (a face's normal from
  derivatives is flat); the meshes' own normals (block 6d's buffers) are not handed to the shaders. The texture
  stages' arguments are taken as the game sets them (texture, then what came before): another argument (the texture
  factor's colour, the specular) is not followed by `mml_FixedStage`. Compared on one view of the freeride's start in
  each lab (the city by day); the night, the rain, the countryside, the interiors and a mission were not compared;
  the scene views (mirrors) take rules too but were not looked at. The constants are read from the device at each
  draw a rule takes (Get* calls: on a pure device they would fail; dxwrapper's is not pure). The cost was not
  measured above the game's 62.5 frames a second.
- **The x87 around the mods' code** (host/fpu.cpp): a mod's detour on a game function (`hook`) is called by the game
  and runs with the game's 24-bit word (it sets 53 bits itself when it needs doubles: MODDING "Doubles on the game
  thread"); a game function a mod calls from its callbacks runs with the mod's 53 bits (the game's x87 maths a little
  more precise there: nothing seen to change). The loader's own code outside the mods' calls and its pages (its
  hooks, the bridge's methods) keeps the game's word.
- **The sun's shadow and the game's lights** (host/shadows.cpp, block 7c): since 2026-10-30 the default is LS3D's
  actual posed drawing, with alpha-tested textures and all railway parts. Shadow-only box visibility planes,
  occlusion disabled and distance LOD corrected solve the old missing-caster camera problem in both builds.
  No 0.25 s mesh scan drives this path; that limitation remains only in diagnostic/fallback `casters: "meshes"`.
  The main pass's depth-write state is explicitly restored (LS3D's cached reset omits it); real-game regressions
  check opaque zwrite after repeated on/off transitions in both builds. One map of a fixed extent around the camera
  (no cascades: past it, lit); only streamed scene geometry is available, fractional glass transmission is not
  modeled, PCSS softness is bounded to 32 texels. Interior portal visibility has not been exhaustively tested.
  The scene views (mirrors) sample the frame's map
  (drawn around the game camera, not the view's eye); not looked at in a view. The lights a draw gets are the eight
  nearest its visual's bounding sphere's centre among those reaching it: a long piece (a street) may get far lamps
  before a near one. Seen in the city's freerides only (day and night), not in the rain, the countryside, the
  interiors or a mission. **The headlights' cone on the street** the game draws at night is not one of the face
  groups LS3D draws (the night's survey has every face group at pass 0, no second pass), so no rule takes it: what
  draws it was not found (left for later).
- **The sun's shafts** (mods/examples/sun_shafts): no rays past `distance` (the map's extent; the haze beyond is
  even); the rays now follow the alpha-tested tree shadows (2026-10-30); single scattering only; translucent things
  (glass) get the haze of what is behind them. Looked at in the city by day in both labs; the countryside's sun was
  found once its lights were read (the first query, before the scene's lights were scanned, had none).
- **The tuning panel** (host/panel.cpp): sliders, check boxes, selectors and keys (no colour or text fields: a
  `tint` is set with `config.set`); a mod's key is chosen on its page in Options > Mods, not in the game's own
  Controls screen (optionsc1: its rows are `vidc` controls on the game's 60 binding slots, whose arrays and the
  profile's fixed 0x2D0-byte copy would have to grow for a mod's: left, the profiles untouched); a key, not a mouse
  button or a joystick's; the slider's arrows step as the game's own do (a click held repeats); the list of
  mods is made when it opens (a mod loaded while it is open is there at its next opening); the Options reached from
  the main menu were not looked at.
- **The meshes the game draws** (host/meshes.cpp, block 6d): the finest LOD only; plain and lightmapped objects
  only (billboards, particles, skinned people, morphs, mirrors are left out); a piece is told by its bounding sphere
  touching a box (a long piece may hold far triangles). Frames LS3D frees during a mission are not followed (each
  read is guarded; the next walk forgets them). A mesh whose vertices were changed by the game after it was read (a
  car's dents for `actor_meshes`: read once a mesh) is read again only when its LOD's vertex count or start
  changes. No mover events: `version` and `moving` are read by the mod. The scene's numbers (about 100 pieces in
  140 m at the freeride's start) were not compared with what the screen shows.
- **The game's files and models** (host/models.cpp, block 6c): the archives' keys are the game's table's, written in
  the host (not read from the game): an archive the game gets with other keys (a mod's own .dta) is not listed. The
  game's folder's own files are listed only under the folders the archives hold. A frame of the mission's scene has
  no file (the scene's `.4ds` is not named for it). The .4ds versions 27 and 58 (three files) are not read; a
  skinned mesh's weights, a morph's targets, a sector's and an occluder's geometry, lights and the mirror's are
  skipped. The 1.0 lab holds another project's `scripts\MafiaRagdolls.asi` (Ultimate ASI Loader loads it beside the
  loader): it hooks LS3D's model loading; what else it changes in 1.0's tests was not looked at.
- **The camera** (host/view.cpp, item 9a): only the drawing is the mod's: the game's camera logic (its spring
  behind the player, its distance, its collision with walls, the car's cameras), the player's aim and crosshair (it
  stays in the screen's middle, now pointing where the game's camera looks) and the sound's listener are the game's.
  The game's own camera (block 8a, host/gamecam.cpp): its modes and its field of view are a mod's now; its distance
  behind the player on foot is not: G_Camera +0x24 (5.0, st0rm94's "camera distance") is not read for it (12 written,
  the camera stayed where it was: measured in 1.0), and where the on-foot and the cars' distances come from was not
  found (G_Camera::Tick's and WantPos' constants are the leads). An aim from a camera other than the game's (the
  view decoupled from the aim, a VR head) is not done. Drawn only in the mission's world, not a menu's scene.
- **Statistics** (host/stats.cpp): "cars stolen" is not counted: the game keeps no such count, and its theft's own
  path (the police's C_shvestky::CarSteal, a driver thrown out: Do_ThrowCocotFromCar) was not reached in a test (the
  player only opened a spawned car's door); `cars_driven` counts every car he gets into. Only the player's deeds are
  counted. The old ten-second host persistence is removed as of 2026-11-15. Collection is opt-in and in memory;
  consumers must persist their own counters with save_put. Legacy host records remain readable. The
  freeride level word's values (3 in both labs' profiles) are not decoded beyond "3 and up: the freeride's settings
  count"; the garages of both test profiles were empty.
- **A mod's own items** (host/items.cpp): a save holding a mod's item was not loaded in a test (the ids are kept for
  it); a model of a mod's own `files\models\` was not tried (the game opens the item's model by its name, as files.cpp
  answers). The game's first item array is left allocated (6.5 KB: a pointer to one of its records may be kept). An
  item made like a firearm was not tried (its sounds, its HUD and the gun shop may index by id). At most about 60
  items (the game's text ids after 3300 + id).
- **What happens** (host/happen.cpp): the killer of `HUMAN_DIED` is the last attacker of `HUMAN_HIT` in 3 s (seen
  2026-10-16 in both labs: the player's Thompson killing a spawned Paulie, aimed by `world.ray` from the camera); a
  death the game queues with no hit (a script's) has none. `SHOT`'s direction is not a unit vector (its length is the weapon's reach). Deaths and vehicles come from
  the people the loader knows (C_human), a frame late at most. `CAR_CRASH`'s 1 m/s is a compromise against a car
  pressed on a wall (a contact every frame); several contacts of one blow come as several events in the same frame.
  `BULLET_HIT` is not told for a glass the bullet breaks on the way (the tick's own path, not looked into) nor for
  the traffic pedestrians (PEDESTRIAN_HIT); it finds the bullet's record by its place, and a bullet a mod hooked
  collRayTest around before the loader (outermost) would not be seen. A jump is the game's animation (state 4), not
  a fall: only a fall (state 3) gives `HUMAN_FELL`. Items are counted by id: one item swapped for another of the
  same id in the same frame is no change; the rounds spent are not told. The game's own pickup function (inside the
  "itempickup" menu, vtable 0x625920) is not hooked: a pickup is seen as its inventory's change.
- **Animations, getting up** (host/anims.cpp, item 6b): an animation human_anim_play starts is in the animations
  machine, not in the person's +0x70 (which stays his own life's: `human_anim_state`'s `playing`); his state turns 4
  only for an animation with a track (.tck) of its own. A mod's own animation file in `files\anims\` was not tried
  (the game opens it by name as it opens its own). Getting up was tried on people posed by the bridge, not on a body
  the game itself knocked down (its own queue then plays: the mod's call replaces it). Traffic pedestrians cannot be
  handed a get-up (done 2026-10-21, item 32d: human_get_up takes an element), and they are not
  listed (only their hits are told). `world.ray` with MML_WORLD_MOVING did not hit a walking pedestrian's box that
  `world.shapes` showed (not looked into).
- **People** (host/humans.cpp): a freeride lists 36 people besides the player with the model name `road_bl_E` at
  the origin (both builds): the traffic system's pool, not placed yet, whose actor + 0x68 is not a person's model
  (no skeleton). Traffic pedestrians walking the streets were not checked against the list. A pose is drawn only:
  the game's logic, collision and aim keep the animation's. Animations played by a mod, getting up and 1.0's fields
  are 6's other blocks.
- **Measuring the frame** (host/prof.cpp): the passes' GPU times are in `gfx.state`, not in `prof.state`; a mod's
  own hooks (its detours inside the game's functions) count as the game's time (the sampler shows them under the
  mod's DLL). A scene view with passes in it waits for both devices once more each (in the 1.2 lab about 4 % of the
  game thread with `river_water`): one wait for all of a frame's views is not done. MCP's `profile` names 1.0's
  Game.exe through its 1.2 twins; 1.0's LS3DF has no names (the knowledge base for 1.0, Later).
- **The game's own geometry** (host/geom.cpp): the meshes LS3D draws face group by face group (objects, lit
  objects, morphs, single meshes, billboards) are covered; what it draws otherwise (particles, the sky's backdrop,
  landscape patches, lens flares, the 2D) is not. A capture holds what the frame drew (a far or culled group is
  not in it). Hidden by texture name only (not by frame name or position). The river was the only replacement seen;
  replacing a texture's picture is the files' way (item 2).
- **The 2D pass for mods** (host/gfx.cpp): the game's additive 2D (if any) comes back blended, not added, when it
  is put back over the frame (`take`); the menus' cursor is the screen's; the last frame's is what the passes get.
- **`game_launch` in front**: once (2026-10-15, the 1.0 lab, `background` by default) it answered `"in_front": true`;
  whether the window was clicked was not known. Watched for.
- **`menu.click` in 1.0** once did not close the freeride screen (its "Retour", clicked right after the screen was
  opened and a screenshot taken); clicked again later it did. Seen once, the cause not found (the screen's opening
  not finished?).
- **`menu.state`** did not list the pause menu's "Exit Game?" confirmation (seen 2026-10-15: it was on screen, the
  reply showed only the game menu under it); Enter answered it. Not looked into.

- **fps_unlock** (mods/examples/fps_unlock): the main menu's camera, a person's step at curbs and LS3D's small
  rotations are fixed. The rotation fix was measured on the player's taxi on flat ground in 1.2 (the stop, slow
  steering, acceleration) and in 1.0 (the stop; 1.0's lab reaches 185 fps only); handling at speed, crashes and
  braking from speed were not compared, nor traffic. LS3D's `S_matrix::SetRot3` / `SetRot` drop small rotations
  the same way (about 90 callers, not read, not fixed). The other users of `RotationMatrix` that turn by a step's angle (the airplane, `C_PhThing`, bottles, the
  traffic's pedestrians and trams) were not watched. A car's wheel-spin fields change differently in one 16 ms step
  than in four of 4 ms (`vehicle_physics.md`: oscillation or a per-call integration, not known). The step at curbs is
  fixed at its cause (the sweep's lengths made once a call); running up a flight of stairs is still about 7 % faster
  above 62.5 fps, fixed or not (another cause, not found), and a person stands 8 mm nearer a wall. The other systems that may do once a frame what they should do by the
  time are leads from a scan of the decompile (`knowledge/notes/game.md`, "The frame rate"), not checked in the
  game. Frames of 0 ms (above 1000 fps) reach every system (532 a second in 1.2's main menu at 1520 fps). The step's
  fix was measured on the player only (other people use the same sweep: not watched); a sweep after a frame of 16 ms
  or more is the game's own (below 62.5 fps the game's own behaviour stays).

- **A mod's unload** (host/lifecycle.cpp): a thread is found in a load's code by its EIP, the chain of saved EBPs and
  where it began; a thread inside a library compiled to use EBP as a plain register, between it and the mod's frame,
  is not seen (its DLL is freed, as before 2026-10-14). Only the top level of a mod's folder is copied (`*.dll`); a
  library a mod loads later by a bare name is not searched in its load's folder (load by the full path). Objects of
  the game that point into a mod's code (a callback it gave the game without the loader) are not found. The
  `since_load` numbers are the whole process's over the load's life: the game's own changes are in them.

- **A heavy mod's build** (CMakeLists.txt, tools/deps.py, mods/examples/boxes): only Jolt is pinned for mods (PhysX
  2.8.4, OpenVR and the like when a mod needs them). The first configure needs the network (a library already in
  `third_party/_deps` is not fetched again). Jolt is built as a part of the loader's build in its configuration
  (RelWithDebInfo: CMake's `/O2 /Ob1`, not Jolt's own Release flags); its unit tests are not built here (577 pass on
  the same source and options in mafia-ragdoll's Release build); the x86-debug preset was not built. A shader's
  `#include` of a file outside its own folder does not compile it again when that file changes (only `.hlsli` beside
  it are watched). A mod's own Direct3D 11 device is on the default adapter, not looked up as the game's (two GPUs:
  not tried); measured on one NVIDIA RTX 3070 and WARP (the stand-in game), not on AMD or Intel. `boxes` needs no
  game address; in the 1.0 lab it drew and reloaded 10 times (2026-10-15).

- **The script machine** (docs/SCRIPTS.md): programs step only in the mission's tick (not in the menus, not while
  paused). Of the ~390 commands a handful were run (`let`, `if`, `goto`, `wait`, `findactor`, `findnearactor`,
  `getactiveplayer`, `getactorframe`, `frm_setpos`, `actor_setpos`, `actor_duplicate`, `car_repair`,
  `human_addweapon`, `weather_setparam`, `setcitytrafficvisible`, `explosion`, `getgametime`); the others behave as
  the game makes them, untried. `call`, `callsubroutine` and the event registrations reach other programs: untested
  with one of the loader's (a program ends at `end`, an event to it may come after it is freed). The game's
  argument parsing is lenient (a bad number is 0): only an unknown command or unparsable arguments fail the
  compile. A program's `dim_*` larger than the loader's 256 / 64 / 64 makes new, zeroed registers. A command that
  faults stops its program; the game's state the command had changed by then is left as it is.

- **The world** (host/world.cpp): only cars (type 4) and people (27, the NPC kind, with no script and no AI order:
  they stand) are made; dogs, boxes and other actor kinds are not offered. A person's model is checked for the
  bones the shot code reads; any other model the game opens is taken for a car without a check of its own (a car's
  `Init` refused nothing seen so far). People's models are not listed (they are files: `call humans` shows those in
  use). Spawned actors are kept out of saved games (as the cheat car); whether a saved game made with one around
  loads cleanly was not tried. `teleport` moves a person in a tram in the tram's space (frm_setpos). `world.remove`
  takes out only what `world.spawn` and mods made, and nothing a person sits in or that sits in a car.
  `ScriptExec` cannot run a command that waits for frames (an error names its line). Mods' world functions were
  run in the 1.2 lab through the telemetry example (actor_spawn, actor_remove) and in the offline harness (every one
  refused with no game); `actor_teleport`, `actor_seat`, `give_item` from a mod only there (they are the bridge's
  `world.*`, which ran in both labs).

- **The start**: without `profile` the profile menu waits for the player. The freeride's densities count only for a
  profile that has opened the freeride's settings (the log warns). A freeride kind the profile has not opened is
  started all the same (start.state notes it). `"load"` takes a save the profile has (no save file, no chapter):
  playing on from it writes the profile's checkpoint saves as the game does. `"new"` and `"extreme"` were not run
  in the lab (the main menu's commands, read in its handler); `"new"` plays the intro mission first, and the
  launch waits for a player until `wait_s`. On 1.0 a step's command is the screen's next tick's answer, so the start
  is a frame longer a step (3.0 s from the launch to the freeride in the 1.0 lab). Racing and the tutorial are not
  offered.
- **The texts' code page** is the language's (Czech, Polish, Hungarian, Slovak 1250; Russian 1251; the rest
  1252): only English and French were seen; another language's code page is a guess.
- **Input**: the menus' mouse is driven only while a menu is open (outside one, the mouse is the player's
  aim: use `turn` and `Aim X`).
  `turn` is exact on foot only: the car's and the free look's cameras have their own code, and `Aim Y`'s scale is
  not measured (down is positive). The driving actions' names come from the code that reads them (0x5917F0), not
  from the menu's rows; slot 32 is read by nothing found. A hold is counted in the controls' updates: the game's
  loop and the menus' loops, not the loading screens.
- **Screenshots on plain Direct3D 8 with a multisampled back buffer** (the 1.0 lab before 2026-10-14): the screen
  is copied, so only while the game's window is the one in front (else refused: once it copied another program's
  window over the game); antialiasing off or a Direct3D 9 wrapper (both labs have dxwrapper now) gives the game's
  own frame.
- **The game in the background**: the loader keeps the game from activating its own window for the whole run (a
  click on it activates it; the game's own later calls to come in front, after an Alt+Tab, are answered without
  effect too). Whether LS3D or the sound play the same with the window inactive for long runs was not looked at;
  the game drew, ticked and took input in the tests. `tools/start.py` (the owner's start, to play) is not in the
  background.
- **Screenshots** need the game to present frames (not while it loads or is minimised). On plain Direct3D 8 a
  multisampled back buffer cannot be read (the lab runs through dxwrapper's Direct3D 9, where it is resolved).
  Every shot goes through a raw file on disk (5 MB at 1280x960; the MCP server deletes it).
- **Basic 2D primitives for mods**: nothing is drawn while the game loads or plays its native videos without
  the ordinary 2D callback. draw_text uses the game's three fonts and its encoding, about 100 characters a call;
  draw_rect/draw_line have no general clip/rotation API. Pictures are available separately through draw.picture/
  HUD SDK helpers; graphics passes and world meshes have their own contracts. The basic overlay is drawn over
  the HUD and menus. A cutscene's black bars are not known to it. Under plain
  Direct3D 8 it is the same code (the game's own drawing), but it was only run under the lab's dxwrapper.
- **Keys for mods**: the mouse (buttons, axes) is not given by itself, only through the game's actions. The keys
  were tested with injected ones (agents never touch the owner's keyboard): a real key goes through the same
  buffer, but nobody pressed one in the tests. `key_pressed` asked from both `FRAME` and `MISSION_TICK` sees one
  press twice. Hotkeys also fire in the menus.
- **The car**: `Car::Damage` is the engine's health only (the body's dents are not a number). `CarStateLoad` puts a
  state back into the same car or the same model (repairing it first: a car_repair sets it on its wheels where it
  is before the state moves it); it was tried on the player's taxi and spawned cars, in 1.2 only since dents count
  (1.0's `carRepair` checked against its files), not on traffic or racing cars, and a state is not kept across missions. `LastCar` is the HUD's pointer: whether
  the game clears it when that car is destroyed was not looked at (read it through `mem_read`, as `call car` does).
  TrackMafia's ghost-car pointer and its recipe of copying the car's memory are not offered (see
  `knowledge/notes/game.md`, "Cars").
- **The mission's events**: a pause is told only when a menu stops the world (cutscenes and the map are not
  events); `MISSION_LOADED` is the first tick, not a flag of the game's.
- **Other projects' names** (`external.csv`): 2726 of st0rm94's 5098 1.0 functions are paired with 1.2's; the
  rest differ too much or are too small to tell apart. A name from another project names what that project
  understood; 3 of 889 checked differ in class from the decompile's. MafiaOnline's contract rows count only where
  their bytes are ours. Field layouts (st0rm94's are 1.0's) are not imported: read in place.
- **Settings**: no schema (a mod checks its own values).
- **The game's menus on 1.0** (`docs/VERSIONS.md`): 1.2's kinds asked for are 1.0's that do the same, not the
  same: a switch (`bslb`) is a drop-down like the selector (`cmbs`); a button's colour (`MML_MENU_BUTTON_*`) and a
  row's (`MML_MENU_ITEM_RED`) are not 1.0's (its buttons and rows are drawn black, grey when disabled); a text's
  font and colour are its record's (`MML_MENU_FONT_*`, `MML_MENU_TEXT_*` translated); a text field takes 31
  characters. A change that sends no id (a check box, a selection) is told to the page's mod when its tick sees the
  value changed. A number (`iten`) steps by the loader as the game's own screens do it (+1 on its id). The racing
  and multiplayer screens' names are st0rm94's, not 1.2's (not compared). A screen rebuilt in place (its
  OnExchange: a language or resolution change) loses the mods' items until it is made again. Items in screens other
  than the pause and main menus, and pictures (`rctf`), were made but not looked at on the screen.
- **The game's menus, extended**: the pause menu and the main menu were extended in the lab (both builds); items in
  other menus (and in a scrolled list such as the load menu's) were not tried. The kinds `edin`, `sldi`, `rari`,
  `list`, `lstc`, `vscr`, `comb`, `cmbw`, `grid`, `vidc`, `mtxt`, `htxt`, `ntxt`, `stxb`, `tinp` are made from a
  description but their data and values are not offered (`menu.def` shows where the game uses them). Containers do
  not nest (the game's "end" returns to the page's window). Whether the engine reads a picture's file again
  after it changed on disk (or keeps the texture it made) was not looked at. The wheel does not scroll the game's lists
  (the game gives it to the focused control). `input.text` types the US layout's characters only. Texts are interned and never freed (a mod that sets texts every frame grows the
  set). One page a mod at a time; a page closed by Esc lives until the game deletes it, so a `menu_open` in the
  same frame as the close is refused. An item copies its neighbour's text id: a language change re-reading texts
  by id was not looked at.
- **Spawned model ownership** (resolved December 21). Explicit removal releases the scene reference returned
  by GameDone. Both retail builds and both native ports now verify destruction of the final model frame.
- **1.0's bullets, getting up and trams** (`game_build.h`'s mafia-ragdoll fields): filled for 1.0 on 2026-10-16
  (the twins of 1.2's functions, checked by check_builds.py), not yet run in a 1.0 game by the loader (item 32 runs
  them); mafia-ragdoll's own copy of the table still has zeros there.
- **`menu.command` sends any integer**: a command the active menu does not expect may do anything that menu's
  handler does with it. Read the handler first (`menu.state` names it; `kb_function`).
- **The profile list exists only while the profile menu is open** (the game releases it when the menu closes):
  `menu.state` lists the profiles only then.
- **The intro videos of missions are not skipped** (only the three logos before the profile menu).
- **Knowledge base names**: a few names imported from the decompile keep calling-convention marks from its
  signatures (`GM_Menu::ExecuteMenu@<eax>`); names of ours for menus (`GM_MainMenu::OnCommand`...) are ours, not the
  game's. LS3DF.dll has few names (64 of 1599).
- **`game_build.h` has diverged from mafia-ragdoll's copy** (the start's, the menus', the world's and 1.0's
  fields): the original standalone game's table and this loader's table have separate ownership. The loader
  port is a different repository; changing either sibling still requires the owner's authorized scope.
  An address found in one is checked in the other build before use; do not copy unrelated local edits wholesale.
- **`tap`**: at most 16 taps, 8 stack arguments, 4 snapshots of up to 64 bytes each; a function whose first bytes
  MinHook cannot relocate cannot be tapped.
- **The exit index-owner crash** (`knowledge/notes/game.md`): later reproduced in a loader tester's 1.2 copy.
  Final driver cleanup now guards stale owner clearing in that build. The source of the stale lifetime is still
  unresolved; this guard is not a claim that every exit failure has the same cause.
- **32-bit address space**: the game and every mod share 4 GB (2 GB without the large-address flag); hot reloads
  leak a little address space each (seen in mafia-ragdoll: restart after very many).
