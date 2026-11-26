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

The first integration gate can use two asymmetric `scene_view` cameras and a desktop view with one active
ragdoll. Compare frame/actor identity and world poses in both eyes, then exercise competing camera owners.
Physical headset, controller aim and audio listener checks follow when there is an actual VR client.
