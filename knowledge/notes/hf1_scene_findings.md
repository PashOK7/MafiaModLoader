# Unusual actors and unused content in the Hf1 archives

Surveyed 2026-12-22 in the configured Mafia-RE x64 installation. The files
describe what a mission can request. Actual visibility, collision access
and the state after restoring a save require separate play tests. Only
the [villa chair](game.md#hf1-villa-chair-and-explosion-occlusion) has the
live impulse and explosion checks from this investigation. The rest of
the survey used read-only access. The files alone cannot identify the
authors' intent or date a particular experiment.

## Where to look

The slot numbers are from profile 4. Each appears in `profile.progress`
and in a scene script as an autosave text ID minus 5000. Positions are
initial scene coordinates in metres, in the engine's X, Y, Z order, with
Y up. The slot identifies a scene. Its scripts can move or disable objects.

| Slot | Scene | Object and evidence |
| --- | --- | --- |
| 60 | `mise04-motorest` | `petrolejka` at (2.859, 3.168, 25.282). A hit on the kerosene lamp starts box physics with weight 2, fire effects and a scripted damage zone that checks the player every 200 ms. |
| 140 | `mise07b-chuligani` | The service station sequence loads `dif07d1.chg` and `record07d1.rep`. Seven more type 9 bodies appear during the cutscene. |
| 165 | `mise08-kostel` | `2bucket` at (0.004, 38.770, 24.095) above `delnik` at (0.219, 16.247, 24.092). See the timing below. |
| 190, 205 | `mise09-mesto` | `tunelx7` at (-1783.253, -0.524, -213.215) is a lamp with a dog actor. Inspect without explosions until the missing joint is handled. |
| 200 | `mise09-krajina` | `Truck` at (-589.238, 10.408, 3292.158). The sole type 36 placement has collision boxes for the passenger in the back. |
| 275 | `mise11-vila` | `@zidle` at (97.580, -6.158, 188.596). The sole type 9 placement in a base scene. |
| 380 | `mise15-pristav` | Two window shutter props `pr_tyck` and `pr_tyck2` at (-1918.317, 0.538, -757.023) and (-1893.934, 0.550, -744.629). Both scripts have disabled physical drops. |
| 410 | `mise16-saliery` | Seven `kule test` balls in `sector bar_kulec`, near (-1780, -4.694, 19). Their physics is set up after the cutscene. |
| 465 | `mise17-vezeni` | The `hoolig10` program gives the railing `zabr_vez` a scripted impulse 400 ms into the fall sequence. |
| 490 | `mise18-saliery` | `xplechovka3` and `xplechovka4` in `sector zbrojirna0` at (-1750.209, -1.043, 17.913) and (-1750.441, -1.942, 17.759). Only these two cans have type 10. |
| 500 | `mise18-pristav` | The disabled guard dialogue `rozhovor_bouda` has a branch for the state of the radio. |
| 520, 535 | `mise19-banka` | Three working-clock actor definitions use `xhodiny 4`. The fourth occurrence of this class is the watch in `00menu`. |

## The lamp with a dog actor

Of 153 placements of `tunelx.i3d`, just one has an actor. It is also
the only one of 12 type 21 records that does not use `pes02` or `pes03`.
The frame name matches exactly, the frame is unique in the scene, and
its sector is `primary sector`. Two other scenes have a `tunelx7` at
other positions without the actor. Despite its model name, this light
is at the filling station. Its origin is 4.37 m above the Y coordinate
of the `_pumpa0` marker and 0.92 m away on the horizontal plane. The
`light4` light source is 1.61 m from the model. In `freeride` the
station is present at the same coordinates without the lamp.

`C_dog::LoadData` reads the 46-byte version 1 payload as a byte, four
floats, five sound IDs, two floats and a byte. The lamp has walk and run
speeds 2 and 4, acceleration 4, energy 100, sound IDs 127, 127, 126, 129,
128, damage 20, detection range 20 and aggression 1. The actual dog in
`mise10-mesto` has the same payload except for the final zero. The lamp's
four mesh nodes are `zarovka`, `Cylinder01`, `glow01` and `svetlo spodek`.
This establishes a model and actor mismatch. Movement and attacks in a
live mission remain unconfirmed.

**Potential crash, found by inspection.** All addresses here are Hf1
Game.exe RVAs in hexadecimal. The dog vtable at 233108 points to Init
at eaa0, which forwards a non-null frame to 94e0 without a skeleton check.
GameInit copies the aggression flag at 3d6f6. Hit type 2 goes from 3dbcd
to the call at 3dbd8. After successful loading of `hlavapsa`, present in
the archive, the handler looks for child `f` at 3e1da. The null branch
at 3e1e3 skips the scaling code and reaches the read at 3e213 through
the same null pointer. A normal dog model has this joint. The lamp lacks
it. This is a conditional failure path. No explosion was triggered to
test it, and it is separate from the [passenger exit crash](game.md#hf1-villa-passenger-exit).

## Multiple kinds of physics

- **Villa and cutscene.** The 79 base scenes have 303 placements of
  `@zidle01.i3d` across 35 files. Only the villa chair has actor type 9,
  `C_dyn_object`. The difference files have another 43 frame records
  naming the chair model. These can reuse frames, so keep the counts
  separate. The only type 9 entries in the difference files are five
  `popel01` bins and two crates, `xbedna 01` and `bedn_s1`, in
  `dif07d1.chg`. The distinction between frame type 9 and actor type 9
  matters in both inventories.
- **Recorded motion.** The service station script calls LoadDifferences
  and RecLoadFull on adjacent lines 93 and 94. All seven names match
  type 9 tracks in `record07d1.rep`. Four have one pose. The three
  multi-key tracks have 3, 24 and 17 poses. The net displacements are
  0.205 m for `FMVpopel`, 18.829 m for `FMVxbedna` (trailing space in
  the file) and 11.066 m for `FMVpopel3`. These are distances between
  endpoint positions. The type 9 AI at 16751 skips simulation during
  recorded playback. This does not show how the motion was authored.
- **Chair table.** The 101-byte `tables/zidle01.tbl` ends with four
  floats and a byte, (40, 0.2, 0.6, 8, 0). The chair's version 17
  payload has (40, 0.6, 8, 0.2, 0), in the engine's density, friction,
  side friction, restitution and cylinder flag order. The same values
  occur in different order. No direct reference to the table path was
  found in Hf1 Game.exe. A runtime dependency on it is unproven.
- **Bottles.** There are 156 base placements of `xplechovka1`. Only
  the two listed cans are `C_bottle`. Three other copies in the same
  room have no actor. The class uses a collision sphere and can bounce.
  Collision at 15920 accepts player, bottle and entity. Hit at 15fd0
  accepts shots, strikes and explosions. Whether those inputs reach
  these specific cans still depends on the surrounding collision.
  A subsequent live check in slot 490 confirmed both type 10 actors
  at the listed positions. Facing Vincenzo, xplechovka3 sits on the
  right edge of his desk and xplechovka4 stands on the floor beside
  a carton below. World rays returned their own moving spheres from
  (-1749.51, -0.76, 16.9) and (-1750.30, -1.34, 16.30) respectively.
  Paulie or the desk can block other angles. The shot tests below
  distinguish a moving sphere contact from a response by the actor.

  **Slot 490 shot tests, 2026-12-22.** Each can has two collision
  volumes. A moving sphere of radius 0.20195 m is centred at the
  base. A static metal sphere of radius 0.13633 m (surface 21,
  flags 0x15000082) is centred 0.13376 m higher. The desk's solid
  box extends to the floor and encloses the lower can's mesh. The
  upper can has an exposed strip near the bottom.

  In Hf1, NewShoot limits the flight with the static test at
  Game.exe+1c17eb. TickShoot checks moving candidates at +1c74d7,
  tests the mesh on the available segment at +1c7a3d and dispatches
  Hit at +1c7d0d. A ray hitting a moving sphere is insufficient
  evidence of an impulse. The actor can be reported as a candidate
  in a retail BULLET_HIT event even when its Hit never runs.

  Reconstructed the five recorded Colt shots against the live
  transforms and the model's 32 triangles. Distances are in metres
  from each recorded muzzle along the initial direction.

  | SHOT | First static contact | Model along extended ray | Result |
  | --- | --- | --- | --- |
  | 444 | upper sphere 1.135 | upper 1.167 | moving candidate at 1.124, mesh beyond the stop |
  | 445 | desk 1.029 | lower 1.131 | desk first |
  | 446 | desk 0.738 | lower 1.075 | desk first |
  | 448 | upper sphere 1.126 | upper 1.116 | ray misses the moving sphere above its top |
  | 449 | desk 0.947 | none | desk first |

  Replayed those starts and velocities using native NewShoot in
  both 1.0 and 1.2. Neither can moved and the taps on C_bottle::Hit
  (455bc0 and 413ac0 respectively) recorded zero calls. A control
  bullet at 90 m/s along +Z from 1.6 m in front of the upper can,
  15 mm above its base and centred on X, reached Hit once and
  displaced that can in both builds. No can state or collision
  data was overridden. This test isolates the flight from weapon
  spread and camera alignment.

  On Hf1, two trials from the same restore point also moved the
  upper can with a regular Colt 1911 using the Fire action. Tommy
  stood at (-1750.30, -1.95, 15.10). The unmodified camera faced
  roughly (0.0372, -0.3327, 0.9423), with the reticle just under
  the base. Both muzzle rays reached the mesh 17 mm above the
  bottom, missing the static sphere. The upper actor moved 0.25 m
  along +Z and 0.08 m up, tilting against the cartons. Its moving
  sphere followed the new position. The original metal sphere
  remained in the static grid and the native ray still hit it at
  0.864 m. The floor can stayed still. Local comparison frames
  in build/engine-labs/fast64 use the prefix armory-490-colt-.

  Older world.shapes reports put the static radius in centre Y and
  left the radius at zero. Use the corrected StaticShape conversion
  for spheres and poles. Check each sphere from 1 m away along +Z.
  The native static ray travels 0.864 m and a narrow query at the
  reported rim overlaps the same sphere.
- **Scripted boxes.** After unloading record16a and restoring the
  room, `load animation 16.1` waits 1000 ms, then requests physics for
  frames 16 through 22 with weight 6 and zero initial velocity. The
  visuals are spheres. Opcode 205 at 793b3 creates `C_public_physics`
  (type 32 at 7fec5), calls InitBox at 79471 and adds a temporary actor
  at 79484. The seven balls therefore start as ordinary scene models.
  This provides no evidence of a playable pool game.
- **Ordinary props.** 7,682 base actors use `C_box_new` (35). All have
  the box flag set even though the class also has a wheel option. The
  sole uncommented `phobj_impuls` line found in the base programs is
  the prison railing action. Opcode 349 checks for type 35 at 7d4ca.
- **Port window supports.** `pr_tyck.box07` and `pr_tyck2.box07` each contain
  a commented-out physical object request with weight 100 at line 10.
  The active commands wait for a hit, hide the bar, emit particles at
  two points and operate the corresponding door actor. Live views in
  slot 380 show thin diagonal braces under raised wooden shutters on
  opposite ends of one warehouse. Each moving box measures roughly
  1.47 m by 6.8 cm by 5.6 cm. From (-1888, -1.38, -741) facing
  (-0.852, 0, -0.524) the native camera ray hit pr_tyck2.Box07 at
  8.365 m. Guards can shoot the player there.
- **Church bucket.** The detector on `2bucket.Object01` waits for a
  hit, requests a box with weight 20, waits 900 ms, enables `kybl`,
  waits another 1000 ms and sets the worker's energy to zero. The
  script does not check for a bucket hitting the worker. The 1.9 s
  figure sums the explicit waits and excludes command processing time.

## Dormant mechanisms and unusual scripts

- **Seagulls.** No actor of type 23 appeared in the base or difference
  records. The engine can create a flock. At 1aa102 it requests
  `racek.i3d` and at 1aa553 the loop checks for five birds. A shot
  selects a bird and sets the falling state at 1ab014. On contact the
  AI calls NewExplosion at 1a7923 with range 5, power 5, damage false,
  large effect and smoke enabled. This is a visual and sound effect.
  The named model uses eight triangles. A different model, `gull.4ds`,
  has 300 triangles and wing joints. Two bird animation sets, `raceklet`
  and `racekplch`, contain wing tracks. Their presence does not link
  them to the eight-triangle model. The `racek1` through `racek4`
  frames in both port scenes are sound emitters with type 5 programs.
- **Bending scenery.** Type 29, `C_scatter`, has no base or difference
  placements. GameInit at 19e770 can scatter copies of up to seven
  child visuals over the ground. Line and sphere tests can apply a
  horizontal impulse and the AI at 19e3b0 restores the upright pose
  with a damped spring. What scenery it was intended for is unknown.
- **Guard radio.** `rozhovor_bouda` begins with a developer comment
  explaining it was abandoned and immediately turns itself off.
  Seventeen talk calls remain, with IDs 18950004 through 18950020,
  including eight calls in a branch that tests the radio signal.
  `Guard_bouda` still attempts to reactivate it. SetActState at b770
  ignores requests once the state is 2. None of the 17 numbered WAV
  or DAT filenames occur in the catalog and the EN and DE text tables
  lack those IDs. The radio switch has its own program. An unused
  arrival detector in `mise18-mesto` also refers to an earlier version
  where the companion drove.
- **Clocks.** At 17aa33 the clock reads Windows local time for the
  starting hour and minute, then advances with the simulation. Only
  the menu model includes a second hand. The minute rollover at
  17a8cb increments the base hour angle by 15 degrees while the minute
  contribution spans 30 degrees. The hour hand should therefore fall
  15 degrees behind at each rollover. This follows from the arithmetic.
  No hour-long test was run.

## Vehicle and racing files

**The chase truck.** The one type 36 record in the 79 scenes is
`truckmorph00` in the return drive from the farm. No difference file
adds another. It creates `C_car_ex`, identified at runtime as a car
with subtype 3. The 200,788-byte model has five `~DCC` box markers
and one `~DCS` marker for standing in the back. See the lookups near
36529 and 366ba. All three uses of `human_entertotruck` in the base
scripts belong to this chase. The supervisor uses it to place the
passenger on the truck and remove him. The alternative exit is in
`ujel`. With dynamic collision active, Update compares the truck's
tilt from vertical with 0.785 radians at 358c2. Above that angle it
throws riders off to a randomly chosen side. The damage argument is
zero up to 3 m/s, then (speed minus 3) times 3.6 at 35a3b to 35a46.
This concerns riders in the back, separate from the cab's seats.

**Cars outside the lists.** The final three entries in
`tables/vehicles.bin` each contain one
4,385-byte configuration. The table fields below are the nominal engine
power and percentage parameters before the game applies any tuning.

| Model | Nodes | Mass (kg) | Power (kW) | Power percentage | Forward gears |
| --- | ---: | ---: | ---: | ---: | ---: |
| `toyota00` | 40 | 1,400 | 200 | 80 | 4 |
| `xedos00` | 44 | 1,000 | 130 | 80 | 4 |
| `brouk00` | 62 | 1,300 | 300 | 50 | 3 |

All three have meshes, wheels, seats and separate material maps. They
are absent from the model lists in `carindex.def`, `carcyclopedia.def`,
`world.cars` (81 entries), base scene placements and difference model
records. The conditional shadow preload still requests `xedosS.i3d`,
`broukS.i3d` and `toyotaS.i3d` in succession at 1b9961 to 1b9989.
The corresponding .4ds and .6ds shadow files are missing from the
catalog and game file service. The same check for `alfaS` returned
both files. Drivability has not been tested.

The separate `9motorka` model has a sidecar, two seat nodes, steering
and four named wheel meshes. WHL0, WHL1 and WHR1 each use 76 triangles.
WHR0 uses one. The two rider clips `motorka stativ` and `motorka volant`
have 19 tracks each, lasting 240 and 480 ms. There is no matching
`motorka` record in the 89 vehicle configurations.

The racing menus, 11 circuit definitions and four championship definitions
survive. The series contain 3, 3, 2 and 3 rounds and each defines seven
opponents, laps, class filters and a bonus car. The scene catalog includes
`mise06-autodrom` and lacks the ten listed race folders `trat01` through
`trat10`. All 11 circuit preview BMPs and ten numbered TGA files remain.
The fourth series points at English text 446, a round label. Hf1 references
the two definition files at 15a91b and 15a5b2. The table data does not
establish a complete championship mode. Multiplayer menu definitions for
IPX, TCP/IP, modem and serial connections also remain. No network play
was tested.

## How to verify

1. Enumerate the Hf1 host's archive catalog, then use `files.read` with
   `game=true` to resolve the actual files. The catalog yielded 36,314
   names. No game files were extracted to the source tree.
2. Walk the declared scene chunks as in the [base count](game.md#hf1-villa-chair-and-explosion-occlusion).
   The 79 scene files total 218,413,116 bytes with 13,631 actor records.
   Read the program payloads of global scripts, detectors and entities.
   This yielded 176 global and 3,703 attached records including empty
   programs. A command in a program does not prove execution. The scan
   counts the source in these files before runtime script patching.
3. In the 92 difference files, read the root chunk 1234 by its declared
   length. Fourteen files have trailing bytes. Frame records (100) can
   reuse names. Frame actors (200) and separately bound actors (400)
   give 1,178 and 190 additional actor records.
4. For the 92 recordings with magic 0x1631, skip the 0x60-byte header
   and animation names. Read 0x6c-byte actor entries. Verify frame name,
   type at +0x60, record sizes, and block bounds. The type 9 poses start
   after the 8-byte block header. The remaining `record10e1.rep` uses
   0x1630 and has three human-labelled entries. It was kept separate.
5. Check the names and geometry with `model.info` and compare against
   the Hf1 executable and the local Mafia-RE reference, especially
   Mission.cpp, C_program.cpp, C_recorder.cpp and the actor implementations.
   The local survey plates use the SDK's ModelOpen, ModelNodes, ModelMesh
   and ModelMaterials with independent orthographic projection and lighting.
   Their individual scales differ. The game session stayed on the villa.
