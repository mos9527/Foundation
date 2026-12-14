# Rasterizer reflection probes

The rasterizer uses one static radiance capture per manually placed reflection probe for off-screen glossy indirect light. Optional adaptive probe volume (APV) normalization adjusts its brightness as the sky and designated sun change. [Editor authoring guide](../../../Editor/Manual/Nodes.md#bake-a-reflection-probe)

**Status** — The baker currently stores a 2:1 panorama. The planned [Inspector preview](#inspector-preview) works with that layout. [Native cubemaps and a shared HDRI pipeline](#proposed-cubemap-and-hdri-pipeline) are a separate proposal.

## Placement and capture

Each reflection probe has a capture origin, an oriented box fitted to the surrounding geometry, and an influence falloff. Use the box for both parallax correction and influence by default. A room can have a reflection probe with no APV, and one APV can span several reflection probes. Place a second capture when the first cannot see the surroundings that matter from another part of the room.

Bake scene-linear HDR radiance from static contributors at the capture origin. Include lit surfaces and visible emission. Keep the designated sun disk out of the capture since the rasterizer evaluates its direct specular highlight and shadow live. A sunlit wall belongs in the capture. Store the sharp image and GGX-prefiltered roughness mips. From the same sharp capture, also project luminance into world-space L2 spherical harmonics (SH), with solid-angle weighting and the APV's diffuse irradiance-divided-by-π convention. This small reference travels with the capture and can be generated without an APV bake.

The baker traces static geometry with up to three diffuse bounces, including direct lighting at surface hits and visible emissives. Each probe stores an RGB9E5 latitude-longitude image with the sharp base level and the same GGX mip chain used for the sky. The default 256 × 128 capture uses 1,024 samples per texel and occupies about 171 KiB including mips. In the enclosed Lightwell service hall, sharp-image error against a 4,096-sample reference measured 41% at 64 samples, 14% at 512, and 9% at 1,024 (128 × 64 capture, solid-angle-weighted relative RGB L1). Baking needs inline ray queries. Runtime base shading only samples the capture.

## Time of day

Use **APV-assisted normalization** for the first time-of-day implementation. Foundation already interpolates five unit-sun responses into the resolved diffuse field. This works for broad changes in illumination. Crossfading sharp reflection captures of a sunbeam in two positions produces two dimmer beams between keys. A single capture preserves one image while the APV adjusts its broad directional brightness. The sunbeam and shadows in that image stay at their captured positions. [Foundation sun resolver](../GPUScene/Probes.cpp) · [Unity HDRP normalization shader](https://github.com/Unity-Technologies/Graphics/blob/master/Packages/com.unity.render-pipelines.core/Runtime/Lighting/ProbeVolume/ProbeVolume.hlsl)

At a covered receiver, evaluate the live APV irradiance and the capture's reference SH along the same world-space reflection direction. Use the box-corrected direction for the radiance texture lookup. [Lighting](../Shaders/ECSLighting.slang) evaluates both directions with the same [APV lookup](../Shaders/ProbeLighting.h), bias and interpolation weights. It computes mirror luminance and support before receiver albedo, screen-space AO or exposure. Base shading uses them directly. SSR reads them alongside sky visibility from one [packed layer](APV_PLAN.md#screen-space-indirect-lighting) of the optional GI texture. When all captures disable normalization, Lighting skips the mirror irradiance evaluation.

For each contributing capture, divide live irradiance luminance by reference irradiance luminance and use the bounded scalar to scale its sampled radiance before blending captures. Equal lighting gives a factor of one. Fade the correction toward one as APV support or reference energy vanishes. A valid, well-supported dark receiver may still attenuate a bright reference. Start with attenuation only to reduce leaks. Allow bounded brightening as an opt-in for time of day and provide an off setting for captures dominated by fixed emissives. A scalar preserves the capture's colors, so a changing sun tint will only affect its luminance through this correction. [Unity HDRP normalization options](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.3/manual/probevolumes-options-override-reference.html)

## Raster integration

Blend from a trusted screen hit to the local reflection probes as hit confidence falls. Give the global sky the remaining probe weight. Apply APV normalization to the local captures and the existing directional sky-visibility mask to the global sky. A closed room can have zero sky visibility and a bright reflected wall.

Use that fallback in both raster paths. Base shading samples the roughness-prefiltered capture and applies the material BRDF. The stochastic glossy resolve samples incoming radiance along its chosen ray and already includes roughness in the sampling distribution. Use the sharp capture there to avoid filtering the reflection twice. When composition replaces the fallback with the traced signal, subtract the same local-plus-sky term that base shading contributed. [Base shading](../Shaders/ECSLighting.slang) · [Glossy resolve](../Shaders/ECSRasterScreenResolve.slang) · [Composition](../Shaders/ECSRasterScreenCompose.slang)

## Inspector preview

In [DrawReflectionProbe](../../../Editor/Probes.cpp), present the selected capture as a labeled 4 × 3 cross. Use the [shared Editor preview target](APV_PLAN.md#inspector-texture-previews). Include a mip slider, exposure in stops, dimensions and format. Mip 0 shows the sharp capture. Higher levels reveal the GGX filter. Keep exposure local to the preview. Show the stored radiance before box projection, blending and APV gain.

```text
       +Y
   -X  +Z  +X  -Z
       -Y
```

Map each face texel to a world direction using one face basis shared with baking. With the current panorama, apply [EnvMapDirToUV](../Shaders/IMath.slang) and sample the selected 2D mip. With a native cube, sample by direction. Both paths use the same face orientation. The environment Inspector can reuse the cross for the cached sky. Label an absent, stale or rebuilding capture and refresh on replacement.

## Proposed cubemap and HDRI pipeline

### Existing inputs and storage

| Input | Current processing | Current product |
| --- | --- | --- |
| Local reflection probe | [BeginReflection and FinishReflection](ProbeBake.cpp) trace a scene-linear RGBA32F panorama, project reference luminance SH and prefilter GGX mips. | A 2:1 RGB9E5 texture and nine reference coefficients. [LocalReflection](../Shaders/ReflectionProbe.h) converts the corrected direction to 2D UV. |
| Imported HDRI | [ProjectLibrary](../../../Editor/ProjectLibrary.cpp) caches the decoded source as `.hdrimage`. [PrepareEnvironmentMap](../../Resource/Precompute.cpp) builds the sampling distributions and calls the same SH and GGX helpers as the local bake. | The `.rgb9e5.lighting` cache holds RGB SH, average radiance, marginal and conditional CDFs and the RGB9E5 panorama with a sharp mip 0 and GGX-filtered mips. |

Both paths compute SH, sampling data where applicable and GGX filtering from full-precision radiance. Each output mip packs RGB into four bytes per texel. Values outside [0, 65,408] saturate per channel. The GPU samples the native RGB9E5 texture directly, with no exposure compensation or BC encoding. Rebake existing RGBA16F probes to use the smaller format.

### Shared filtering and storage

Local captures have no source projection to preserve. Tracing straight into cube faces avoids concentrating rays at panorama poles and lets the shader sample the box-corrected direction without the per-probe `atan2` and `acos` in `EnvMapDirToUV`. Cube texels still cover unequal solid angles. Validate filtering and cost at comparable sample budgets.

1. **Produce sharp radiance.** For local probes, trace directly from the capture origin in each jittered face direction in [ECSProbeTrace](../Shaders/ECSProbeTrace.slang). For an imported HDRI, sample the existing panorama into the same face convention. Import needs no scene trace. Apply environment rotation, tint and intensity at use time.
2. **Filter in linear HDR.** Share face direction conversion, solid-angle integration and GGX prefiltering across both sources. Include neighboring faces when filtering near edges and corners. Preserve the sharp base level. Compute reference SH and environment sampling data from uncompressed radiance. Keep local luminance normalization separate from the sky's RGB irradiance. Match the CPU and shader roughness-to-mip functions for the new face size.
3. **Publish the cube.** Provide six square faces per mip, cube-compatible image creation, a typed `TextureCube` binding and residency through [GPUScene](../GPUScene/Textures.cpp). The existing [bindless declarations](../Shaders/IBindless.slang) only expose 2D and 3D arrays. Update capture validation, face-size controls, asset keys, cache versions, cooked texture layout and reload tests together. Preserve parallax correction and direction-based sampling in base lighting and glossy fallback.
4. **Defer BC6H.** Keep RGB9E5 for the cube as well. If block compression is revisited, compare BC6H against the unquantized reference and the RGB9E5 baseline. Include the six mip tails in size comparisons and the encoder revision in derived-data keys.

### Environment sampling and export

[GPUScene](../GPUScene/Textures.cpp) currently publishes one environment texture for the sharp sky, path tracing, baking and roughness-filtered reflections. [Infinite-light sampling](../Shaders/ILight.slang) takes the CDF dimensions from that 2D texture and evaluates its PDF in latitude-longitude coordinates. A direct handle swap would break this contract.

For the first implementation, retain the sharp 2D HDRI and matching CDFs for background, path tracing and bake queries. Publish the filtered cube separately for raster IBL. Avoid keeping a second full GGX panorama. Account for the sharp image, both CDFs and the cube in memory comparisons. A later cube-only sampler would need matching direction sampling and PDF evaluation. Test azimuth and a small bright sun in both paths.

Optional **Export HDRI** can turn a local capture into a reusable 2:1 Radiance `.hdr`. Read scene-linear mip 0, reproject the cube if needed and reuse the [Editor HDR writer](../../../Editor/RenderImage.cpp). Exclude display exposure, tone mapping, APV normalization and box correction. Reimport through the normal environment pipeline to build fresh sampling data. The export retains the original capture's omission of the analytic sun disk.

## Validation

`ExampleRenderer_Probes --test` exercises capture orientation, emissive and sky radiance, box projection from offset receivers, a screen-space miss, the APV boundary, bounded gain and a black reference. `EditorDocumentHistory` covers authored and cooked round trips and rejects cooking a moved capture. FSCN 35 carries reflection probes. Scenes without them still cook as version 34.

For the proposed work, use a labeled axis pattern to check all six face centers, edge rotations and corners in the Inspector and renderer. Verify constant radiance, a high-contrast source across a seam, SH energy, mip selection and HDR export/reimport. Compare panorama and cube bakes at similar total ray budgets. A 256 × 128 panorama has 32,768 base texels, a 64² cube has 24,576 and a 128² cube has 98,304.

### Scene comparisons

At Lightwell's starting camera, a 128 × 64 capture at 1,024 samples per texel was compared with fresh captures under changed lighting. The comparison evaluated the bounded gain at the center of a 2 × 2 × 2 PRT field and weighted the panorama by solid angle. Scaling sky and lights to 15% gave about 2% relative RGB L1 error at the sharp mip. Rotating the sun 45° along its baked arc between keys gave 86% error at the sharp mip and 35% at mip 5. The correction tracked broad darkening while the captured sun patch stayed in place.

- In Lightwell, place a box around the main interior with APV disabled. Pan until a bright wall leaves the screen. Check its position and brightness through the transition from screen hit to probe and with screen tracing disabled.
- With normalization enabled, compare the bake lighting, a darker sky, and an intermediate sun direction on both a polished and a rough surface. Use a fresh capture at each test lighting as a reference. Check broad brightness separately from the position and color of the reflected window patch.
- Exercise an APV boundary, a near-black reference, an enclosed room with a lit wall, and a fixed emissive. Check for finite gain, a smooth return to the standalone capture, and a single direct sun highlight.

If the window test calls for an off-screen sun patch that actually moves, evaluate relighting captured albedo, normal, and depth with current sun visibility. That is a separate quality step with its own storage and update cost. [Ghost of Tsushima's probe relighting](https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html#/61)
