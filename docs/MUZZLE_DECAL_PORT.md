# Muzzle flashes and bullet holes

Reference is openVaim 1.5.1 at `e2f5531ba33e34bb390e385004837c1530881569`.
Offsets below are zero-based JavaScript string offsets in the unmodified bundles under
`app/site/next/js`. They can be reproduced with `String.indexOf` on UTF-8 decoded text.
The [openVaim MIT notice](../data/ui/upstream-license.txt) covers the translated code.

## Muzzle flashes

`app/site/aim-viewmodel/muzzle.5073054cbb.json` is the source of truth for all 17 keyed
weapons, 46 systems, 306 emitter templates, 29 material definitions, five meshes, and
24 texture entries. The JSON contains the exact size, position, lifetime, rotation, color,
velocity, and curve data per emitter. The native renderer reads it through AimVal's existing
asset layers. The viewmodel uses the same stock weapon data when a skin is equipped.

| Reference in `OkAdunfX.js` | Behavior |
| --- | --- |
| 180920 to 181750, `Bm` and `lu` | Select hip or ADS systems at shot time. Read the selected firing, movement, or total spread in degrees, honoring inclusive and exclusive bounds. Check all material texture dependencies before admitting an emitter. |
| 181750 to 183730, `iu`, `Hm`, `nt`, `Nt` | Read constant, sampled, or uniform values. Sampled tracks interpolate by time base and scale. Distributions can lock axes or pick a start or end endpoint. Scalar curves use constant, linear, or cubic Hermite interpolation with authored tangents. |
| 183730 to 188965, `mi`, `Wm`, `Gm`, `Km` | Spawn timestamped particle systems, run bursts and delays, apply launch and per-life modules, and retain live particles across later shots. The scoped rifle data can request `DestroyPrevious`. Standard detail uses mask 4. The upstream low tier uses mask 1. |
| 188965 to 193050, `qm`, `Zm`, `Qm` | Expand quad and mesh geometry using authored centimeter sizes, sprite pivots, random UV flips, atlas cells, and lock modes. Square particles use X for both dimensions. Velocity alignment ignores sprite spin. Other cards rotate in their plane. Multiply authored turns by 2 pi for radians. |
| 194052 to 194700 and 200278 to 200600, `sv` and `oe` | Attach to the current animated muzzle. For `MuzzlePoint_Silencer`, apply the silencer tip's local translation. For `cam=true`, hold the attachment matrix at fire time. Non-local particles advance in world space. Remap attachment X and Y by the ratio of world and viewmodel FOV tangents before projecting through the world FOV. |
| 44800 to 57540 and 195000 to 198980, material shaders and `P` | Sample the material's channel, optional LUT, atlas, and smoke maps. Use premultiplied alpha in the flash buffer, then apply the weapon tone curve and sRGB transfer. The fake-light pass samples the LUT at row .125, uses a radial mask inside the viewmodel stencil, and multiplies the lit pixels. |
| 205800 to 208300, `render` | Update the emitter clock with a .1 s maximum frame step, submit shot-time ADS and spread, depth-mask against the held model, and composite the screen bounds. `overGun` bypasses the model depth for the flash pass. The light pass retains the model mask. |
| 245831 and 297000, `setViewModelOverlay` and `f.frame` | The stock effect is the first-person firing layer in the gameplay scene. It follows the held weapon key and animated pose, including cosmetic viewmodels. |

Vandal hip gates `MFlash_AK_VFX_1P_Base` at firing error below .5 degrees,
`MFlash_AK_VFX_1P_Inaccuracy` at .5 and above, and `MFlash_AK_VFX_1P_Total` at total
spread 1.8 and above. ADS uses the `AKScope` systems with total spread thresholds .5 and 1.75.
Phantom uses the same gates at the silenced muzzle and adds
`MFlash_Carbine_1P_VFX_Silence_Base` in both modes. Classic uses
`MFlash_BasePistol_1P_VFX_Base` in both modes with a frozen camera-space attachment.
Operator adds `MFlash_Bolt_VFX_1P_Total` at 1 degree of movement spread, replaces the
previous system, composites the flash over the gun, and uses the Unreal tone curve.
The manifest gives the remaining weapons' ranges, including every upper bound.

| Vandal base emitter | Hip | ADS |
| --- | --- | --- |
| `MuzzleFlashCenter` | 9 to 11 cm square, 60 to 70 ms | 17 to 18 cm square, 70 to 100 ms |
| `MainFlash1` and `MainFlash2`, three-cell cards | 4 to 5 cm by 20 to 22 cm, 60 to 70 ms | 5 to 6 cm by 25 to 30 cm, 60 to 90 ms |
| `FAKE LIGHT` | 6 cm mesh scales, 100 ms | No emitter in the base system |

The center card samples a full turn of rotation. The two side cards use .25 and .75 turns,
and the scale tracks on these cards hold at their starting size until halfway through life,
then interpolate to half size. See `systems.MFlash_AK_VFX_1P_Base.emitters` and
`systems.MFlash_AKScope_VFX_1P_Base.emitters` for material references, vectors, and all
tracks in their authored order.

Shipped art is resolved from `app/site/aim-viewmodel` and `base/aim-viewmodel`.
For muzzle materials, LUTs use linear-space nearest sampling. Other textures follow the
manifest's color space and sampler options. The shipped materials include the front and side
flash flipbooks, center star, muzzle meshes, silenced mask, smoke, sparks, and fake light.
The preparation logic at 201383 to 204861 treats unavailable art as optional. The 10 missing
files begin with `muzzle.` and have these basenames before `.png`:

| | |
| --- | --- |
| `Flash_Alpha2_DS_2x2_TEX` | `RingSmoke_3x3_TEX` |
| `SmokePuff_4x3a` | `SmokeRadial_4x2_TFX` |
| `00_White_DIFF` | `ArrowMuzzle_TEX` |
| `MuzzleFlash2_Greyscale_TEX_Inverted` | `m_flash_01_ring` |
| `m_flash_02` | `UV_Noise_Cellular_TEX` |

AimVal uses the standard detail mask and a matching-resolution D3D11 composite target so it
can share viewmodel depth and stencil. The web renderer caps the temporary target at 1920 px
wide. Shots are routed through the rendered weapon state in both drills and Duels. A weapon
key outside the manifest has no stock muzzle system in either renderer.

## World bullet holes

| Source | Behavior |
| --- | --- |
| `Dc2Dm9E6.js` 177950 to 179000, `mb`, `hb`, `pb`, `bb`, `Vm` | Use `/aim-impact/bullet-hole.png`, tinted `#17120f` by default. Quad edge length is `.22 * lerp(1, 2.5, clamp((distance - 7) / 30, 0, 1)) * scale` in meters. Distance uses the eye at creation. The shipped RGBA texture has white RGB and the hole in alpha. |
| `BiMsX6Xn.js` 35260 and 36647 | Defaults are the Game style, scale 1, and two seconds. The upstream settings also support Off and a user tint. |
| `OkAdunfX.js` 41800 to 44610, `a1`, `r1`, `l1` | Rotate local +Z to the surface normal and spin about it using a position hash. Use a double-sided depth-tested plane with depth writes disabled. Bullet holes have zero normal offset. Polygon offset is factor -5, units -20. Keep all live holes, with no count cap. Hold full alpha until the last .25 s, then fade linearly. Remove at 2 s. Before the texture arrives, the reference uses a 128 px circular alpha gradient. |
| `OkAdunfX.js` 249870 to 250480, `Ns`, `Us` | Use the projectile normal at the contact. Upstream probes .05 m behind and ahead of the endpoint along the ray. If no normal is found, it faces the eye at creation. |
| `OkAdunfX.js` 280243, 282399, 284076 and 284930 | Update age from simulation ticks. Spawn for each reported world contact, including penetration entry and exit, walls and floors. Actor impacts route to their hit effects. The melee branch uses separate slash and stab decals. Upstream drill bot fire does not call the bullet-hole spawner. |

AimVal uses the wall normal already resolved by its hitscan and mirrors the reference depth bias
in D3D11. It uses the upstream default settings. A Duel's predicted local hole is corrected by the
matching authoritative shot. AimVal's existing remote-player shot events carry the same world
contact data, so remote Duel shots use the same decal renderer. AimVal melee swings do not
produce projectile contacts.

The rotation is `fract(sin(dot(point, [12.9898, 78.233, 37.719])) * 43758.5453) * 2 pi`.
For a point within 7 m, the source quad is .22 m wide. At or beyond 37 m, it is .55 m.
