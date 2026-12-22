# Offscreen vertex-buffer diagnostic, December 22, 2026

## Failure observation

Hf1 x64 crashed while the paired geometry test was calling `vb.selftest`.
The dump for PID 19316 recorded a read access violation in
`nvoglv64.dll+0xeebcd2`. The presentation thread also contained Vulkan
loader and RTSS frames. The matching MmlD3D9 build from
`80ec17ecdd400905` resolves offsets 0x136aa0, 0x172c12 and 0x1c3698
to the DXVK presenter, submission queue and thread entry. The presenter
was calling `vkQueuePresentKHR`. The last new swap chain in the D3D9 log
belonged to the diagnostic's 64 by 64 window. This places the failure
in presentation. It does not identify a faulty third-party component.

## Diagnostic contract

The test still uses the active device's factory and adapter. The private
device has the same hooks as the game. It needs a window handle for
creation but never presents that window. A separate A8R8G8B8 render target
receives 24 partial-write point draws and six draws spanning DISCARD.
XY coordinates cover a 64 by 64 grid. Depth and reciprocal W vary with
the write, while the copied bytes are checked against the CPU reference.

After the final draw, issue an event query and require completion within
two seconds using `D3DGETDATA_FLUSH`. Read the surface back into system
memory and count the expected RGB pixels. A failed query, empty image
or incomplete draw count fails the test. The command reports
`offscreen_draws`, `gpu_complete`, `pixels` and the existing buffer checks.
No per-frame readback or query was added to the game's renderer.
The [native index writer rules](release-validation-20261115.md) remain
in force.

## Regression

Run `python -B tests/run_tests.py` and
`python -B tests/game/engine_ports.py --case geometry`. Also repeat
`vb.selftest` on a live device before hiding and restoring a car mesh.
On December 22, the two engine labs completed seven tests each, including
five consecutive calls followed by the geometry case. All reported
30 draws and 4096 expected pixels. Both cars still produced eight groups
and 626 triangles. In the repeated Hf1 run the DXVK log showed presentation
for the primary 1024 by 768 game only. The driver and overlay configuration
were left unchanged.

On the same date, the retail host `e23577ae6547` passed on 1.2
(PID 53112) and 1.0 (PID 53812). Both reported 30 draws, 4096 pixels,
31 renames, no waits and one released buffer. Both observed writes to
the default and managed native index buffers.
