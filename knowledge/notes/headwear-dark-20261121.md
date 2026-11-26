# Dark loose headwear near a car

On 2026-11-21 the owner reported an intermittent black loose hat in Mafia 1.0. The screenshot crop at x 104–153 and y 231–292 contains 587 pixels of RGB (0,0,0) and many near-black pixels. The nearby roof remains lit.

The frozen owner's process (PID 28612) was still running ragdoll 0.1.35. `IGraph::ProcessWinMessages` was in the window inactivity loop, so the game-thread prop query timed out. Bridge-thread reads still worked. The ragdoll DLL matched the local PDB by hash. Its detached table held two props. The prop in view was `rdhat_freegang01_lined_prop141` at `(-1757.910, -4.464, -95.539)`. Its position matched the physical frame's reported position. Its root was a model (type 9), its child a visual (type 1), and its parent was the scene's primary sector. The camera was at `(-1754.945, -3.041, -95.213)`, looking towards the hat. The second hat was more than 80 m away. The exact camera-relative car mesh, hat rotation and draw buffers were unavailable after the owner changed scenes.

Release and flight contacts in the port only affect motion and logging. The prop uses the game's own model and vertex lighting. `PropPlace` asks the scene to place it into a sector, and `I3D_object::m_AddFGroups` prepares lighting from that sector's lights and the visual's mesh material. The recorded parent rules out a model attached to the vehicle. These facts do not identify why the original pixels were dark.

In the lab at the same x/z coordinates, compare the same detached model at three rotations and three heights, above the lab car and again with the car moved away. Run the same fixture in both builds with the normal labs' wrapper and again with native Direct3D 8 on 1.0. All 54 rendered cases have zero black pixels (maximum RGB channel at most 5) among the pixels changed by the hat in the central comparison region. Median maximum-channel intensity is 37–74. Partial intersection changes the visible outline. This excludes car proximity alone in the tested set. The exact failure remains open. Draw telemetry for the original black frame would need the visual, material, lighting inputs and rendered vertices.

The existing engine option **Suspend when inactive** is `LS3D_setup[0x1F]` on both builds. `InitSystem` maps it to IGraph flag `0x20`. LS3D's native activation handler then sets its sleeping byte when focus is lost and its message pump sleeps before returning to the game loop. Both actual registry values were changed at the owner's request, keeping every other byte. Three running configured copies had the same option cleared, and both restarted lab builds were observed progressing in the background. Mission pause via the game menu is separate.

The local fixture, screenshots and registry value preimages are in `build/headwear-dark-20261121/`. Lab wrapper and mod manifest changes were restored.

## Second paused capture

The owner reproduced the problem elsewhere in `freeitaly` on Mafia 1.0 with native Direct3D 8. The car's frame is named `TomyhoAuto` and its actual model is `Models\phantom00.i3d` (Phantom). The nearest loose prop, `rdhat_freegang01_lined_prop63`, was at `(-2090.068, -4.588, 44.890)` under the primary sector. The car was at `(-2089.645, -5.799, 45.884)`. The vehicle-relative pose was different from the first report.

The hat crop at x 510–545 and y 342–370 had 361 pixels of RGB (0,0,0). Rebuilding the native vertex lighting left the crop byte-identical. Temporarily hiding the car meshes also left 361 black pixels and the car shadow remained visible. With the car and hat in place, calling the game's `C_car::ShadowCarOn(false)` (1.0 `0x471090`, 1.2 `0x429BB0`) for that car alone removed all 361 black pixels. One hat pixel changed from `(0,0,0)` to `(41,42,38)`. The shadow was switched back on and its flag verified. The original black patch did not reappear immediately in the paused frame after restoration. This test identifies the Phantom's native fake-shadow path as the cause in the second capture. Other car models may share it.

The original and comparison frames are `owner-second-original.png`, `owner-second-relit.png`, `owner-second-no-car.png`, `owner-second-car-shadow-off.png` and `owner-second-shadow-restored.png` in the local evidence directory. The restored frame stayed pixel-identical to the shadow-off frame while paused. The intended fix should preserve the ground shadow and keep ordinary lighting on the loose hat.

Both LS3D builds select receivers with visual flag `0x200` in the shadow processing routine (1.0 `LS3DF+0x50B60`, 1.2 `LS3DF+0x53280`). `I3D_visual::SetShadowMode` at vtable byte offset `0x54` clears that flag in mode 0. The owner hat's visual reported mode 1. Stock `C_actor::NoShadowFrame` applies mode 0 to mesh children, including the models for dropped inventory items. Selecting mode 0 only on the loose hat is a candidate fix using the same engine path.

In both wrapper labs, `world.cars` identified `phantom00.i3d` as Manta Prototype (id 41). The taxi variant is `phantomtaxi00.i3d` (Manta Taxi FWD, id 81). Spawned id 41 and checked the same hat around the recorded car pose and at eight positions near its ground shadow. The caster toggle changed pixels around the car, but the hat did not turn black in this recreated scene. The per-visual setter worked in both labs and was reverted. Its effect on the original failing case remains unverified. Closed both lab instances after the comparison, with the existing manifests and wrappers still installed.

The owner separately reported that worn headwear remains visible when the close third-person camera hides Tommy. Reproduce and address that case separately from the loose hat's shadow.

## Receiver policy installed in ragdoll 0.1.49

The owner reported the darkening again on 0.1.48. Two other detached models in the active process, `civil53` and `civil17`, still had the native shadow receiver flag. The earlier work had identified the Phantom's shadow and tried the receiver setter in the labs. The supported mod had no receiver policy at detachment.

The shared headwear release now calls the game's `C_actor::NoShadowFrame` on the newly created loose prop before the first render. Both builds use this routine for dropped inventory. It clears only the native shadow-receiver bits on the prop's visual subtree. Native lighting, texture projectors and vehicle shadow casters keep their own state.

Both labs verified the receiver state on five headwear models detached through normal play. The full headwear suite and the worn-cap visibility test passed in both builds. In the static Phantom comparison the original darkening did not recur. Toggling the Phantom's shadow separately still changed the ground in both labs with the fixed receiver state active. Render captures and installation preimages are in `build/headwear-shadow-0149/`.

The tested 0.1.49 DLL was hot-reloaded on Mafia10Fixes PID 22016 as generation 2. The blast-scorch host and the owner's persisted mod settings retained their verified hashes.
