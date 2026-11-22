# Dog physiology and railway passengers

The port implements its quadruped rig in `mafia-ragdoll-mml/src/dogs.cpp`. The archives contain two named dog assets, `models\pes02.4ds` and `models\pes03.4ds`. The actor's frame name can be `pes`, `pes2` or another mission name regardless of the asset. The Motel Clark dog uses `pes03.4ds`.

| Native function | 1.2 | 1.0 |
|---|---|---|
| `C_dog::Hit` | 4352A0 | 47BDD0 |
| `C_dog::AI` | 4356E0 | 47C210 |
| `C_dog::ChooseAction` | 436CC0 | 47D7F0 |
| `C_dog::SetAnim` | 4375B0 | 47E0E0 |
| `C_blood_manager::AddBlood` | 412140 | 5AE2A0 |
| `C_railway::AI` | 488140 | 4D9070 |

`C_dog::Hit` deducts HP at +D0, chooses action 0E or 0F and prepares the native animation. Its blood burst calls the blood manager at `C_game + 2D90` when the mission gore field (+9C) is positive. The SDK's `EmitBloodImpact` calls that same effect with a point, velocity and amount. It has no actor or damage argument. The port uses it for shots on dead simulated dogs. For a live dog in physics it calls the normal damage handler instead.

The dog can have negative health while its native AI action has moved away from 0F. This happened after a temporary native dog was hit in open water near the Little Italy embankment. The rig follows health for liveness. While a rig is active, the mod holds locomotion and lets action 0F complete and perform native cleanup. Positive health and a supported, settled body allow the native `Dstand.i3d` transition.

`C_railway::GetActorSpeed` multiplies the carrier's forward by the signed speed at +D4. The port starts a rail passenger with that speed along its own carriage axis. The native root and bone transforms are restored after a mod pose write. This keeps the native railway code's passenger pose independent of the simulated one.

The native signalling state 10 needs a corresponding signal target. Forcing the state on an arbitrary route produced an access violation in 1.0 at `C_railway::AI+0x11B9` with the physics mod unloaded. The motion fixture uses the normal route controller and changes only the lab actor's initial speed. The original diagnostic output and subsequent runs are under `build/ragdoll-completion-0141/`.
