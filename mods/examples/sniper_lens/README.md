# Sniper Lens

Sniper Lens models rounded glass, scene-dependent reflections and a
soft aperture for the native sniper scope in Mafia 1.2 and 1.0. Equip the scoped
Mosin-Nagant 1891/30 and use the game's **Sniper Mode** action. The game
draws its own reticle and HUD over the lens.

Each effect is adjustable in **Options > Mods > Sniper Lens**, including
**Lit bevel**, **Secondary glints**, **Color fringe** and **Eyepiece shadow**.
The extra refraction and soft glass start at 88%
of the aperture radius. The refraction bends the outer image in the
opposite direction to the main distortion. The aperture stays circular
in screen pixels. The mod uses the rendered projection to correct
horizontal sampling and scales the game's original reticle geometry
around screen center.

The example is off by default. Build it with
`cmake --build --preset x86-release --target mod_sniper_lens`.
Deploy the mod folder and set its installed manifest's `enabled` to
`true` for automatic loading. `mod.load` also works while the game
is running.

The mod supplies effect settings to the loader's `scope_lens_set` SDK
service. The host's native Direct3D 8 pass runs in sniper camera mode,
copies the current world target to a texture, and draws a radial mesh using remapped texture
coordinates. A separable blur on half-size render targets softens the
world in the outer ring while its center uses the original scene sample.
The same targets filter extracted highlights at three increasing scales
for reflections. Screen blending multiplies the reflection by the remaining
brightness range of each destination channel. Black gets the full reflection
and white gets zero. A black mesh softens the aperture edge. Reflection
samples fit inside the scene texture, including at the upper and lower rim.
The highlight extraction starts at 184 on a 0–255 scene color channel,
rejoins the original response at 235, and follows it through 255.

**Glass wear** adds weak scattering from lens-space polish marks, fine
scratches and specks. The texture is synthesized once per device,
then lit by the filtered highlights.

**Lit bevel** shades a narrow inner facet with the corresponding sectors
of the scene highlight image. A darker shoulder forms the outer wall.
**Secondary glints** pick the brightest part of that image and map it into
a smaller, offset, cool-tinted reflection. The main and secondary reflections
use screen blending. **Color fringe** samples red and blue radially on
either side of green at the softened glass edge. The maximum channel
offset at the default setting is 0.75 pixels per side at 1080 pixels tall,
before correcting the camera projection.

**Eyepiece shadow** seats the eye over 220 ms on scope entry. A smoothed
position anchor tracks camera translation in the scope plane. The tube's
optical axis follows camera rotation with a 160 ms time constant. Projecting
that axis into the current view shifts the far aperture inside the fixed
eyepiece. Its illuminated bevel moves with it. The overlap creates a dark
crescent that blends into the outer mask. The world image and the native
reticle share a smaller screen-space translation in the same direction.
Their angular displacement uses 16% of the field-stop travel. The picture
and shadow ease back to center when the camera settles.
Very small movements are suppressed and large offsets are smoothly limited.
A cut or device reset in scope resets tracking without replaying the entry.

The loader checks the verified scope branch for the current build and
skips the stock textured quad for a successfully drawn replacement frame.
Native reticle geometry runs immediately afterwards. When the effect is
disabled, the hook lets the native overlay draw. The pass restores its
D3D8 state block before the HUD draws. Each offscreen filter restores the
original color target, depth surface and viewport. Textures and shaders are
released on reset, mission close, unload and fault. `sniper_lens.status` reads
the owner's `scope_lens_state` through the SDK. It reports the
latest render stage, HRESULT, full eyepiece offset (`eye_offset`), the part
from camera rotation (`tube_offset`), the shared display displacement in
pixels (`sight_offset_px`), and counts for the lens,
rim blur, reflections, glass wear, bevel, secondary glints, chromatic edge,
eyepiece shadow, entry and skipped native texture.

## Optical references

Two photographs through a PU eyepiece show a distinct aperture rim and
much straighter building lines than the default game effect. The camera
position and lens also affect these photos, so they are visual references.
See the [courtyard photograph](https://cs13.pikabu.ru/post_img/big/2023/11/21/4/1700541182181350777.jpg)
and the [apartment facade photograph](https://ireland.apollo.olxcdn.com/v1/files/iko32gby8n4j3-UA/image%3Bs%3D867x1156).
The [historical PE and PEM survey](https://www.m9130.info/pe-and-pem-sniper-scopes)
identifies earlier models for a 1930s reference.

The original 0.1.0 curve produced strong positive (pincushion) distortion.
Its default 0.14 sampled at 86% of the output radius at the nominal rim,
about 51 pixels inward at 1024×768. Version 0.2.0 weakens the main curve
and adds the narrow counter-bend inspired by the supplied CS2 reference.
Version 0.3.0 places the bend in the last 12% of the lens radius.
These are artistic adjustments. Measuring
a historical lens would require a calibrated target and corresponding
reference geometry. [Edmund Optics describes the measurement](https://www.edmundoptics.com/knowledge-center/application-notes/imaging/distortion/).
