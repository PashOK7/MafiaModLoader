# LoadRemover

A native C client of the [loading SDK](../../../docs/MODDING.md#mission-loading-and-prepared-resources)
for `mafia-re-x64`. Start with the [Hf1 build and install guide](../../../docs/HF1_QUICKSTART.md).
The host prepares resources, defers work and hides progress by default. This
example gives a mod control of the loading screen without taking over the
resource cache or frame clock. It does no per-frame work.

## Try it

The example ships disabled. With the game running, use these arguments to
MCP `call` in sequence. Each line is a separate call.

```jsonl
{"game":"mafia-re-x64","method":"mod.load","params":{"id":"load_remover"}}
{"game":"mafia-re-x64","method":"load_remover.status"}
{"game":"mafia-re-x64","method":"config.set","params":{"mod":"load_remover","key":"hide_progress","value":false}}
```

Load a save. The game can now show progress using its throttled native
drawing path. Use `load_remover.status` again to read the last entry.
Set `hide_progress` back to `true` for the next load, or use `null` to
remove the override. To enable the example at startup in your own build,
set `enabled` in the [source manifest](mod.json) before packaging.

| Setting | Default | Effect |
|---|---|---|
| `hide_progress` | `true` | Keep the prior frame until the game submits a scene. Native capture still works. |
| `delay_first_frame` | `false` | When true, also claim `MML_LOAD_PRESENT` and disable early scene submission. |

## Adapt it

[The C source](load_remover.c) checks the public table and supported bits.
A policy replaces the caller's full set of requests. The example always
claims `MML_LOAD_HIDE_PROGRESS` and leaves `MML_LOAD_PRESENT` free unless
needed. A conflict rejects the whole change and leaves the prior policy
intact. Check the log and retry after the other owner releases the bit.
The game snapshots both choices at the start of a transition.

`owned` and `claimed` are this mod's mask and the union of all claims.
`hide_progress` and `early_frame` report the effective policy for the
next load. `active_disabled` reports the sampled mask. `first_ms`,
`control_ms` and `controlled_frame_ms` measure the first scene submission,
input dispatch and submission with control. A scripted intro can delay control.
The RAM library fills independently.

`mod.unload` with `{"id":"load_remover"}` releases both settings. No change
to FPS Unlock is needed. [The live regression](../../../tests/game/hf1_examples.py)
checks the same save with progress hidden, visible and early submission disabled.
