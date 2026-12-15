# Advanced Shader (custom maps only)

Status: the Rebirth side works in game (2026-12-15): normal maps lit by the sun, light map + sun shadow, emission, per-texture scrolling, distortion, see-through and glow. The add-on side is next. Rebirth: branch `advanced-shader-stable` on the fork (eradication0), based on SnowRyze's `stable` 17.0.16 (6cf6602), pull request to `stable` 2026-12-15. It ships as a Stable update of Rebirth plus an add-on release.

## Decisions (kept unless they cause problems)

| Decision | Why |
|---|---|
| **A new shader name: `LBTSADV`** (material name `lbtsadv`) | Rebirth adds it to the game's registry of material shaders (a free slot; 113 of 256 are used). Its object is of the game's LBTS class, so the game does the lights, eye, textures and the light-map vertex data (position, normal, UV0, tangent, binormal, UV1) as for `lbts`. Only its two shader handles point to pdnet's own shaders (HLSL compiled when the first map loads, with `d3dcompiler_47.dll`). No registered name was usable instead: see the finding below. Maps using it crash in a game without the new Rebirth, so pdlaunch must refuse them there (step 6). |
| **The game's own shaders are never changed** | The user's rule. `lbts` and every other shader stay as the game ships them. An earlier fix for the PC port's `lbts` highlight was removed for good on 2026-12-06 (no branch, stash or copy kept). Rebirth only adds `LBTSADV`. |
| **Point-light highlight in the advanced shader** | Written the way the Xbox computes `lbts`'s highlight: each of the stage's two point lights, `min(2 (N.L)^8, 1)` × its colour, register clamps. Not the PC port's version, which takes light 0's lobe from the diffuse colour's blue channel (a read-after-write mistake in its `LBTS_ps`). |
| Sun highlight kept | Specular Color / shine through the normal map, as `sbts` does. |
| Distortion strength | One slider per material. |

## Finding: `lbtsrefsps2` can't be a material shader (2026-12-06)
The probe map (197 `lbts` materials renamed to `lbtsrefsps2`) crashed on load: `C0000005` reading 8 at `0x14029501c`.

How the game resolves a material's shader name:
- At map load (`0x140293bf0`) it compares the material's encoded name (`+0x0C`/`+0x10`) with a registry at `0x140577b60` (256 entries of `0x78` bytes: name, name, object).
- No match leaves a null object at `+0x2c`, which is later copied to `+0x54`. The first draw then crashes.
- The registry is filled by `0x140299680` from two pointer lists: `0x14048f220` (79 world shaders) and `0x1403f48b0` (34 `vk*` effects).
- The 246 `.cso` names are far more than the 113 registered names. `LBTSREFSPS2` is only an internal pass, so it isn't registered.

Registered names that no retail map uses: `SBTSAL`, `SBTSBOSS`, `SBTSREFPAL`, `SBTSCLOUD2`, `SBPXAL`, `SBPXREFP`/`S`/`SG`/`C`/`CAL`, `SBOSAL`, `SBOSHDR`, `SBOSREFP`..., `SDPP`, `SDREFPAL`, `SDREFSAL`, `SDREFC`/`CAL`, `SCREFP`..., `SVAL`, `SWDSP`, `vkTEX2UV2` and others.

None of them has the light-map vertex input:
- Only `LBTS` takes position, normal, UV0, tangent, binormal and UV1.
- The `sbts`/`dbts` names have tangents but no UV1.
- `vkTEX2UV2` has UV1 but no normal or tangent.
- Several names have no `.cso` of their own.

To list them again: each list holds pointers to `{ char* name, flags, object*, kind }`; read the name of each.

## How it works

### Rebirth (pdnet, `src/advshader.cpp`; game addresses are in the code)
- **A new material shader, `LBTSADV`:**
  - The game's LBTS shader object is 16 bytes: vtable (class `alsh_ShaderLBTS`, `0x14048f6f8`), `+8` pixel shader handle, `+0xC` vertex shader handle.
  - Its init (vtable[0], `0x14029d580`) makes the handles from two program pointers: `0x14001bcd0` (vertex shader + input layout from LBTS's vertex declaration `[0x1402ddcb8]`) and `0x14001bf80` (pixel shader). The draw code binds whatever the handles say.
  - LBTSADV's object is a copy with its own vtable copy:
    - [0] init: handles from two program pointers of pdnet's.
    - [4] draw and [7] material setup: wrapped (see below).
    - Everything else is LBTS's own: lights, eye, the three textures, vertex data.
  - `0x1400041e0` (program pointer → `.cso` record) is hooked: pdnet's two pointers get records holding pdnet's compiled shaders. So the game creates, caches and binds them like its own.
  - `0x140293bf0` (a map's material table, before shader names are resolved) is hooked: LBTSADV is registered there (`0x140299680`) if `0x140299600` doesn't find it yet.
  - The HLSL is in the code, compiled once with `d3dcompiler_47.dll` (`D3DCompile`, vs_4_0 / ps_4_0). If that fails, LBTSADV uses LBTS's shaders (looks like `lbts`, no crash) and pdnet.log says so.
- **pdnet's constant buffer, VS and PS slot `b4`:** bound around each LBTSADV draw (vtable[4]); the slot is put back afterwards.
  - **The sun:** the stage's sun light object from the game's global light list (`[0x14057f3d8]`, used when its `+0x68` is set; the draw item's lights `+0x28` → `+0x8` as a fallback). `+0x00` is its colour, `+0x20` its world direction.
    - The game's own sun registers (VS `c4` `cDL_VEC`, PS `c3` `cDL_COL`) are not used. The LBTS class never writes them, and other draws (characters, in their own space) leave theirs there, so the light jumped with the camera.
  - **Why slot 4:** the game binds VS slots 0-1 (`0x14001e928`, its constants plus a second buffer `0x1405b0300`) and PS slots 0-2 during a draw's commit. Slot 1 was overwritten mid-frame on blended surfaces.
  - **The material's settings:** scroll offsets (UV, wrapped, from a `QueryPerformanceCounter` clock), distortion strength and flags.
- **Settings in the material record (`+0x3C`, eight s16, the "shader parameters" the LBTS class ignores):**
  - `[0,1]` diffuse scroll x, y; `[2,3]` normal map scroll x, y; `[4,5]` emission scroll x, y. All in 1/1000 UV a second.
  - `[6]` distortion strength in 1/1000 UV.
  - `[7]` = `0xAD00 | flags`. The high byte marks a record written by the add-on. Flags: 1 the normal map distorts the diffuse, 2 it distorts the emission, 4 emission on.
  - pdnet finds the settings by that mark in the runtime material's first `0x80` bytes. It was at `+0x3C` in the test. It logs each material once.
  - Materials without the mark draw as plain advanced surfaces (no scrolling, distortion or emission).
- **Emission:** material slot 3.
  - Material setup (vtable[7]) is wrapped to note the material (draw item `+0x10`).
  - At the draw, pdnet binds its slot-3 texture (texture array at material `+0x28`, entry 3) to `t3` with the game's binder (`0x14001e4b0`).
  - **Slot 3 needs a role nibble at `+0x16`** (the add-on writes `1`, as a diffuse). With role 0 the game doesn't load the texture, and there is no glow.
- **Blending:** the material's own `+0x0C` flag `0x10` and `+0x15` factors (`0x54` see-through by alpha, `0x14` added glow), as on the game's own glass and clouds. The shader outputs the diffuse alpha. Alpha test: `alpha <= misc_constant.x` is cut out.

### Shader maths (per pixel, in the game's gamma space)
- UVs: each texture adds its own scroll offset. With distortion on, the normal map's `(xy - 0.5) × 2 × strength` is added to the diffuse and / or emission UVs.
- Normal `N` from the normal map (tangent space; tangent and binormal as stored by the add-on: OpenGL / green up).
- `colour = diffuse.rgb × (ambient + lightMap.rgb + sunColour × max(N·L_sun, 0) × shadow)`
  - `+ sun highlight` (Specular Color × sun colour × `(N·H)^20` × normal-map alpha × shadow)
  - `+ point-light highlights` (`min(2 (N·L)^8, 1)` × falloff × colour, the stage's two point lights)
  - `+ emission.rgb`
- `alpha = diffuse.a`.
- **Light / shadow map (UV1):** RGB = baked lamp and bounce light (no direct sun), A = sun shadow (1 lit, 0 in shadow).

### Add-on
- An **Advanced Shader** checkbox at the top of the Phantom Dust material panel. On by default for new materials and for Make All Phantom Dust Materials.
- Maps: Diffuse, Normal, Emission, and the Light / Shadow Map (filled in by Bake). Under each texture, a **Scroll** checkbox that shows its X / Y speed.
- Distortion: a checkbox that shows Strength, Distort Diffuse and Distort Emission.
- Blend: Solid / See-through / Glow.
- The preview node group does the same maths as the game shader, in gamma space. Scrolling is driven by scene time at the game's speed.
- Bake: for advanced materials, a sun-only SHADOW bake goes into the light map's alpha. The lamps and bounce light (without the direct sun) go into the RGB.
- Export: advanced materials are written with shader `lbtsadv`, vertex format `0x1F` (UV1 = light-map UVs), slots 0 diffuse / 1 light map / 2 normal map / 3 emission (role nibble 1 when used), the settings at `+0x3C` (above) and the blend at `+0x0C` / `+0x15`.

## Steps
0. Research: done (registry, LBTS object, program lookup).
1. LBTSADV registered with a port of LBTS: done.
2. Base shader (normal maps lit by the sun, light map + sun shadow): works in game (2026-12-15).
3. Scrolling per texture: works in game (2026-12-15).
4. Distortion (diffuse and emission) and emission: work in game (2026-12-15).
5. Blending (see-through, glow): works in game (2026-12-15).
6. Rebirth: pull request to SnowRyze's `stable` (2026-12-15). Still open: older Rebirth crashes on maps that use LBTSADV, because the name is unknown there. A version check for such maps (pdlaunch / lobby) is a follow-up.
7. Add-on: Advanced Shader checkbox, settings UI, Blender preview, two-part bake, export (next).

Test map: add-on repo `tools/advshader_test_map.py` (Spiral Highway, st02). Five pads at y = 200:
1. Bumps, shadow stripes and a red lamp spot.
2. Scrolling checker and bumps, with the checker distorted.
3. Scrolling cyan emission, distorted by scrolling bumps.
4. See-through fade.
5. Glow.

## Log
- 2026-12-15: emission, scrolling, distortion and blending work in game. Fixes on the way:
  - The material is taken from the material setup (vtable[7]), and the settings are found by their mark.
  - Slot 3 needs a role nibble.
  - The sun comes from the global light list.
  - pdnet's buffer moved from `b1` to `b4`, because the game rebinds slot 1 mid-frame.
  - Probe code removed for the pull request.
- 2026-12-15: step 2 works in game (Spiral Highway test map, confirmed by the user): normal maps lit by the sun, sun shadow, baked lamp light, steady at every camera angle. The colour also snapped with the camera: the shared registers (VS `c4`, PS `c3`) flip between the map's sun and other objects' every frame. Final fix: the sun is no longer read from game registers at all. LBTSADV's draw reads the draw item's sun object (item `+0x28` → lights, `+0x8` → sun: `+0x00` colour, `+0x20` world direction) and binds pdnet's own constant buffer at VS / PS slot `b1` (`AdvancedSun`: sunDir, sunColour) around the game's draw, putting the game's slot-1 buffers back afterwards. Spiral Highway's sun: direction (-0.021, -0.419, -0.907), colour (0.906, 0.765, 0.510). Built in the Cowork VM on Stable 17.0.15 + this branch (see PDNET_VM_BUILD.md).
- 2026-12-15: step 2 tested on Spiral Highway: normal maps lit by the sun, sun shadow and baked lamp light all work. But the light jumped when the camera turned: VS `c4` held whatever the last other draw left (the LBTS class never writes it; characters write the sun in their own space, 0x1402a6960). Fix: LBTSADV's draw writes `c4` itself before drawing, as sbts's light setup does (0x1402a73b0): draw item `+0x28` lights, `+0x8` sun, `+0x20` its world direction, through the game's VS register setter 0x14001e540. The register file is global (0x1404bb020: PS rows 0-0x5f, then VS). PS `c3` (sun colour) was the same in every probe. Probe values: sun direction (-0.54, -0.46, -0.71), colour (0.894, 0.804, 0.725), ambient (0.337, 0.396, 0.424), cSPECULAR (0.498, 0.498, 0.498, 20).
- 2026-12-14: step 2 build: the base shader (diffuse x (ambient + light map RGB + sun colour x max(N.L, 0) x light map A) + sun and point-light highlights). The sun is read from the registers `sbts` uses (VS `c4` `cDL_VEC`, PS `c3` `cDL_COL`), which the LBTS class doesn't set itself: LBTSADV's draw (vtable[4]) is wrapped to log the bound VS / PS constants (rows 0-23) for the first 2 draws after a map load and one 20 s later. `sbts` lights the sun through a ramp texture (`t3`, game-bound) and a sky / ground hemisphere (`cS0_VEC`, `cS0_COLp`, `cS1_COLp`); LBTSADV uses plain N.L. Test map: add-on repo `tools/advshader_test_map.py` (3 LBTSADV pads: bumps + shadow stripes + red lamp spot, bumps + full sun, flat + full sun; 1 `sd` pad), floors at y = 200.
- 2026-12-06: decision: a new registered name, `LBTSADV`, on the LBTS class with pdnet's own shaders (the user agreed). Step 1 test build written and installed.
- 2026-12-06: `lbtsrefsps2` crashed on load because it isn't a registered material shader (see Finding). The user's st03 export was restored. The shader name decision is reopened.
- 2026-12-06: name picked (`lbtsrefsps2`). Retail usage scan of all map `.alr` files done. Original `LBTSREFSPS2` vertex and pixel shaders read. Branch `advanced-shader` created from `origin/stable`. Step 0 probe written (`src/advshader.cpp`), test map installed. The `lbts` fix was removed for good.
