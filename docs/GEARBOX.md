# Driver transmission SDK

Use this API to implement an H-pattern shifter, a sequential box or a custom
automatic shift policy. The mod reads its device and decides on the target.
The host supplies the player, current transmission, checked native setters
and the point in the driving update at which to apply them.

## Choose a contract

| Call | When to use it |
| --- | --- |
| `car_drive_state` | Read a car's existing driveline, including selected and engaged gears. |
| `car_gearbox_state` | Read the player's current transmission, including applied controls and the last native selection result. |
| `car_gearbox_set` | Hold a request until replacement, release, driver exit, car destruction or mission close. |
| `car_gearbox_provider` | Compute an optional request before each local driving input. Registration follows the driver across cars and missions. |

All three gearbox functions are optional, game-thread only and appended to
[MmlHost](../sdk/include/mml/mml.h). Check every slot with `MML_HAS` or name
the required ones in `requires_sdk`. Support includes retail 1.0 and 1.2,
the rebuilt Mafia-RE Win32 source overlay, compatible x64 builds, and
[Win32 clients on x64](COMPAT32.md). Rebuild an older source overlay with
the current headers to supply its driver binding. Earlier adapters can keep
their existing physics and contact callbacks without this extension.

A mod owns one request or one provider. Either registration replaces the
previous one on success. A rejected registration leaves the old one intact.
Pass a null request or a null callback to release it, even after leaving a car.
Fault and unload also release ownership. A driver request applies to the car
the player is driving. `player_car` alone can still return a previous car on
foot. Check `car_gearbox_state` before using it. Passengers do not qualify.

| Flag | Effect during native player input |
| --- | --- |
| `MML_GEARBOX_GEAR` | Manual mode. Hold `gear` and suppress the primary and secondary shift buttons and the mode switch. |
| `MML_GEARBOX_MANUAL` | Manual mode with the game's own up and down buttons. Suppress the mode switch. |
| `MML_GEARBOX_AUTOMATIC` | Automatic mode with native shifting. Suppress the mode switch. |
| `MML_GEARBOX_CLUTCH` | Supply `pedal` from 0 released to 1 fully depressed. The engine applies its input response. |

Choose up to one selector flag and optionally the pedal. A pedal-only request
is valid. Empty flags, contradictory modes, gears outside `-1..gear_max` and
non-finite or out-of-range pedals are rejected. The selector and pedal have
separate winners. Larger signed priority wins, then earlier registration.
Changing an existing request keeps its tie order. The built-in diagnostic
bridge competes by the same rules.

## Direct gear selection in C or C++

```c
#include <mml/mml.h>

static int select_gate(const MmlHost *h, MmlMod *m, int gear) {
    MmlGearboxState state = {sizeof state};
    MmlGearboxControl cmd = {sizeof cmd, MML_GEARBOX_GEAR, gear, 0.0f};
    if (!MML_HAS(h, player_car) || !MML_HAS(h, car_gearbox_state) ||
        !MML_HAS(h, car_gearbox_set)) return 0;
    void *car = h->player_car(m);
    if (!h->car_gearbox_state(m, car, &state)) return 0;
    return h->car_gearbox_set(m, car, 10, &cmd);
}

static void release_gate(const MmlHost *h, MmlMod *m) {
    if (MML_HAS(h, car_gearbox_set)) h->car_gearbox_set(m, NULL, 0, NULL);
}
```

Submit 3, 0 and 4 as the lever moves through each position. Zero is a
real held neutral. Reverse is -1. A direct 4 to 2 request only names 2.
Success from `car_gearbox_set` means queued. The driver consumes the latest
request on its next native input update. Three writes between two updates
therefore supply only the last position. Queue rapid device events in the
mod if each intermediate position must be observed. Release on disconnect.
Use `post` or a synchronized snapshot to hand off a device thread's data.

On a later game tick inspect `MmlGearboxState`.

- `flags`, `target` and `pedal` describe the controls applied on the last
  driver update. `automatic` is the current native mode.
- `result` is `MML_GEARBOX_IDLE`, `MML_GEARBOX_ACCEPTED` or
  `MML_GEARBOX_REFUSED`. A held target is retried while it differs from
  the selected gear. A mod that wants a single attempt can release it on
  refusal. Apply any additional lockouts, including reverse and missed-shift
  behavior, in the mod.
- `drive.gear` is the selected gear. `drive.gear_effective` is the ratio
  actually engaged. Damage and engine speed can prevent a shift. The
  engine retains its shift timing. Releasing control preserves its current
  gear and removes the mode and pedal overrides.
- `clutch_limit` is the native coupling command after input response.
  `drive.clutch` is the physical coupling. Both use 1 for full coupling.
  A fully depressed pedal requests zero coupling.

## Per-input policy

A callback receives the driver's car, elapsed game milliseconds, a read-only
snapshot and an initialized output. Return zero to pass for that update. An
invalid contribution also passes. Keep callback data alive until replacement
or release. Read the game's original controls with the action API. Keep
device polling and blocking work outside the callback. Change registrations
outside the callback.

```c
typedef struct Lever {
    int connected, gear;
    float pedal;
} Lever;

static int drive(void *car, uint32_t ms, const MmlGearboxState *s,
                 MmlGearboxControl *out, void *user) {
    const Lever *lever = (const Lever *)user; /* game-thread snapshot */
    (void)car;
    (void)ms;
    if (!lever->connected) return 0;
    out->flags = MML_GEARBOX_GEAR | MML_GEARBOX_CLUTCH;
    out->gear = lever->gear >= -1 && lever->gear <= s->drive.gear_max
              ? lever->gear : 0;
    out->pedal = lever->pedal;
    return 1;
}

static int enable(const MmlHost *h, MmlMod *m, Lever *lever) {
    return MML_HAS(h, car_gearbox_provider) &&
           h->car_gearbox_provider(m, 10, drive, lever);
}
```

The example chooses neutral for an unavailable gate. The host leaves that
choice to the mod. A provider returning no control lets a lower-priority
provider or the game take over. When using the Win32 worker, prefer a held
request for infrequent lever changes to avoid a round trip on every update.

Rust uses the same contract in [control.rs](../sdk/rust/mml/src/control.rs).

```rust
use mml::{Actor, GearboxControl, GearboxSelector, Host};

fn select(h: Host, car: Actor, gear: i32) -> bool {
    h.car_gearbox_set(car, 10, GearboxControl {
        selector: Some(GearboxSelector::Gear(gear)),
        pedal: None,
    })
}
```

`Host::car_gearbox_provider` accepts a closure returning
`Option<GearboxControl>`. Use `Host::car_gearbox_state` for feedback and
`Host::car_gearbox_release` to stop.

## Verify through the bridge

Use the MCP `call` tool in a stationary car. Check `gear_max` first. Wait
for `effective_gear` after each change. The bridge exposes both winning owners.

| Method | Parameters |
| --- | --- |
| `gearbox.state` | `{}` |
| `gearbox.set` | `{"gear":3,"pedal":1}` |
| `gearbox.set` | `{"gear":0}` |
| `gearbox.set` | `{"gear":4,"pedal":0}` |
| `gearbox.release` | `{}` |

The [driver test](../tests/game/gearbox.py) uses a fresh registered lab,
a local profile and a free ride. The x64 worker check temporarily stages
the Win32 test client and restores the verified package. Use your own lab
profile names. No USB device is required.

```powershell
python -B tests/game/gearbox.py --retail --profile 4 --profile10 Run
python -B tests/game/gearbox.py --build mafia-re-x86 --profile 4
python -B tests/game/gearbox.py --profile 4 --win32
```
