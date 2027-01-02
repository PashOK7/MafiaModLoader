# Current project status

The [x64 source guide](HF1_QUICKSTART.md) covers the exact Windows Hf1
download and installed image hashes, local builds, staging and first launch.
The native examples are [LoadRemover](../mods/examples/load_remover/README.md)
and [FPS Unlock](../mods/examples/fps_unlock/x64.md). Both use the shared
SDK. The current [retail release](https://github.com/PashOK7/MafiaModLoader/releases/tag/v0.1)
is unchanged.

## Local x64 ASI and Upscaler update on January 1, 2027

The [optional x64 ASI](X64_STARTUP_PLAN.md) starts from all three tested
Mafia 2027 launchers. Hf1's inner game requires its menu argument. MML
still uses private DXVK. The [package guide](../tools/pack/README-MML-x64-ASI.txt)
distinguishes a new installation from a December 25 portable update.
Use the core-only update with the existing CMD if either WinMM filename
is taken. Keep the retail ASI and retail mod folders. This local build
has no new GitHub release.

Upscaler binary 0.3.3 reports the active graphics adapter and actual
provider. On a non-NVIDIA device a saved DLSS choice selects FSR when
available. Explicit `fsr_version` choices use only providers listed for
the device. The default remains automatic. Retail 1.0, retail 1.2,
Mafia-RE x86 and Hf1 x64 passed the real-GPU Quality, DLAA, switch,
reload and release checks on an RTX 3070. A new shutdown guard handles
window close during scene loading. The x64 host permits SDK hooks at
typed adapter entries, including all nine addresses that generated
duplicate-hook warnings in the four January logs.

The [remaining checks](ROADMAP.md#known-gaps) include a matching Radeon
system, the original 26 mods and native DLSS Frame Generation. The exact
cause of those reports is still unconfirmed. See the [January evidence](JOURNAL.md#2027-01-01-heavy-free-ride-and-window-close).

## Engine discovery and driver controls on December 23

[Automatic discovery](DISCOVERY.md) passed both retail games and all three
[Mafia 2027 variants](MAFIA_RE_X64.md#mafia-2027-archive-comparison) in an
isolated x64 installation. The same catalogue resolves 842 locations on
Hf1, Standard, Mods and Deluxe7. The two modified games move 648 adapter
locations each. Checks include a menu start, save 490, Win32 and native
SDK clients, collision, drawing, sound and a save dialog with cancellation.

The [driver transmission SDK](GEARBOX.md) exposes direct selection, held
neutral, manual and automatic modes, analog clutch input and a per-input
callback. The mod reads the device. Both retail games, the Win32 source
port and the x64 adapter passed the same driving sequence. The tests trace
both selected and engaged gears, including a direct shift from 4 to 2.

With the three gearbox calls and `save_dir`, x64 supplies 333 functions,
its Win32 worker supplies 309 and both retail games supply 326. Use
`sdk.capabilities` to check a running process and the [journal](JOURNAL.md)
for test conditions. This source update has no separate release.

The retail harness passed 585 checks and the MCP smoke test passed 80.
Both retail games passed 45 live checks each plus the transmission test.
The two Mafia-RE labs passed 37 paired scenarios across multiple runs,
including four campaign saves and a Free Ride restore. The NPC attack
check needed repeats on Win32. See [known gaps](ROADMAP.md#known-gaps).
On Hf1, six paired comparisons of prepared save 490 gave medians of
98.5 and 93.5 ms from menu selection to first controlled submission.
The ranges overlap. These measurements do not include model preparation.

## Earlier validation

On December 22 [automatic Win32 mod loading on x64](COMPAT32.md)
passed the first installed Hf1 C, C++ and Rust checks. The native
Hf1 and Win32 SDK sets are reported separately by `sdk.capabilities`.
The engine hosts now share file enumeration, LS3D skin reading,
frame statistics, scene weather, particles, car exhaust, physical props,
dropped weapons, road seats, car entry, transport shots, dog AI and
damage, additional wheel support, body collision ownership, projectile
providers, capsule hits and one owned CPU job per mod.
Both native hosts and Win32 DLLs on Hf1 passed the
effects, basic body provider, grip callback, weapon throw, restore,
pickup, physical seat transfer, animated entry, taxi shot, dog lifecycle
and stationary vehicle usability checks. They also passed the
dead-body grid, static and moving bullet events, provider exclusions,
single-use impacts and mod-defined capsule checks.
Hf1 has native AMD64 mid-function hooks and sniper optics, including
the retail Sniper Lens DLL through the compatibility worker. Both clients
passed controller state, mute ownership and native city residency checks.
The lab lacks wheel bindings for a physical feedback test.
Both clients also passed texture prefetch and audit. The x64 host prepared
native geometry outside the camera and reported unstreamed regions.
Both clients applied custom skin weights, matched the engine pose and
returned from GPU skinning to native CPU rendering on reload.
The shared [pose readiness check](../knowledge/notes/skinning.md#gpu-pose-readiness-on-both-hosts)
keeps the CPU copy and lighting paths available when the vertex read
fails. A repeat on Hf1 and both retail versions matched 778 vertices
within 2.4e-7 m.
Both clients also took over a native physics actor, returned it to
Mafia, constrained player movement and received real ejected cases,
a magazine and impact sounds. That Hf1 host supplied all 329 public
SDK entries and all 43 event types. The Win32 worker supplied 305
entries. The [coverage table](COMPAT32.md#coverage) identifies the 24
process-local calls. Coverage alone cannot guarantee a mod's behavior.
The original Ragdoll 0.1.74 DLL refuses the Hf1 game ID. The loader
reports the DLL's own explanation and removes the failed generation.
The paired [vertex-buffer diagnostic](../knowledge/notes/vb_selftest.md)
now verifies offscreen draws, an explicit GPU completion event and
readback. Both engine labs passed seven tests each. Both retail games
passed the same GPU check. The 578 offline checks, 80 MCP checks and
20 staging tests passed. All 36 paired cases passed across two runs
after one missed shot, and 17 Hf1 scenarios passed with Win32 DLLs.
The full retail run had failures. Retests with matching mods and settings
covered the physics, cursor and shadow cases. Legacy water assertions
and the 5 km shadow density limit remain [open](ROADMAP.md#known-gaps).
See [the journal](JOURNAL.md) for measurements.

The December 22 local builds correct static sphere and pole geometry in
`world.shapes` and the shared SDK query. Both retail games and both
engine labs returned the two slot 490 metal spheres at their true levels
with a 0.136 m radius. The two ports also agreed on all 1,142 shapes in
the paired city scene. Shot handling is unchanged. The [armory
tests](../knowledge/notes/hf1_scene_findings.md) show how the separate
moving and static volumes affect the shots. The retail host also loaded
in Mafia10Fixes under the current user's privileges.

The [Mafia-RE integration](MAFIA_RE_X64.md) has two experimental live labs
as of December 21. Retail 1.0 and 1.2 remain the supported games. The separate
Win32 callback build and the Hf1 x64 adapter have stand-in coverage for
mod load and reload, presentation, missions, scene access, HUD drawing,
file replacements, hotkeys, action and key capture, timed input, sidecar
communication, scene events, projection, device state, resets, actor motion
and proximity queries. Both fixtures run world_marker, puppet and orbit_cam.
Inventory editing and the retail state transition events have two-width tests.
They exercise held poses, frame operations, device recovery, a camera selected
by priority, and restoration of the original camera after a lens failure.
Use `MML_HAS` or Rust's `host_has!` to check individual SDK functions.
Both native hosts reached 00menu, reloaded native C and Rust DLLs and
loaded eight example mods including the separate 64-bit sidecar. The Hf1
viewport now renders the menu and the city. Both labs reached freeitaly,
exited the taxi and fired the Thompson. Three corrected Hf1 path writes
survived repeated police pursuit, death, arrest and Retry. Both native
labs round-tripped $317 and a mod value through a restore point without
changing slot 570. Hf1 also passed F6/F9. Both games reached Retry after
the Win32 device wait change and started a named save in the background.
Converting Hf1's two pointer-bearing AI records on read reduced Old Prison
loading from over 44 seconds to 1.51 seconds on the same x64 lab.
Both native labs opened Load Game by clicking a real control through MCP.
Hf1 also loaded the retail Railway Crossing save after recognizing the
inventory record width. Its own native Free Ride restore used the 24-byte
item layout without conversion. This checks one direction of save import.
The paired Free Ride test confirmed matching Tommy and taxi model
metadata, matching sun and ambient lighting, Dusk restoration and
native timer and zone events in both builds. Paired-06 compared 1,313
visible taxi triangles in Hoboken, found 2,174 nearby scenery triangles
in each port and checked final frame release on exit. Paired-07 checked
the native collision probes, 1,141 identical static shapes, 47 materials,
water, a round trip through the car filter and Probe reload. Paired-10 added
prop ownership, attachment and animation, 2D and 3D sound, archived music
and cooperative decoder shutdown on both builds. Paired-12 compared
car physics, four wheel contacts and Engine Note. Paired-13 tested
player locking, a resting taxi, Hover and handover to the native step.
Paired-14 exercised native pictures, text, markers, HUD suppression
and compass restoration. Paired-15 checked wheel forces, slip, contacts
and crash filtering. Paired-16 checked the mission interpreter, error
reporting, script callbacks and debug_text. Paired-18 checked spawn,
removal, frame lifetimes and seat protection. Paired-20 checked both
city variants' road and web queries. Paired-21 passed 27 order checks
in each port. Paired-22 exercised native Action choices. Both ports
support native camera control and Developer Tools. The earlier private
DXVK checkpoint reported 250/322 calls on Hf1, 251 on Win32 and
38/43 events. See the [current Hf1 counts](COMPAT32.md#coverage).
Shader overrides, normals, shadow maps and the sun shafts example
passed both ports and both retail labs.
Mission load acceleration is active by default. Both retail games and
the two engine ports matched the native block and script lookup results
on the railway checkpoint. Hf1 alone also indexes collision fallback
queries and merges intermediate loading-screen draws. See the
[load protocol and timings](MAFIA_RE_X64.md#mission-loading-december-21).
The [next x64 pass](MAFIA_RE_X64.md#hf1-load-path-on-x64) also accelerates
resource lookup, register restore and initial vehicle placement. The
Hf1 lab has a load-local scene index, negative texture probes and
parallel reads of cached game data. Pinned Hf1 archive reads use
read-only mappings on misses. Direct Free Ride entry now runs through
these readers as well. The shared archive cache passed 2,193,561 read
comparisons across slots 375, 155 and 465 and five Free Ride variants
in fresh processes. The x64-only snap29 pass added a synchronous check
at save restoration and matched slots 497, 375, 155, 465, 590 and 530.
Hf1 also indexes scripted change files after the first tick. Two
alternating pairs in load-arrival33.log measured 4.536 to 0.893 s at
the crossing and 2.657 to 0.516 s in daytime city Free Ride through
update four. See the x64 section for the timing boundary and differences
in parked vehicle settling.
Windowed Hf1 now confines the desktop pointer to the focused LS3D client
and hides the system cursor. The menu and Railway Crossing passed two
consecutive runs covering activation, modal loops, minimize and restore.
Background launch and exit also passed the
[cursor check](MAFIA_RE_X64.md#windowed-hf1-mouse-ownership).
Hf1 now handles [direct AI waypoints](MAFIA_RE_X64.md#garage-single-waypoint-crash)
and [duplicate player records](MAFIA_RE_X64.md#harbour-combat-during-restore).
On 5e08534cccae, slots 290, 385 and the [chase in 200](MAFIA_RE_X64.md#saved-chase-routes)
each ran for at least 420 ticks with native and fast readers. Paulie
reached the target around a blocker in both Garage trials. Both Harbour
runs restored 30 player references with no lost aims.

Use [the desktop launcher](MAFIA_RE_X64.md#hf1-desktop-startup)
beside `A1.dta` for interactive x64 testing. The original executable
in the subdirectory stays pinned. With the CPU diagnostic
overlapping graphics initialization, ten fresh processes reached the
profile 4 menu in 1.38 s median, range 1.33 to 2.28 s, OS cache intact.
The [Hf1 RAM library](MAFIA_RE_X64.md#hf1-archive-resources-in-ram)
prepares 36,308 nonempty archive entries (2.55 GiB) in the background.
Build 87b46f3f49ad removes the transition fades and their minimum wait.
The normal fast launch logs the first submitted frame even for menus
without a gameplay tick. The game still parses files and creates the scene.
The [six-slot comparison](JOURNAL.md#december-21-raw-submission-timing)
reduced the median for each slot by 10 to 21 percent versus the page
reader. This measures mission entry after preparation, not time from
desktop startup. Slot 375 took 677 ms versus 768 ms.

The Hf1 x64 engine A6FDB200CD1C introduced the
[shared loading service](MODDING.md#mission-loading-and-prepared-resources).
It keeps the existing acceleration with no policy client. Reloadable mods
can inspect resources and timings, request resident data, prioritize models
and change individual parts of the loading policy. The original FPS unlock
implementation remains scoped to retail 1.0 and 1.2. The x64 lab now runs
a separate client using [the shared frame clock](FRAME_PACING.md).
The default client requests uncapped play and menus. F11 toggles ownership
and Shift+F11 toggles the counter. One game iteration uses its own elapsed
interval. Tests at 500 us execute 2000 native updates per simulated second.
Display throughput is measured separately. Gameplay qualification continues
with uneven intervals, contact, vehicle, script and camera tests. See
[the SDK contract](MODDING.md#frame-pacing-and-elapsed-time).

Hf1 has a reproducible [villa exit crash](JOURNAL.md#december-22-villa-exit-and-standing-jump-crash).
In profile 4 save 275 the scripted exit leaves a seat change pending.
A standing jump can complete that action while the car pointer is null.
The crash also occurs with the FPS client unloaded and load acceleration off.

The [paired SDK comparison](JOURNAL.md#december-22-shared-loading-sdk)
covered ten prepared saves and 58 fresh processes. Taking a median
per slot first, the median time from menu selection to first submission
changed from 89.25 to 91 ms. Input dispatch on nine playable starts
changed from 73 to 72 ms. Check the villa and harbour again in future
work. Their first-frame medians rose by 3 and 4 ms respectively. The
earlier 103-save comparison below used a different control.

The previous x64 engine F773A1F06A56 submitted the first completed world
update while city blocks and eligible lightmaps continued loading.
The [entry sweeps](MAFIA_RE_X64.md#profile-4-entry-measurements)
covered all 103 visible saves in 60 scenes with a fresh process for
every menu selection. The prepared runs compared both paths for each
save, alternating which ran first. Median time from selection to first
submission fell from 237 to 116 ms, p95 from 385 to 187 ms.
The new path submitted earlier on all 103 saves.

For the 88 saves with control on the first update the median time to
input dispatch fell from 202.5 to 109 ms. The corresponding submission
fell from 238 to 116.5 ms. Seven saves released control after the
first submission. In all 95 cases both dispatch and the controlled
frame improved. Three other saves stayed locked during observation
and five had no player on return from restore. The engine preserves
script locks.
Selecting as soon as the menu and bridge were ready gave a median
first submission of 234 ms. Background preparation takes about
8 seconds on this machine. The game accepts selections throughout.

With preparation, 45 first submissions and 38 controlled frames fit
within five display intervals at 60 Hz. All 55 saves with streamed
city blocks took longer. The median for a first frame in that
group fell from 304 to 150 ms. Remaining block activations took
a further 215 ms by median. Expect missing objects and lightmaps.
Across the next eleven intervals the longest gap reached 46 ms after
preparation and 80 ms on immediate selection.
The [test receipts](JOURNAL.md#december-22-hf1-final-entry-comparison) cover
selection from the main menu. The owner tests chapter changes in play.

The earlier [prepared Hf1 resources](MAFIA_RE_X64.md#prepared-hf1-resources)
comparison used x64 engine D3B3A0D8AEB7. The desktop launcher and
original inner executable are unchanged. Five paired sessions per tier with nine saves
each compared the same RAM library with and without native preparation.
Across the 30 city restores per tier the median went from 635 to
491 ms. The prepared tier was faster in 28 of 30 city pairs. From the
menu into slot 375 the median went from 643 to 512 ms. Background work
took 7.65 s median with native preparation and 6.91 s for the RAM control.
This time is outside the mission timer. The menu and immediate loads
remain available during preparation. See the [run order and limitations](JOURNAL.md#december-21-city-models-and-sound-at-first-submission).

Before the RAM library, profile 4's 103 visible saves reached all 60 scenes with a warm cache.
Slots 570 and 580 have no title and do not appear in the menu.
[Time to the first submitted frame](MAFIA_RE_X64.md#hf1-transitions-to-the-first-presented-scene)
had a median of 436 ms and a 95th percentile of 691 ms across the sweep.
No progress frames or earlier submissions were observed. A separate
20-load session checked repeated saves, changes to Maps and release
of all 31,520 deferred sound copies. Coverage includes entry and early
simulation. Mission completion remains untested.
Paired-64 and both retail games passed submitted geometry, pixel
restoration and live buffer checks.
Paired-62 and both retail labs passed secondary view checks, including
stereo targets taller than the game window. Hardware VR remains untested.
Paired-57 and -58 checked native animations, vehicle contact and get-up.
Paired-61 and retail 1.2/1.0 verified individual traffic-body exclusions,
ground ray and sphere queries and the corrected get-up obstacle fixture.
Paired-54 and -55 checked custom items and the slot 375 garage.
Paired-51 and -53 checked the profile, statistics and Telemetry.
Paired-49 checked mod settings, native controls, navigation and cleanup.
Paired-47 verified real FSR 3.1.6, DLSS SR, DLAA, swapping providers,
the final projection and cleanup. The optional local Upscaler stage
is separate from the MML packages.
Paired-44 exercised a visible depth effect and atmospheric fog including
hot reload, priority and release. Paired-24 verified pedestrian
hits and Paired-26 covered Bounce, scaling and rail transport. Both
also passed on retail, which passed 39 checks each with host a111250b.
Use sdk.capabilities for the available functions and events before
selecting a mod.
Both retail labs passed 39 live checks with host 336c8285 after the
shared actor lifetime and order changes, including camera follow.
They passed seven native Action checks with host 2dc341e6.

Mafia10Fixes has loader `2073E4B9…` and ragdoll 0.1.73 `1DE28553…`.
The December 15 vehicle telemetry and stock feedback update passed the
combined SDK and telemetry suite on both retail builds, 34 checks each.
Physical wheel verification is pending. See the [validation record](JOURNAL.md#2026-12-15--vehicle-telemetry-and-stock-driving-feedback).

On the December 5 base, both retail builds verified native crate handoff and
restoration, Tommy's contact with the stack, and a Thunderbird impact against
the solid concave `popel01` collider. The active owner binaries matched the
installed artifacts.
[Native crate and barrel validation](JOURNAL.md#2026-12-07--native-crates-and-solid-concave-props-in-jolt).

Both retail builds previously passed the mission 11 non-finite-contact
replay and displayed their Jolt shape wireframes.
[NaN reproduction and verification](JOURNAL.md#2026-12-07--non-finite-rigid-bodies-during-vehicle-contact).

Both retail builds previously verified native Tommy movement against Jolt
props and spatial impact audio for dropped weapons and scene objects.
[Walking and impact-audio validation](JOURNAL.md#2026-12-07--native-walking-and-impact-audio-for-rigid-props).
Moving vehicle surfaces use swept contact constraints for loose bodies.
The same generic model-prop fixture passes in 1.0 and 1.2. The existing
wheel-to-road penetration of some casings remains open.
[Vehicle contacts and validation](JOURNAL.md#2026-12-07--loose-rigid-contacts-with-moving-vehicles).
The matched Thunderbird fixture cleared the trapped limbs on both retail
builds. The rigid item provider and F8 are available.
The five fragments of the Little Italy phone booth enter the same physics
world as Tommy's ragdoll. Both retail builds passed ownership, fragment
contact, ragdoll contact and native restoration checks.
[Phone booth validation](JOURNAL.md#2026-12-07--phone-booth-fragment-physics).
The rigid cooker preserves openings in the rendered geometry. Both builds
verified native bullet impulse, suppression of projected shadows and removal
of the old fixed booth from the solver at fracture. A separate transient
ground crossing of the base remains under investigation. The 1.2 base kept
one corner below the street in the final replay.
[Rigid model follow-up](JOURNAL.md#2026-12-07--loose-rigid-model-surfaces-shots-and-shadows).
Enemy13C2 near TruckB now receives physics from its authored mission pose.
[Scene corpse validation](JOURNAL.md#2026-12-07--mission-placed-corpses-restored).
Ground-contact diagnostics are enabled for a repeat of the reported penetration.
[Ground-contact recording](JOURNAL.md#2026-12-07--ragdoll-ground-contact-recording).
The loader starts a new handoff when the engine ejects into a pool slot.
Both retail builds passed Colt and shotgun slot reuse with Jolt and native
shotgun motion after the provider unloads.
[Casing lifecycle validation](JOURNAL.md#2026-12-07--casing-ownership-follows-native-ejection).
Transferred casings persist without a timer. Both builds kept the original
Colt and shotgun frames and bodies past 45 seconds.
[Retention and shotgun audit](JOURNAL.md#2026-12-07--casing-retention-and-shotgun-input).
Casing contacts and projectiles now share a model-sized cylinder. Both retail
builds passed a native shotgun spread, a direct casing-to-casing collision,
and rolling to rest after impact.
[Casing collision and projectile checks](JOURNAL.md#2026-12-07--cylinder-contacts-and-projectiles-for-casings).
Ctrl+Shift+F9 spawns 50 physical brass casings in a 20 cm cube centred three
metres along the camera's aim. The loader retains spawned and ejected casings
until mission cleanup or provider unload. Three presses retained 150
physical casings on both retail builds.
[Hotkey validation](JOURNAL.md#2026-12-07--three-metre-casing-cube-and-accumulation).
The three-worker pipeline passed the 650-casing comparison in both labs.
The original intersecting Thompson was recorded before the prior reload.
[Solver comparison and incident](JOURNAL.md#2026-12-07--parallel-jolt-and-the-thompson-contact).
Both builds ran 5,000 active casings without contact-buffer errors in the new
build. The falling batch ran at about 4.6 FPS. Traces are enabled for the
wheel-related floor crossing and for dropped weapon contacts with limbs.
[Dense workload and contact evidence](JOURNAL.md#2026-12-07--weapon-contacts-wheel-crossings-and-5000-casings).
[Bumper contact investigation, validation and rollback](JOURNAL.md#2026-12-07--moving-vehicle-mesh-contact).
The preceding rigid item stage `10C45799…` passed 35 checks on each build.
[Rigid item implementation, validation and rollback](JOURNAL.md#2026-12-07--universal-rigid-items-on-the-december-5-ragdoll).
[Vehicle surface validation](JOURNAL.md#2026-12-06--vehicle-surface-stage-on-the-december-5-ragdoll).
The original December 5 pair and the superseded December 6 installation
are backed up. [Rollback receipt](JOURNAL.md#2026-12-06--december-5-ragdoll-restored-in-mafia10fixes).

The owner reported changed pedestrian falls in ordinary Free Ride on the December 6 build.
Mafia10LAB has the published `main` pair (`675c8d3` and `335cce2`) installed for comparison.
Startup and ragdoll activation passed in the 1.0 lab.
[Published build and backup](JOURNAL.md#2026-12-06--published-ragdoll-pair-in-the-10-lab).

The December 6 reload debris update includes the casing visibility
fix. Native Colt and Thompson magazines and both casing models
use the shared rigid path. A transferred casing leaves one visible model and
uses the original material-dependent sound on contact. Twelve live checks
passed on each retail build. The owner's paused Free Ride and inventory
were restored after installation.
[Validation and rollback](JOURNAL.md#2026-12-06--duplicate-casing-visibility).

Mafia10Fixes runs the updated D3d8to9/9Ex wrapper with the loader's
vertex/index-buffer renaming. The native audit attributed 41.6 ms of a
72.5 ms frame to buffer unlocks and locks. The updated wrapper excludes
the DirectDraw busy-wait hooks in its Direct3D path. Across 6,399
captured renders, the phase peaked at 18.9 ms on 1.0 and 23.1 ms on 1.2.
Readback matched all checked pages. A separate 77.6 ms frame spent
6.0 ms in scene rendering.
[Measurements and installation](JOURNAL.md#2026-12-06--long-frames-attributed-to-direct3d-buffer-waits).

The 1.0 frame audit with ragdoll unloaded identified a repeatable DirectInput
enumeration spike and a separate intermittent stall during scene rendering.
Automatic controller enumeration is now queued on a worker; native device
creation and reacquisition still run with the game's controls update.
The isolated host passed the drive and impact checks on both builds and is
running in Mafia10Fixes.
[Frame attribution](JOURNAL.md#2026-12-06--frame-time-with-ragdoll-unloaded).

The December 6 ragdoll `EB2EF936…` let visible posed
mission corpses join the shared skeletal provider, and retries temporarily
unavailable native corpse bindings. Both builds passed the story corpse
reveal, impact and hide check, as well as 42 live item and prop checks each.
On 1.0 system Direct3D 8, the matched three-hit replay reduced peak ragdoll
hit-handler time from 10.0–11.3 ms to 5.6–5.8 ms. The full frame still peaked
at 28.1–31.4 ms in these runs.
[Mission and performance checks](JOURNAL.md#2026-12-06--mission-placed-corpses-and-impact-profiling).

Mafia10Fixes has the December 6 road, drop and grouped-impact fixes. The latest owner
incident contained three vehicle impacts in 200 ms and peaked at 109 ms of wall time.
The targeted Phantom replay hit all three actors with final peaks of 43 ms on 1.0 and
35 ms on 1.2. Both retail builds passed 42 live checks for ground contact, corpse
interactions, weapon impacts, holds and native props.
[Audit and run results](JOURNAL.md#2026-12-06--ragdoll-regression-audit).

The follow-up matched replay on 1.0 system Direct3D 8 recorded 33.1–33.5 ms peaks
with the pre-update ragdoll and 30.2–32.3 ms with the final DLL. Brief frame spikes
remain possible with both versions.
[Matched repeat runs](JOURNAL.md#comparison-with-the-pre-update-dll).

The earlier December 6 dropped-weapon settling build was tested in Mafia10Fixes. The sampled
pickups stayed asleep and kept the same poses across 90 samples each. Both retail builds
passed 41 live checks, including floor clearance, projectile wakeup, and a second stable
rest after impact. See the [settling journal](JOURNAL.md#2026-12-06--dropped-weapon-settling).

The December 6 corpse and weapon regression fix is installed in Mafia10Fixes. The host grants
the ragdoll mod scoped control of the duplicate native moving collider on ground corpses.
The mod keeps sleeping-body skin positions synchronized, uses the weapon model's footprint for
floor support and gives supported weapons a visible response to downward hits. All 36 live
checks passed in each retail build. Mafia10Fixes loaded the checked binaries and resumed the
owner's saved freeride with all three weapons. See the
[regression journal](JOURNAL.md#2026-12-06--corpse-and-grounded-weapon-regression-fix).

The December 6 model-physics update is installed in Mafia10Fixes. The loaded host and ragdoll
matched the tested hashes on native Direct3D 8. The update covers native mission props,
transport contact proxies and canine ragdolls alongside weapon drops, hats and SDK props.
Each lab passed 28 weapon and prop checks. The headwear follow-up verified that the hat releases
above the road and carries its motion through the handoff. See the
[validation journal](JOURNAL.md#2026-12-06--native-model-physics-completion).

The December 6 dropped-item update moves nearby weapon drops into the ragdolls' Jolt
world through the public SDK. The fixture passed 17 checks per build with dxwrapper
and 17 more on 1.0 with native Direct3D 8. This included contact with a Jolt ragdoll,
controller pose and release, and the original Action pickup and save paths. The verified
loader and ragdoll binaries are installed in Mafia10Fixes. Windows returned error 740
when the bridge started that copy. See the [dropped-item contract](MODDING.md#dropped-inventory-items)
and [validation journal](JOURNAL.md#2026-12-06--physical-dropped-items).

The December 6 SDK interoperability update adds scoped controller input, native wheel contact
telemetry and an owner-tracked ragdoll grip service. A synthetic stereo client passed 17 live
checks per build with dxwrapper. An additional 17 checks passed in 1.0 on native Direct3D 8.
That loader and the matching Jolt provider are installed and hash-verified in Mafia10Fixes.
Windows returned error 740 when the bridge started the owner copy. See the
[interop contracts](RAGDOLL_INTEROP.md#controller-grips) and
[validation journal](JOURNAL.md#2026-12-06--controller-input-wheel-telemetry-and-ragdoll-grips).

The December 6 local SDK update moves Developer Tools onto the public host table.
Its 11-check runtime fixture passed on each game build. The isolated installation build was tested
with native Direct3D 8 in 1.0 and dxwrapper in 1.2. Its loader and Developer Tools files were
installed and hash-verified in Mafia10Fixes. Windows returned error 740 when launching that copy
from the bridge. See [SDK contracts](MODDING.md#world-wireframe-and-mission-script-diagnostics)
and the [validation journal](JOURNAL.md#2026-12-06--developer-tools-on-the-public-host-table).

The November 26 source update adds shared SDK services for cameras, physical
actors and transport, fixes native menu navigation, and adds the opt-in Story
Reset example. Vehicle traces record heading and steering. The trajectory
benchmarks run offline. See [vehicle prediction](VEHICLE_PREDICTION.md) and
[ragdoll interoperability](RAGDOLL_INTEROP.md) for the validated use cases.
The existing player archives and the separate ragdoll release have their own
version and validation history.

Both native labs passed the update's targeted checks, and the offline and MCP
suites passed. The broader game run retained failures in water, shadow and 1.0
cursor fixtures. The [validation journal](JOURNAL.md) records the follow-up and
the comparison with the published host.

The local 2026-11-25 SDK migration is installed in Mafia10Fixes with ragdoll 0.1.71.
Both game builds passed the 90-check integration suite and the separate dog,
pedestrian handover and transport projectile fixtures. The owner installation
was verified by hash. Windows requires elevation to launch that copy (error 740).
See the [validation journal](JOURNAL.md) and [interoperability audit](RAGDOLL_INTEROP.md).

Snapshot: 2026-11-18. This handoff describes the cumulative source update and local incident follow-up. Read [AGENTS.md](../AGENTS.md)
for project instructions and [the documentation map](README.md) for the complete set of guides/notes.
Historical test counts and installed hashes elsewhere are dated receipts, not the status of a fresh checkout.

The separate ragdoll mod's player release (`A20F181B…`) includes the railway fix and registers no manual
fall hotkey. Both labs, the owner's Mafia10Fixes and the supplied Community Modpack copy subsequently received the local 0.1.2 dead-driver update (`108F1D95…`). The two public [player downloads](https://github.com/PashOK7/mafia-ragdoll-mml/releases/tag/v0.1.0) are
mod-only for existing loaders and a single-extraction ZIP with MML 0.1 for clean games. The clean base passed 38 assertions
per game build without FFmpeg, a graphics wrapper or the x64 sidecar. MML also has a full player
runtime and a separately installable FFmpeg package. The full and add-on installations both played
the same H.264 test clip in game.
[Ragdoll audit and incident notes](../knowledge/notes/ragdoll-audit-20261118.md).

Local bundles place `MafiaModLoader.asi` in `scripts/`. Each lab passed 16 driver extraction checks across the freeride car and a Bolt-Thrower. The supplied Mafia 1.0 Community Modpack loaded MML with its original ASI loader, dgVoodoo, widescreen fix, ReShade, Patcher and countryside map. The carjack passed there too. Adding the external Fusion Fix ASI to that copy caused a startup exit both with and without the old widescreen ASI. A 1.2 lab loaded external Fusion Fix alongside MML. The 1.0 lab also ran the bundled MML port of Fusion Fix alongside the ragdoll.

In that historical run the bridge smoke suite passed. The offline name check
flagged the C runtime deallocator in the November 15 incident note. The current
checker recognises that Windows UCRT name.

## Publication and artifacts

- **Hf1 x64 source on main, December 22.** The [source build and installation
  guide](HF1_QUICKSTART.md) targets Toiko Windows Ultra Hotfix 1. It includes
  a pinned profile and instructions for independent loading and FPS clients.
  The [v0.1 retail release](https://github.com/PashOK7/MafiaModLoader/releases/tag/v0.1)
  remains for the retail ASI and its sidecar. Build the native x64 host
  (`MmlEngine.dll`), launcher and matching DXVK pair from source.
  Any future binary distribution needs a separate review of dependency
  redistribution, clean installs, upgrades and removal. See [targeting
  rules](MODDING.md#targeting-the-engine-ports) and [known gaps](ROADMAP.md#known-gaps).

- Ragdoll 0.1.74 uses the December 5-derived contact solver with independent
  skin queries. Use host SHA-256 prefix `35703A31` with mod `FC57D31A` for the
  December 15 validation pair. The host now restores registered dead character
  spheres when a physics provider unloads. See the [handoff tests](JOURNAL.md#2026-12-15--ragdoll-0174-and-corpse-collision-ownership).

- On December 15 the verified source updates were
  [MafiaModLoader 1ca3253](https://github.com/PashOK7/MafiaModLoader/commit/1ca3253c1c486fa4db4fcff09a3cee9ea3a451cd)
  and [ragdoll 473de1d](https://github.com/PashOK7/mafia-ragdoll-mml/commit/473de1d6e45b9193cbb4b6b7154479c3d0279746).
  Both went to `main`. The existing player releases and tags are unchanged.
  That ragdoll source and the December 5-derived owner build both
  reported 0.1.73. See the [paired test](JOURNAL.md#2026-12-15--paired-source-publication)
  for their distinct hashes.

- [MML 0.1](https://github.com/PashOK7/MafiaModLoader/releases/tag/v0.1) provides the tested base, full runtime and optional video add-on. Its host matches the earlier date-labelled release (SHA-256 prefix 71d2377a). The public SDK example retains its original telemetry implementation.

- Before the November 15 publication, the directly queried GitHub `main` and local HEAD were both
  `294814bf8f6f72437c443c2c8c430929a9c2141e` (commit dated 2026-10-31). GitHub listed no releases.
  November fixes were present in local sources/binaries but absent from that published main.
- The owner-authorized cumulative source update was published on 2026-11-15 in
  [9d1be1f](https://github.com/PashOK7/MafiaModLoader/commit/9d1be1ffa0b22cc66d812c606ea7a303169de208),
  with all 268 reviewed paths. The normal fast-forward push to
  [PashOK7/MafiaModLoader main](https://github.com/PashOK7/MafiaModLoader/tree/main) was verified directly
  against the remote. This receipt is a documentation-only follow-up to that source commit.
  No binary release/tag was created; installed ASI/MCP binaries still require the documented update cycle.
- Radar car lifetime fix published on2026-11-17 as
  [01317cb](https://github.com/PashOK7/MafiaModLoader/commit/01317cb17266945cd04fc6b83a314789b2525df6),
  normal fast-forward to origin/main verified by git ls-remote. Six paths only: HUD/actor hook,
  two native tests and their standalone documentation/map entry. Telemetry and other cumulative
  local experiments remain unpublished. No binary release/tag created. Installed owner runtime
  below is a cumulative local build, not a claim that this narrow source commit reproduces it.
- Host, SDK, MCP server and shipped examples live here. The ragdoll port lives in the separate
  [mafia-ragdoll-mml repository](https://github.com/PashOK7/mafia-ragdoll-mml).
- Keep ASI/PDB, mod DLL/PDB, optional sidecar and MCP executable identities distinct. A correct new file on
  disk does not replace an already loaded module. Reconnect MCP clients after rebuilding the server.

## Current behavior that agents must preserve

| Area | Current contract |
|---|---|
| Builds | Host/SDK/MCP/shipped examples target 1.2 and 1.0; verify both for shared work. A mod's manifest may narrow its builds. |
| Human registry | Scene close clears scene caches/poses, not all live humans. Native destruction removes an entry. CHANGE_MISSION can carry Tommy unchanged. |
| Pedestrians | Traffic elements are distinct from C_human actors. Use the correct registry/identity and current skeleton. |
| Get-up | Fit the actual native animation; `human_get_up_pose` copies the current physical pose. Cancel only the requesting owner's handover. |
| Car/body contacts | Report measured contacts through native damage/taxi/police handling after the solver. Root visibility does not define physical existence. |
| Saves | Explicit mod save records determine `.mml` creation. Empty state creates none. Legacy `mml/stats` is readable, excluded from new writes. |
| Statistics | First valid mod `stats_get` starts collection for that owner's lifetime; last consumer unload stops it. Counts are in memory; mods own persistence. |
| Audio | Capability-based software allocation addresses deferred restart gain/rate rollback. The Ogg worker exits cooperatively before archive cleanup. EAX DSP belongs to the provider. |
| Bridge timeout | Queued expired requests are cancelled. An executing request owns its storage and can finish after timeout/disconnect. Inspect state before retrying writes. |
| Source snapshots | Borrow only in the valid callback; copy owned data, preserve exact materials/current transforms and declare missing coverage. Failure cannot publish an old snapshot as current. |
| Background work | Game bridge input requires no desktop input. `window.focus` is explicit and can still be refused by Windows; inspect the actual foreground result. |

## Confirmed fixes and their limits

- **Carried-player registry loss:** fixed by following object lifetime rather than scene lifetime. The November 15
  real CHANGE_MISSION/blast/get-up fixture passed seven assertions per build. It proves this specific case.
- **Native car discovery/hidden geometry:** current/last vehicles remain discoverable outside general lists.
  `actor_meshes_ex(HIDDEN_ROOT)` exposes actual native parts while preserving child visibility and nested-model
  exclusions. It does not create box proxies or force the renderer to show the car.
- **Ragdoll car launch policy:** the separate port removes `car_push` and the artificial upward/forward impulse,
  disables animation muscle targets for vehicle-impact bodies and registers the striking native-mesh compound
  before the first step. This requires updating the port too.
- **Pedestrian dodge rewind:** a matched native draw/contact trace and both-build A/B test isolate one ~2.4 m
  pre-physics rewind. The separate port shortens the two dodge sweeps to the remaining path. Other incidents
  do not inherit this diagnosis without matching evidence.
- **Late rifle-death activation:** scenery preparation retries no longer starve other scan work. The controlled
  prison case fell from the five-second fallback to roughly 0.04–0.05 s; all sources are not assumed instantaneous.
- **Native defects:** single-waypoint navigation sentinel handling, bounded shutdown index-owner clearing,
  vehicle-shadow receiver/raster index guards, frame-wait precision and controller startup-watch timing.
  Guards prevent the reproduced invalid use; they do not identify every producer of corrupted/stale data.
- **RTSS focus-return scan and stack attribution:** SIB absolute hook-chain thunks avoid the reproduced
  recognizer failure. The crash/profile target resolver now follows that SIB encoding as well as the older
  absolute form. The hooked crash regression verifies the actual detour target; CPU hook semantics are unchanged.

## Open investigations and unfinished features

| Item | What is established / what remains |
|---|---|
| Vehicle skid-model cleanup crash, November 16 | Owner PID22132 faults on a zero skid-model vtable. A confirmed stale HUD car can make SDK world_near invoke the matching matrix writer on recycled memory; a disposable fixture reproduces the exact three damaged words. Actual actor destruction still invalidates the borrowed car before callbacks. November17 corrected the overbroad mission-close clear: CHANGE_MISSION carries live cars and needs their radar binding preserved. Carry/destruction/menu tests pass8 checks/build. Host71D2377A... is now in both labs AND the owner copy, running in owner PID31464 after restore to the saved airport moment. Fix published in01317cb. Original dump attribution remains open. See [dump investigation](../knowledge/notes/crash-20261116.md). |
| Allocator/recovery hang, November15 | Owner PID32624: a guarded Jolt step failed; cleanup faulted freeing a constraint; host diagnostics then blocked allocating from that heap. Three x86 snapshots/full memory retained. The first exception and earlier corrupting writer remain unassigned. Local follow-up repairs missing destruction notifications, stale scene-frame reads and two bounded name overreads. The combined host/port-ASan fixture completes100 cycles without a report; native regression passes22 checks per build. The relation to the original hang remains open. See [incident evidence](../knowledge/notes/hang-20261115.md). |
| Intermittent pedestrian teleports | Several concrete handover/dodge/discovery defects were fixed. Earlier unmatched and post-handover reports remain open. Preserve native, physical and rendered identities/timestamps. |
| Historical mission-load hang | Windows ended a nonresponsive load without an exception dump. A controlled Ogg archive-lock deadlock was reproduced and fixed separately; the original event's exact cause is unestablished. |
| EAX rumble/echo fidelity | Native sectors author EAX3 parameters; DSOAL/OpenAL Soft processes them in the owner configuration. The owner later heard decay and deferred this inquiry. No claim of equivalence to original hardware EAX. |
| Audio stutter | No synchronized underrun/output trace established its cause. Concurrent GPU tests can confound listening; run acoustic checks separately. |
| Sound-driven speedrun behavior | 1.0 engine start has sound-position gates. The measured EAX on/off medians did not establish an instant start or repeatable advantage. Research is not a requested gameplay fix or a rules approval. |
| Soundscape | PCM/gain-driven fronts, sampled room surfaces and modeled reflections/envelope are illustrative. They are not provider DSP taps, a complete acoustic room solver or proof of audible wet output. |
| River-water reflections | World-source integration and world shore geometry are present. Filtering/moving-camera acceptance, lighting, complete lifecycle, obsolete capture removal, shadows, temporal stability and final performance gates remain open in WATER_REFLECTION_PLAN. |
| Native D3D8 screenshots with RTSS | Earlier timeouts did not prove a game hang; pixel capture/hook interaction remains unassigned. |
| Restore points and props | Same-mission load does not necessarily reset bridge-owned prop registrations. A fixture must clean up the exact props it created. |
| Launch with core disabled | MCP completion still depends on optional core `player` and can time out after native loading succeeds. Inspect `start.state`, `human.health`, `save.state`; do not label that reply a crash. |
| Strict read-only diagnostics | `sound.compat` rejects extra fields, including MCP-inserted `timeout_ms`; ordinary `{}` works. Transport metadata filtering remains a tooling gap. |

## Final publication validation

Local final receipts are in `build/publication-final-20261115/`; earlier failed and passing preparation
receipts remain in `build/publication-prep-20261115/`. These local files are excluded from publication.

- **Complete offline suite: ALL PASSED**, exit 0 (`offline.log`). The remaining SIB resolver defect is fixed.
  The native-index fixture now verifies observed default buffers and conservative unobserved managed buffers;
  no unsupported content proof was enabled. Earlier failed runs remain historical evidence.
- **Real game: 55 passed, zero failed in each build** (`game.log`). Cases cover carried-player get-up,
  explicit/empty/legacy saves, native car geometry/contacts/support, model aliases, sound allocation and
  adversarial/immediate Ogg close. Test PIDs 17576/22188 were closed; the owner's game was not driven/updated.
- Final host SHA-256: `B5FD1DE0A280F86F24F75A27291B5CC59DE29CE36B9BB4C970D1E823706A2003`,
  installed in both labs for that validation. At that point the owner copy retained host34B23E81... . Source publication does not
  replace any running process or install binaries into another person's game.
- Full x86 build and final MCP smoke pass (`build-all.log`, `mcp-smoke.log`). The unchanged x64/MCP source
  also passed its preparation builds. Method/game generators, path/name and both-build address checks pass.
- The publication inventory covered52 project Markdown documents; the subsequent captured-hang note brings
  the current documentation to53. Local links and the complete
  publication candidate are checked, including new headers/shaders/tests and licence-sensitive identifiers.
  Ignored builds/config/game assets/dumps/local symbols stay outside the staged source set.
- Prior focused receipts: 29 assertions per build for save ownership, occupied/hidden-car discovery/contact
  and related cases; seven per build for the carried-player fixture. They are separate runs, not a full-suite total.
- Shader/compiler, native source/material, C/C++/Rust and water notes carry additional dated fixtures.
  None supplies blanket final visual or performance acceptance for the unfinished water path.

The earlier preparation's two failures are resolved, not waived. Their causes, native class comparison and
test scope are recorded in [release-validation-20261115.md](../knowledge/notes/release-validation-20261115.md).
Open feature/fidelity investigations in the table above remain open despite the passing regression suites.

## Local incident follow-up

The uncommitted November15 follow-up was installed in both labs and, at the owner's later request,
in `W:/Mafia10Fixes`. Its regular host SHA-256 was
`A795A2FA961EEDFED4E609300455F15F3E381E2B9D5F836DE69BD9C3494BFA4E`. The labs' core is `51287E34...`.
The combined instrumented host `6DB95D74...` and port `45F4F121...` completed 100 cycles with 800 bodies,
200 native cars and 100 blasts. ASan reports, guarded native errors, Jolt resets and ragdoll faults all
count zero in this run. The diagnostic build excludes global-string checks and intentional raw stack
scanning. The diagnostic native.cpp uses MSVC-ASan because of Clang's inline-assembly constraint.

The linked-frame lifetime, direct Release/destructor, vehicle geometry, model alias and camera-return
fixtures pass 22 assertions per build, exit 0. Both labs are stopped. Lab 1.0's original ragdoll DLL/PDB
and enabled water manifest have been hash-restored, and the diagnostic preload is disabled. The original
owner allocator hang remains open. The complete offline suite and MCP smoke both finish ALL PASSED,
exit 0. Receipts are `offline-after-lifetime.log` and `mcp-smoke-after-lifetime.log` in the incident
evidence directory. Fresh ordinary lab logs also contain zero native exception or mod-fault lines.

The owner installation replaces the host ASI/PDB pair. Its existing mod set has soundscape, draw_probe
and ragdoll enabled. The fresh process9192 reaches the main menu and passes both native frame-lifetime
paths, each with one notification and no remaining watch. Windows required its existing elevated launch.
The game exits through its own menu. All607 inventoried save/mod/data files retain their hashes,
including all182 saves. Preimages, a save backup and the verification receipt are under
`build/owner-loader-install-20261115-205541-128/`. This is startup/lifetime verification in the owner copy.

The November16 HUD car lifetime repair supersedes that ASI/PDB pair in both labs and the owner copy:
host `BD3BD3C4F6C84B8CFB9F624E5D74CDE914656EB6026BA2DDBE8A5B98FE22A098`,
PDB `FDDF77F351C63105CA4C58C547311D38039703E2AD8CB100B0D741D42EA284C6`.
Native lifetime tests pass4 checks per build; full x86 build, offline suite and MCP smoke pass, exit0.
Owner PID13852 verifies taxi-to-menu-to-Pauli with the original three mods: no stale HUD car,
nearby traffic readable, normal exit. All92 currently backed-up saves retain their hashes. The matrix
diagnostic is removed from the owner's mods; all games are stopped. Evidence/preimages are in
`build/crash-20261116-180803/`. This fixes the confirmed matching producer; PID22132 attribution
and the earlier allocator hang remain open.

## Updating this handoff

When a gap is fixed, update its current entry here and in ROADMAP, append the evidence to JOURNAL and keep
the older incident note explicitly dated. Record the tested source/artifact and both-build outcome. After
publishing, replace the publication snapshot with a verified remote commit/release. Do not replace a failed
receipt with a later pass or silently change a rejected explanation into a historical success.
