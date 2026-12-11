# Rasterizer reflection probes

The rasterizer uses one static radiance capture per manually placed reflection probe for off-screen glossy indirect light. Optional adaptive probe volume (APV) normalization adjusts its brightness as the sky and designated sun change. [Editor authoring guide](../../../Editor/Manual/Nodes.md#bake-a-reflection-probe)

## Placement and capture

Each reflection probe has a capture origin, an oriented box fitted to the surrounding geometry, and an influence falloff. Use the box for both parallax correction and influence by default. A room can have a reflection probe with no APV, and one APV can span several reflection probes. Place a second capture when the first cannot see the surroundings that matter from another part of the room.

Bake scene-linear HDR radiance from static contributors at the capture origin. Include lit surfaces and visible emission. Keep the designated sun disk out of the capture since the rasterizer evaluates its direct specular highlight and shadow live. A sunlit wall belongs in the capture. Store the sharp image and GGX-prefiltered roughness mips. From the same sharp capture, also project luminance into world-space L2 spherical harmonics (SH), with solid-angle weighting and the APV's diffuse irradiance-divided-by-π convention. This small reference travels with the capture and can be generated without an APV bake.

The baker traces static geometry with up to three diffuse bounces, including direct lighting at surface hits and visible emissives. Each probe stores an FP16 latitude-longitude image with the sharp base level and the same GGX mip chain used for the sky. The default 256 × 128 capture uses 1,024 samples per texel and occupies about 341 KiB including mips. In the enclosed Lightwell service hall, sharp-image error against a 4,096-sample reference measured 41% at 64 samples, 14% at 512, and 9% at 1,024 (128 × 64 capture, solid-angle-weighted relative RGB L1). Baking needs inline ray queries. Runtime base shading only samples the capture.

## Time of day

Use **APV-assisted normalization** for the first time-of-day implementation. Foundation already interpolates five unit-sun responses into the resolved diffuse field. This works for broad changes in illumination. Crossfading sharp reflection captures of a sunbeam in two positions produces two dimmer beams between keys. A single capture preserves one image while the APV adjusts its broad directional brightness. The sunbeam and shadows in that image stay at their captured positions. [Foundation sun resolver](../GPUScene/Probes.cpp) · [Unity HDRP normalization shader](https://github.com/Unity-Technologies/Graphics/blob/master/Packages/com.unity.render-pipelines.core/Runtime/Lighting/ProbeVolume/ProbeVolume.hlsl)

At a covered receiver, evaluate the live APV irradiance and the capture's reference SH along the same world-space reflection direction. Use the receiver normal for the existing APV visibility, bias and interpolation weights. Use the box-corrected direction for the radiance texture lookup. The current ambient buffer holds irradiance evaluated at the surface normal, so the reflection-direction evaluation needs access to the resolved SH. Take it before receiver albedo, screen-space AO, or exposure. [APV sampling](../Shaders/ECSProbeLighting.slang)

For each contributing capture, divide live irradiance luminance by reference irradiance luminance and use the bounded scalar to scale its sampled radiance before blending captures. Equal lighting gives a factor of one. Fade the correction toward one as APV support or reference energy vanishes. A valid, well-supported dark receiver may still attenuate a bright reference. Start with attenuation only to reduce leaks. Allow bounded brightening as an opt-in for time of day and provide an off setting for captures dominated by fixed emissives. A scalar preserves the capture's colors, so a changing sun tint will only affect its luminance through this correction. [Unity HDRP normalization options](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.3/manual/probevolumes-options-override-reference.html)

## Raster integration

Blend from a trusted screen hit to the local reflection probes as hit confidence falls. Give the global sky the remaining probe weight. Apply APV normalization to the local captures and the existing directional sky-visibility mask to the global sky. A closed room can have zero sky visibility and a bright reflected wall.

Use that fallback in both raster paths. Base shading samples the roughness-prefiltered capture and applies the material BRDF. The stochastic glossy resolve samples incoming radiance along its chosen ray and already includes roughness in the sampling distribution. Use the sharp capture there to avoid filtering the reflection twice. When composition replaces the fallback with the traced signal, subtract the same local-plus-sky term that base shading contributed. [Base shading](../Shaders/ECSLighting.slang) · [Glossy resolve](../Shaders/ECSRasterScreenResolve.slang) · [Composition](../Shaders/ECSRasterScreenCompose.slang)

## Validation

`ExampleRenderer_Probes --test` exercises capture orientation, emissive and sky radiance, box projection from offset receivers, a screen-space miss, the APV boundary, bounded gain and a black reference. `EditorDocumentHistory` covers authored and cooked round trips and rejects cooking a moved capture. FSCN 35 carries reflection probes. Scenes without them still cook as version 34.

### Scene comparisons

At Lightwell's starting camera, a 128 × 64 capture at 1,024 samples per texel was compared with fresh captures under changed lighting. The comparison evaluated the bounded gain at the center of a 2 × 2 × 2 PRT field and weighted the panorama by solid angle. Scaling sky and lights to 15% gave about 2% relative RGB L1 error at the sharp mip. Rotating the sun 45° along its baked arc between keys gave 86% error at the sharp mip and 35% at mip 5. The correction tracked broad darkening while the captured sun patch stayed in place.

- In Lightwell, place a box around the main interior with APV disabled. Pan until a bright wall leaves the screen. Check its position and brightness through the transition from screen hit to probe and with screen tracing disabled.
- With normalization enabled, compare the bake lighting, a darker sky, and an intermediate sun direction on both a polished and a rough surface. Use a fresh capture at each test lighting as a reference. Check broad brightness separately from the position and color of the reflected window patch.
- Exercise an APV boundary, a near-black reference, an enclosed room with a lit wall, and a fixed emissive. Check for finite gain, a smooth return to the standalone capture, and a single direct sun highlight.

If the window test calls for an off-screen sun patch that actually moves, evaluate relighting captured albedo, normal, and depth with current sun visibility. That is a separate quality step with its own storage and update cost. [Ghost of Tsushima's probe relighting](https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html#/61)
