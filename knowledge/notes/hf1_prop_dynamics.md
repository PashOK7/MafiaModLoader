# Hf1 physics providers and debris

The observations below apply to the pinned Hf1 executable. Addresses are
hexadecimal RVAs in Game.exe. Layout offsets are also hexadecimal.
See `ports/hf1_prop_dynamics.cpp`, `host/props.cpp`, `host/prop_walk.h`
and `tools/engine_lab.py::verify_profile`. Mods use the public SDK only.

## Native bodies

Public physical objects, breakable fragments and the physics base use
vtables 236a28, 232e28 and 23a6c8. Follow their slots 13, 14 and 26
through the wrappers to step 63320, update 69180 and GameDone 64230.
Keep actor lifetime, the mission and save participation with the game.
After CREATE succeeds check the same actor and frame are still present
before erasing the OBB at e0 from the collision grid (1d2200, cell at f8).
Suppress integration for accepted actors only. Forward external impulses.
A refused CREATE leaves the original physics active and can be retried.
A script can attach a physical object to a frame created by a mod.

The engine reads mass at 258, linear velocity at 268, angular velocity
at 274 and the impact sound group at 394. Hf1 inlines the pose refresh.
The 69497–6964b path writes the world and inverse matrices at 154 and
194, the rotation parts at 1d4 and 214, the centre at ac, position at
30 and the basis at c8, d4 and 3c. On withdrawal refresh the pose,
clear both idle timers at c4 and 374, put the OBB back with 1d2520
and wake a sleeping actor. On destruction release the transfer once.
Keep the original receiver modes and release the temporary visual
references on withdrawal, destruction or mission close.

## Walking

The slide loop at 1e4a40 uses three sphere tests. Their return sites
are 1e4b5b, 1e4bcb and 1e4c2f. The native squared distance lives at
27dea8. Use the same three-sphere comparison as the retail builds.
Only the player's outer movement call has a current walk scope.
A winning mod contact needs a controlled frame, a finite point and
an opposing unit normal. Compare the distance limit before committing
the returned centre, plane and squared distance. Deliver TOUCH once
per selected frame even when the final movement plane is the floor.

## Ejection and sound

The two ejection paths call actor insertion before returning to 1bffb3
and 1bfe4f. Record the actor chosen by the game. A reused slot can skip
initialization. Transfer on its first step at 36b20 when direction 98,
speed a4, vertical adjustment a8 and variant 190 are available. Hide
and retire the original only after a provider accepts the replacement.
Leave the native step intact on refusal. The reload magazine returns
to 19673a. Limit adopted magazines to 24 and retire them after 45 seconds.

A 170-byte material record contains the brass and shell sound indices at
28 and 2c and rigid groups at 130. The casing path uses three native
voices at 2738e0. Other contacts have eight separate voices. Respect the
engine camera distance gate at 22ef28, start the table sound at 164e00
and place the voice in the current sector. A successful call indicates
that a spatial voice started. It does not measure speaker output.

## Reproduction

Run `tests/game/hf1_compat32.py` with `--native` and `--win32` separately.
The `--dynamics` case transfers a scripted object, steps the player
toward it, returns it to Mafia and checks batch rollback and impacts.
The `--casings` case fires and reloads a Thompson, fires two pump
shotgun rounds, checks a controlled weapon impact and reloads the mod.
Both tests run from the registered Hoboken free ride.
