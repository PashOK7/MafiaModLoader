# Native dropped inventory items

`C_human::DropOutItems` constructs a `C_drop_in_weapon` from the actual inventory record and the
weapon model. Its initial physics call uses the model's hierarchical bounds. The dropped actor's
model is at `+0x68`. The item ID is the low 16 bits of the first word of the 16-byte `S_GameItem`.

| Landmark | 1.2 | 1.0 |
|---|---:|---:|
| `C_human::DropOutItems` | `0x57FAA0` | `0x49FFF0` |
| `C_drop_in_weapon::GameInit` | `0x443870` | `0x48A360` |
| `C_drop_in_weapon::Update` | `0x443660` | `0x48A170` |
| `C_drop_in_weapon::GameDone` | `0x443950` | `0x48A440` |
| `C_drop_in_weapon::ActStateChanged` | `0x4436C0` | `0x48A1D0` |
| `C_actor::SetActState` | `0x406DA0` | `0x44C750` |
| `C_using_object::AddObject` | `0x55DD60` | `0x61BB30` |
| `C_using_object::DelObject` | `0x55DF10` | `0x61BCE0` |
| Return from registering the flying item | `0x443942` | `0x48A432` |
| Return from registering the same item after settlement | `0x44381B` | `0x48A32B` |
| Return from registering a saved pickup | `0x55ED98` | `0x61CB68` |
| `G_Inventory::Insert` | `0x6092B0` | `0x55B2D0` |
| `C_human::ChangeWeaponModel` | `0x57EC20` | `0x49F180` |

The flying actor embeds its pickup record at `+0x39C` in 1.2 and `+0x3C0` in 1.0. The regular
Action search can reach that record during flight. State 1 retires the native moving object and
replaces its record with a heap-owned record for the same frame and ammunition. The old record
is removed before the new one is added, so the host keeps the token across both calls. State 2
removes the flying pickup.

The registry is at `C_game + 0x29EC` in both builds. A pickup record has the search position
at `+0x00`, a squared reach at `+0x0C`, a null transform at `+0x10` for world position,
ownership flags at `+0x14`, the model and optional actor at `+0x18/+0x1C`, and the item at
`+0x28`. The native update stores the model origin plus 0.4 m vertically as the search position.
The game's save reader creates another native pickup with flags 3. Those flags let the game
unlink and release the frame and free the record on removal. The last word of the pickup's
`S_GameItem` points back to its record and is cleared for insertion into the player inventory.

The model's native local bounds are at frame `+0xB0`. `C_PhThing` uses linear and angular vectors
at `+0x220/+0x22C` in 1.2 and at `+0x1E0/+0x1EC` in 1.0. The host requests the native state-1
handoff before an external simulation writes the pickup pose. This keeps only one simulation
active for the item while retaining the engine's save and pickup paths.

`C_human::DropOutItems` sets the rigid impact group on the flying actor before GameInit.
`C_PhThing::Update` (1.2 `0x45A7A0`, 1.0 `0x4BF260`) uses that group at actor offset
`0x348` / `0x308` and the target's collision material to select a sound ID at
`materials[material] + 0x130 + 4 * group`. The actor's native sound frame is at
`0x338` / `0x2F8`. The stock lookup calls `C_sound_table::ConstructSound` at
`0x55F820` / `0x61D5F0`, with the table at `0x646F50` / `0x6F9720`.
The loader captures the group before retirement and uses the same lookup on
solver impacts. Saved pickups have no flying actor and recover the original
group from the native inventory ID.
