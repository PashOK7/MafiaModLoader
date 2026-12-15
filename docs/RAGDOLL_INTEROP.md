# Ragdoll interoperability with MafiaModLoader

This source audit covers the ragdoll through v0.1.71 and the current loader interfaces. It identifies
shared extension points for a future VR mod. It does not certify an OpenXR runtime or a headset.

## What already goes through the loader

- The ragdoll is a native MML mod with loader-owned hooks and subscriptions. It uses mission, damage, vehicle
  explosion, save/load, frame and destruction events. The SDK supplies scenery, vehicle meshes, bone posing,
  custom file overlays and the presentation camera.
- The loader dispatches `RENDER_BEGIN` and flushes poses before drawing shadows, auxiliary scene views and the
  main view. `RENDER_END` runs after those draws. The ragdoll prepares the pose before these draws, and its
  temporary dog/render changes are restored at the end. This gives the existing `scene_view` stereo example
  a shared pose lifetime for both eyes. The stereo example already accepts asymmetric projections.
- The mod owns its Jolt simulation, constraints, extraction policy, grip selection and tunables. These can
  remain mod policy as their engine-facing inputs become shared services.

## Gaps and proposed SDK work

1. **Competing camera overrides.** The SDK now has prioritized, owner-scoped `camera_provider` and
   `camera_action_capture`. A declined camera or a disappearing owner falls back to the next eligible
   provider. Ragdoll 0.1.60 uses the new API at priority 0 and releases its input while another provider
   draws. Older hosts still use its legacy camera and input path. Two-provider and legacy-host runs
   passed on both builds. Recovery anchors, tracked view, controller aim and sound listener remain
   distinct integration points for a VR client.
2. **Vehicle and rail interactions.** Ragdoll v0.1.61 uses the shared player-car interaction filter and the
   SDK's native entry, pull and reservation operations. The mod owns obstruction policy and physical
   extraction. Ragdoll v0.1.62 also consumes synchronous transport occupant death and driver model
   clone events. Its roster snapshot is revalidated by the SDK. Version 0.1.63 uses
   shared carriage selection, cabin collision, track speed and native passenger attachment and exit.
   Both builds passed the SDK and end-to-end recovery fixtures after the host refreshed skeletal
   caches following the native railway link.
   Version 0.1.69 uses the shared road seat snapshot, traffic classification, and
   pose-preserving attachment and relocation.
3. **Damage and pose ownership.** Versions 0.1.64–0.1.66 use shared transport shot events, projectile trace
   providers and dog damage and AI services. Version 0.1.68 also uses shared pedestrian
   movement filters and paired car hit callbacks.
   Document how multiple hit/pose providers compose, and expose a read-only posed actor/body query if a VR
   consumer actually needs it for hands or interactions. Normal rendering already consumes the posed world.
4. **Per-view player visibility.** The ragdoll hides Tommy's model when restoring the native first-person
   railway passenger state through `frame_set_on`. A VR client can override that native visibility
   for its own views through `frame_view_on`. The frame is restored after each draw.
   Two auxiliary views and the main view passed the visibility test in both game builds.

## Native scope

The 0.1.71 source uses the public host table for actor, dog and pedestrian state, track
timing, vehicle impulses, wheel identity, frame scale, props and collision. Its game-build
check reads the loader's result. The mod's engine integration no longer depends on its own
memory layouts, entry points or native hooks.

## Controller grips

The ragdoll mod publishes `ragdoll_grip_provider` on hosts with the new service. `TRACE` and `GRAB`
use the simulated body's surface and clip the search through the native world. A world ragdoll
whose physics has started can receive up to two point constraints from the same client. Seated or
extracting ragdolls stay with the native extraction policy. The client sends each target as a
world-space position. The anchor moves at up to 6 m/s. A jump of more than 1.25 m between targets
or 250 ms without a new target releases that hand. On the final release, the provider can apply a
bounded correction toward the supplied hand velocity.

`GRIP_STATE` returns the held surface and, when there is one within 1 cm, the deepest nearby
external contact on that segment. It includes the contact point and a normal toward the body.
The mod removes the constraint and anchor when its body leaves the simulation. The host identifies
clients and cancels their grips at unload or fault. It also removes a disappearing provider before
any new call can reach it.

The repository's test client uses synthetic analog input and two asymmetric `scene_view` cameras.
It observes both textures in a common pass and uses the same service a hardware client would use
to move a ragdoll. OpenXR swapchain submission, physical controller tracking and headset audio
listener calibration remain device-client checks.

## Physical dropped inventory items

The loader observes the native drop and the handoff to its pickup registry. A Jolt owner can
request that handoff as soon as the area is ready for physics. The original model and inventory
record stay in the game and retain their token across the handoff. The loader updates the model
and the native pickup position whenever the simulation or a controller writes a pose.

The ragdoll mod cooks the pickup's visual triangles through the shared rigid path. It takes
the initial pose and both velocities from the same native flight sample. A brief initial contact grace period lets the
drop leave the animated hand. The body then meets scenery, cars, people and other Jolt objects.
The provider excludes its own visuals from the static scenery cache.

A controller can temporarily drive a held item's pose while the simulation retains ownership.
The Jolt body follows as a kinematic body and resumes dynamic motion on release. The native
inventory API can collect a specific token with its remaining rounds. To exercise the contract
with synthetic controller tracking, run `python tests/game/run.py dropped_items` with the SDK
test probe installed in both labs. See [Dropped inventory items](MODDING.md#dropped-inventory-items)
for the C, C++ and Rust contract.

## Physical model paths

For solid contact, each closed convex component uses one hull. The cooker partitions a
closed concave component along its model face planes and verifies the combined volume of
the resulting convex cells. Open components and explicitly requested shells use thin contact
surfaces. The shell merges adjacent near-planar triangles when their union fills its convex
outline. The shared solver uses a 1 mm penetration tolerance for thin surfaces.
Dropped inventory, SDK props, native physical objects, `C_box_new` props and native
breakable fragments use the solid-contact cooker. Native handoff requires a registered
moving primitive, finite positive mass and prepared scenery coverage. Their game poses
follow the solver through flight, contact and sleep. A broken phone
booth keeps the fragments created by the game. Each piece enters the same Jolt world as the
other pieces and the ragdolls, with a collision shape cooked from its own model.
Fracture requests a fresh scenery scan before the first solver step of its
loose pieces. The rigid provider also retires a cached stationary body when
its visual enters the moving set.

Tommy's stock on-foot movement queries the shared Jolt collider of each SDK and adopted native
scene prop. Native movement resolves the selected planes for blocking, sliding and support.
The provider applies a bounded impulse at the actual contact point when Tommy pushes a movable
body. Small debris and inventory pickups remain outside this walking query.

The provider traces shots against the visual triangles of these loose props. Ordinary physical
props receive the same impulse per point of bullet damage as Mafia's native physical actors.
The provider uses the native dropped-object shadow policy on adopted frames. Their original
shadow receiver modes return when the provider releases them.

The Colt 1911 and Thompson detach their native magazine on the weapon's reload animation cue.
The provider adopts the detached actor and cooks its visual mesh. Ejected brass and shotgun
casings use the two original casing models and take their starting velocity from the native
ejection. On acceptance the loader hides the native pool frame and retires the actor. When the
engine ejects into that slot again, the loader restores visibility before the new ejection is offered
to the provider. The engine can therefore display and simulate the casing if the handoff fails.
New solid Jolt contacts also drive spatial impact sounds. Casings use their original
surface-dependent sounds and dedicated three-voice pool. Dropped inventory retains the sound
profile from native flight. Adopted native actors and SDK props use a separate bounded pool
and the native rigid impact table. The provider reports the strongest new hit for each body
in a step and leaves resting contact silent.
The casing provider fits a cylinder to each original casing model. Contacts between casings and
projectile queries use that same cylinder at its current physics pose. Side contact with a
supporting surface supplies resistance to axial rolling. The native casing mesh is retained for rendering.
The host retains transferred casings until mission cleanup or provider unload. Detached
magazines retain their 45-second lifetime and separate cap of 24.
The ragdoll hotkey Ctrl+Shift+F9 places 50 brass casings at rest in a 20 cm cube
centred three metres along the camera's aim. They accumulate alongside
ordinary ejections in the same simulation.

With `ground_contact_trace` enabled, `ragdoll.dropped_items` includes the
first and deepest rigid contact against a ragdoll. The casing floor trace
reports loss of support after a vehicle contact and compares the native and
Jolt road queries. `ragdoll.static_floor {at: [x,y,z]}` compares the two
vertical queries below a point while the solver is running.

Road vehicles use one convex proxy for each moving model part and keep the native wheel
identity and contact path. The cabin uses its own interior collision and railway carriages
use a two-sided kinematic mesh. The game drives the vehicles and holds their native effects
and scripts.

Projectile rays use the original model triangles. Rigid items receive the impulse in the
projectile direction at the hit point. The common response policy supplies impulse limits,
soft-accessory rebound, blast response and contact behavior with animated people.

The skeletal path groups the rest model's weighted triangles by simulated human or canine body part. Separately
simulated attachments can be excluded from this binding. The projectile surfaces follow the segments.
The model-contact solver uses convex hulls per segment, with anatomical shapes where geometry
is unavailable. The ragdoll setting `jolt.modelcontact=0` selects anatomical contact for comparison
on new human bodies.
Faces across a joint currently follow one segment.
A living human's native hit and damage policy remains in the engine.

Ordinary humanoid deaths and posed models placed by mission authors share the skeletal
solver and projectile surface. A placed model has no native human life cycle. The
ragdoll queries visible nearby model actors through the SDK and adopts a supported,
stable lying rig. Hiding or replacing its model or overriding its bone pose gives
control back to the mission. If a normal dead actor's skeleton is temporarily
unavailable, the mod retries and checks immediately when the model changes.
