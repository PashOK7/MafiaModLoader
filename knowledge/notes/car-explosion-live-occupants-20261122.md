# Live occupants in a car explosion

## Reproduction

On Mafia 1.0 and 1.2, seat live NPCs `civil15` and `civil19` as driver and front passenger in a stopped Bolt-Thrower (`thunderbird00.i3d`). Use the native mission command `car_explosion 0` with the car in actor slot 0. Compare a run with the ragdoll mod unloaded to one with 0.1.46 loaded and the car within pose tracking range.

With the mod unloaded, both charred characters remained seated below the roof in the captured view. With the mod loaded, a head protruded through the roof on 1.0 and a hand and forearm protruded on 1.2. In the 1.2 capture the debug colliders and the rendered limbs occupy different positions. The four screenshots and sampled actor state are in `build/car-explosion-live-occupants-20261122/`. The fixture covers front seats in one car and confirms roof clipping. Side-panel clipping was not measured.

## Native transition

| Function | 1.0 | 1.2 |
|---|---|---|
| `C_car::CarExplosion` | `0x468BC0` | `0x421D60` |
| `C_human::EineMeineKleineAutoInLuft` | `0x4AAB10` | `0x58A5A0` |

`CarExplosion` first calls `C_game::NewExplosion` with force 200 and radius 10 m. In the controlled run its damage events still report both seated occupants alive. The car routine creates a separate wreck (`thunderD.I3D` for this car), then the human routine reparents the human model frame to it, assigns the wreck to `C_human +0x98`, changes the model in place to `ohorelec01.i3d` and applies the final frame of a seat-specific death animation (266 and 267 for the two front seats). The host emits `CAR_EXPLODED` after the native call returns. `HUMAN_DIED` and `VEHICLE_LEFT` for the old car follow in the tick scan. The human actor and model root keep their addresses. In a second run with physics active, 19 of the 20 sampled pelvis, neck, spine and hand frame addresses differed across the conversion. A reused address does not establish that the frame survived the model replacement.

## Port handover

`OnExplosion` sees bodies that already exist in physics. In the first enabled run it reports zero thrown bodies, then both burned occupants enter Jolt 18–20 ms later through `TrackPoses`. Their log identifies the previous tick as the start pose and shows the new wreck as the seat carrier. `Ragdoll::Init` also takes the frame handles directly from that pose snapshot, then `Apply` writes to the stored handles. The host rejected a write to an invalid LS3D frame after the handover on both builds. This leaves the new skin with partly native bone transforms while the shared root moves with Jolt. The follow-up 1.2 run logged caught access violations and continued responding. No process exit or fresh crash dump was observed.

## Fix and verification

The port resolves the current frames before starting a rig. Prior transforms and velocities are eligible only while the bone frames and their root parent match. When the game installs the charred model, a newly dead occupant starts from the native seat-specific death pose in the wreck. The native occupant loop also chars dead occupants that still hold a seat. After `CAR_EXPLODED`, the port rebinds such a body and moves its Jolt parts, velocities and seat anchor into the replacement carrier's coordinate system without restarting the rig or applying its blast again.

The wreck's cabin collision uses the rendered panels visible from the seating area. Each selected triangle is replaced by a solid backed outward, following the original contour. In the world fixture a test part stopped 10 cm outside the old two-sided wall and 12.5 cm inside the backed panel. In both cases the control part crossed the neighbouring opening.

The six in-game fixtures in `build/car-explosion-handover-0147/` cover three scenarios per build. Both mixed tests proved the original rig serial survived the blast. All twelve occupants used the charred model and were attached to their actual wreck. The fixtures check front seats in a stopped car. A corpse lying loose with no native seat does not go through this native model conversion.

The 0.1.47 visual comparison removed the reported Bolt-Thrower head and arm protrusion through the roof and the large limb protrusions through the Masseur Taxi doors. A small dark edge at the taxi sill is still visible with simulation in the far-side view. The comparable native captures lack that edge. The fixtures do not certify skin-level clearance at the sill.

## Traffic drivers

The next owner capture was a different native path. The traffic manager's car `0x0F807E50` had a dead driver model `0x1B698B70` and ragdoll serial 820. Explosion event 1824 and completion event 1825 were followed by a live wreck actor, `0x1A034620`, with `fordV8road.I3D`. The traffic model and simulated occupant were absent, and the engine never emitted a human death or seat transfer for the driver. The retail car explosion loops over seats containing C_human actors. Pooled traffic occupants only have frames and their roster entries leave with the traffic car.

The port remembers nearby registered wrecks at the pressure callback and identifies the newly registered wreck at completion. Both car-explosion implementations set the wreck flag at `C_car + 0x65`. A unique new wreck supplies the new cabin. The charred model uses the standard owner-scoped prop service, transfers the existing Jolt rig and does not depend on the discarded traffic roster. If completion supplies no unique wreck, the charred rig stays in world space. A body seated in the source car receives the cabin's movement and contacts, while the free-field blast remains available to outside bodies. The replacement model's joints use both the position and orientation of the old rig to account for different local bind offsets.

The baseline disappeared in both builds. Version 0.1.48 preserved the body serial with its charred model visible and still parented to the replacement wreck. The two measured handoffs moved the pelvis by 0.121 m and 0.255 m in cabin space through the initial response. The drawn neck agreed with the physical joint to the reported 0.1 mm resolution. See `build/traffic-explosion-0148/` for the owner snapshot, native replay logs and screenshots.

## Frozen silhouette in the blast scorch

In the next paused owner capture, hiding the charred driver and the wreck separately left the translucent figure visible. Hiding the anonymous `PROJ` frame at the blast center plus 1 m in Y removed it. Restoring that projector reproduced the original frame byte for byte. The driver remained visible in the wreck.

`C_game::CreateTrackEffect_Grenade` (1.0 `0x5ED920`, 1.2 `0x5B1CA0`) creates a dark projector and locks its receivers. The first render clips the receivers into world-space vertex buffers, including skinned and morphing meshes. Subsequent renders reuse the clipped geometry after a character moves. The rifle impact, blood and headlight projectors use other entry points. The ring-cursor access in the separate growing-track tick does not run for this effect.

The loader bakes the blast projector as soon as the factory returns it. LS3DF's native hierarchy visitor skips deformable visuals during this bake. It retains ordinary static meshes, including meshes under model frames. A short static ray extends the projector depth only for nearby dry ground. In the owner's capture the 1.45 m stock volume ended at Y −4.722, 18 cm above the road. Re-baking the same projector yielded eight scenery vertices, removed the airborne silhouette and showed a dark stain under the wreck while the driver remained seated. See `build/traffic-projector-0149/` for the original, repaired and projector-off frames.

The raised-blast fixture passed four checks on each build. At the same projector transform, the fixed vertex count matched the count with the charred model hidden. The stock collection with the model visible added character vertices in both builds. The original 0.1.48 traffic-driver rig survived the full native explosion in both labs.
