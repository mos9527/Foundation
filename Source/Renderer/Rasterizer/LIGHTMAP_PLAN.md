# Static SH lightmaps

**First working version.** The [desktop glTF example](../../../Examples/README.md#static-sh-lightmaps) bakes a single static SH atlas, saves it to `.flm` and exports RGB, directional and Unlit assets. The CPU exporter can run in a new process without initializing Vulkan. The Edit viewport uses the regular rasterizer. Persisting the bake, Play mode integration, chart-aware mips, denoising, compression and relighting remain future work.

## Editor lighting modes

The toolbar selects APV, Lightmap or Unlit. Bake and settings follow that selection. [Lightmap and Unlit](../../../Editor/Lightmapper.cpp) share one session-local result. Lightmap evaluates the SH field with the material and surface normal. Unlit shows the flattened diffuse and emission atlas. Play, still renders and saved scenes keep their existing lighting. Use [Contribute to baked GI](GI_CONTRIBUTORS_PLAN.md) to exclude individual lights or meshes without hiding them in the scene.

The Editor starts at 1024² with three bounces, adaptive surface cache training and guided adaptive gathering with feedback at 4096 to 8192 samples per covered texel. Preparation and resolve run on the import worker. During tracing the toolbar, Lightmapper and status bar report completed sample work. The ETA estimates work from completed chunks and can change as texels converge. Stop discards pending output. A successful bake replaces the previous preview in one step. Changes to baked scene inputs invalidate the preview.

## Lighting contract

Use world-space **RGB L1 SH** (four RGB coefficients) for static diffuse receivers. Follow the [probe basis](../Shaders/IMath.slang) and [probe lighting convention](../Shaders/ProbeSH.h). Store scene-linear irradiance divided by π, with cosine convolution already applied. Material diffuse reflectance, receiver emission, exposure, tone mapping and screen-space AO stay outside the lighting data.

For unit world-space shading normal `n`, evaluate the first four terms of `SHEvalBasis9` in Foundation order.

```text
F(n) = 0.28209479 C0 + 0.48860251 (Cy n.y + Cz n.z + Cx n.x)
diffuse = diffuseReflectance * max(0, F(n))
```

Also accumulate `Eref`, the cosine-weighted RGB response divided by π at the unperturbed interpolated shading normal `n0`, from the same paths. This gives RGB and directional exports a reference independent of L1 truncation. A narrow emitter can give a different value from `F(n0)`. Measure that error separately from quantization. Use the geometric normal for ray offsets and the surface side test.

Choose and record the lighting policy before tracing.

- **Indirect only** suits a renderer evaluating all direct light live. Exclude unscattered paths to the sky, emitters and analytic lights at the receiver. Preserve their contributions after a diffuse bounce. Provide direct sky visibility separately if the consumer needs it.
- **Full static diffuse** also includes direct contributions from the selected static sources. Use this for a complete unlit export. The consumer must skip the corresponding realtime contributions.

Record the included sources, sky treatment and receiver policy with the bake. Never add APV and LM estimates of the same paths. The Editor selects one diffuse GI source per view. Invalidate the field when baked lights, contributors, receiver transforms, UVs or relevant materials change.

## Layout and file versions

[FLM1](../../Resource/Lightmap.cpp) is little-endian. A 48-byte header stores eight 32-bit words (magic, version, square atlas size, binding count, samples, bounces, indirect flag and reserved), a 64-bit source fingerprint and a 64-bit payload checksum including the header prefix. Each 24-byte binding stores an imported instance index, mesh primitive index, UV scale and offset. Imported indices are meaningful only for the matching source and import order. The fingerprint includes geometry, UVs, world transforms, materials, texture data and lighting. The reader validates sizes, hashes, binding order and finite values.

Authored UV1 and grid placements keep FLM1. Legacy FLM2 stores one float32 UV per source corner and still exports `LightmapUV.bin`. [New generated layouts](../../../Asset/LightmapAtlas.cpp) use FLM3. Its eighth header word is zero. It stores only the per-instance bindings and texels. The source fingerprint covers the optimized, seam-split LOD0 and quantized UV1. The CLI recooks this mesh-local data from glTF for verification and export. Rebuild the field if the fingerprint changes.

Texels follow the bindings and any generated UVs in row-major order, with v=0 first. The four values below are interleaved per texel. The current format stores mip 0 only.

| Plane | Format | Contents | Bytes per texel |
|---|---|---|---:|
| 0 | RGB9E5 | Nonnegative RGB DC coefficient `C0` | 4 |
| 1 | RGBA16F | Signed RGB `Cy`, reference red | 8 |
| 2 | RGBA16F | Signed RGB `Cz`, reference green | 8 |
| 3 | RGBA16F | Signed RGB `Cx`, reference blue | 8 |

This uses Foundation's existing [RGB9E5 quantizer](../../Math/Quantize.hpp) for L0. Its unsigned mantissas would clip negative first-order coefficients. The GPU accumulates FP32 values. The CPU checks range, quantizes once and pads the quantized data. Defer any custom shared-exponent encoding until there is a measured error and bandwidth target.

The uncompressed planes cost **28 bytes per texel**, including `Eref` in the three available alpha channels. One 2048² atlas costs 112 MiB at mip 0 and about 149 MiB with a full chain. A 4096² atlas costs 448 MiB at mip 0 and about 597 MiB with mips. These figures exclude metadata and bake scratch. Start testing with a small atlas. Measure actual occupied texels, resident bytes, peak scratch and shader cost before picking shipping settings.

## Export from a completed bake

Emit scene-linear EXRs and a manifest describing atlas bindings, UV channel and origin, axis conversion, lighting policy, color space and units. Preserve the artist's material UVs. Reuse the matching source scene for normals, UV mappings and materials when needed. Reject mismatched geometry or material hashes. A standalone lighting atlas cannot recover receiver albedo or emission.

| Target | Conversion | Required inputs |
|---|---|---|
| Native SH | Save `.flm` and provide CPU sampling. | Baked field and receiver bindings |
| Non-directional | Export `Eref`. Multiply by diffuse reflectance once in the consuming shader. | Baked field |
| [Unlit](#direct-unlit-export) | Foundation combines the lighting with receiver materials in atlas space. | Full static diffuse bake and matching Foundation scene |
| Unity-style directional | Export `Eref` plus a dominant direction and rebalancing coefficient. | Baked field and matching `n0` in target space |

### Direct unlit export

Run the conversion in Foundation after baking or from a reloaded `.flm` and its matching scene. No DCC, custom consumer shader or additional path tracing is needed. A complete export requires full static diffuse lighting. For an indirect-only bake, report the missing direct contribution and offer the partial result only as a diagnostic.

1. Rasterize the receiver mesh again in atlas space at the requested **output** resolution. Use `atlasUV = UV1 * scale + offset` per instance. Recover UV0 and the tangent frame from each covered triangle. The first exporter uses bilinear level-zero sampling. A larger output preserves fine material detail even when the SH atlas is coarse. It cannot restore missing lighting detail.
2. Sample base color, metallic, normal and emission using the [raster material conventions](../Shaders/EPSGBuffer.slang). Use `Eref` for the unperturbed response. To bake normal-map detail, evaluate `max(0, F(nMapped))` at the world-space material normal, matching native SH shading. Select one response per material. Compute `baseColor * (1 - metallic) * response + emission` in linear space. Apply material factors once. Flag predominantly metallic and transmissive surfaces because the flattened image omits view-dependent reflections and refraction.
3. Dilate the finished color within chart gutters. Export a scene-linear HDR EXR plus atlas bindings first. For an SDR preview, apply the selected exposure and tone curve once and encode sRGB PNG. Record those choices independently of the lighting bake.

**Portable model.** Package the preview with a static GLB using [`KHR_materials_unlit`](https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Khronos/KHR_materials_unlit). Put the final atlas coordinates in the exported copy's `TEXCOORD_0`, splitting UV streams for instances with different placements. Bind the corresponding atlas as the base color texture, use a white factor and omit any vertex tint already baked into the image. Preserve source meshes and UVs. Verify in an independent viewer with unlit support.

Test repeated UV0 tiles, mirrored tangent frames, emissive details and two differently lit instances of one mesh. Compare the EXR with the corresponding diffuse-plus-emission reference before exposure, then check that an external viewer's scene lights do not shade the GLB again.

### Unity directional export

For Unity, expand the luminance of the unclamped SH response into `a + dot(b, n)`. Transform the linear term and normal to Unity world axes, including handedness. Start with `d = b / a` for positive, reliable DC. Limit its length below one and fall back to zero for dark or isotropic texels. Use a linear data texture and the [Unity decoder](https://github.com/Unity-Technologies/Graphics/blob/2022.3/staging/Packages/com.unity.render-pipelines.core/ShaderLibrary/EntityLighting.hlsl#L238).

```text
dir.rgb = quantize(0.5 + 0.5 * d)
dir.a   = quantize(0.5 + dot(n0, dir.rgb - 0.5))
decoded = Eref * (0.5 + dot(n, dir.rgb - 0.5)) / max(1e-4, dir.a)
```

Compute alpha from the RGB values decoded at the export precision. This limits gain error near grazing angles. Reduce directionality if the denominator approaches Unity's floor. The fit reproduces the reference at `n0` before texture filtering and encoding error. A single direction loses independent red, green and blue angular responses. Test opposing colored lights and grazing normals. Validate in Unity with `Mesh.uv2`, `LightmapSettings.lightmaps`, `Renderer.lightmapIndex` and `Renderer.lightmapScaleOffset`. Check the target importer, HDR decode and scene reload. Shadowmask data and mixed-light channel assignment are outside v1.

## Current implementation and validation

[Receiver preparation](../../../Asset/Lightmap.cpp) keeps authored UV1 when present. With no UV1, or with `--unwrap`, the lightmap cook runs xatlas on optimized FP32 LOD0 once per mesh. Its index remap splits vertices on chart seams before clustering and position quantization. UV1 uses a separate UNORM16×2 stream sharing vertex IDs with the 16-byte FQVertex. The Editor caches one raster-only geometry variant per immutable source. It keeps the original geometry for APV, ray queries and baking. The variant uses the same GPUScene primitive pool and skips BLAS construction.

[Mesh cooking](../../../Asset/LightmapAtlas.cpp) schedules uncached sources in descending triangle count. The Editor uses its import workers for UV generation and geometry packing. The caller and xatlas workers share one budget of up to eight threads. Large meshes can use extra threads for chart generation. Each job writes to its original mesh slot, so the serial rectangle pack still visits instances in scene order.

[Raster culling and drawing](../Shaders/ICommon.slang) use a per-view table indexed by the live instance ID. Each row gives the variant's primitive offset and UV scale and bias. Changing the visibility of an excluded object rebuilds this table without invalidating the bake. Both mesh shaders and indirect vertex draws send atlas UVs to [the GBuffer fragment shader](../Shaders/EPSGBuffer.slang). It applies the normal map, evaluates the bilinearly filtered SH and adds the reflected diffuse to emission in RT2. The device-local atlas includes a packed Unlit color alongside each SH record, for a total of 32 bytes per texel in the viewport.

For a full bake, [direct lighting](../Shaders/IRasterLights.slang) skips the diffuse lobe of contributing lights on receivers. Specular and excluded lights remain live. Excluded meshes retain direct lighting and sky ambient. APV and screen-space diffuse GI are disabled in the lightmapped view. Unlit and Lighting only bypass live lighting. All three use the viewport's post-processing stack. The atlas inspector and standalone exports operate on the bake before camera effects.

The skyline packer assigns one unrotated rectangle per receiver. It searches for a common texel density using world-space area, local UV utilization and a minimum allocation for small meshes with many charts. Each rectangle has a two-texel outer gutter. Internal chart gutters scale with the rectangle, so a low-resolution bake may still merge small islands. The EXR companion mesh (`Receivers.glb`) stores final atlas coordinates as UV1. The standalone Unlit GLB stores those coordinates as UV0.

Rasterization checks range, nonzero UV area and center overlap, and reconstructs position, both normals and UV0. A center hit takes priority over a conservative edge sample. The latter covers narrow chart tips and subpixel bevels. The two-texel dilation assumes adequate chart gutters. It cannot detect every subpixel overlap or repair chart seams.

### Diffuse transport and sampling

[Probe and lightmap tracing](../Shaders/IBakeSurfaceCache.h) share the spatial hash, first-hit demodulation, bounce limits, emissive MIS and the diffuse continuation. Each bake owns a separate temporary table. The [lightmap shader](../Shaders/ECSLightmap.slang) uses the receiver normal and the current hemisphere PDF for first-segment MIS. It projects L0 and L1 with cosine convolution factors 1 and 2/3 and integrates the cosine reference separately.

With **Diffuse surface cache**, all covered texels initially trace 64 paths each. The hash uses world-space position, instance and oriented geometric normal. The automatic cell width is the receiver bounding-box diagonal divided by 192. The static RGB table holds 524288 slots, with an extra four hit records per slot for adaptive training. Each occupied cell can resume cosine sampling at those hits in blocks of 64 until its relative standard error reaches 5% or it has received 1024 additional paths. Black cells stop exploring once they have at least 256 samples. Disabling adaptive training skips refinement. Zero bounces bypass the cache.

The whole table freezes before gathering. At the first hit, the shader evaluates emission and local direct lighting and applies the local diffuse albedo to the cached continuation. A hit must clear one cell diagonal along both the receiver and facing geometric normals. Back faces, grazing contacts, and missing or sparse entries (fewer than 32 paths) trace normally. Reuse can smooth real spatial changes or leak between nearby surfaces on a single instance. Smaller cells trade reuse for spatial accuracy. Disable the cache, guided gathering and adaptive gathering to reproduce the original fixed reference.

**[Guided gather](../Shaders/ILightmapGuide.h)** is on by default. See the [path guiding experiments](PATH_GUIDED_BAKE_PLAN.md) for planned extensions. It learns only the first direction from each texel. The first 64 gather paths cover an 8 × 8 equal-solid-angle grid in local z and azimuth. They contribute to the lightmap at their original uniform PDF. The guide learns the squared RGB length of incident radiance, including any cached continuation, before projection and without the independent light sample at the receiver. Budgets of 64 or fewer paths keep the original shader.

The next block pools pilot bins within each aligned run of 32 rasterized tasks, requiring a geometric normal dot product above 0.99 and distance within 1/64 of the receiver bounds diagonal. These are candidate neighbors in upload order, so pooling can be sparse at triangle and chunk boundaries. A separable [1, 6, 1] filter smooths squared radiance over directions before taking the square root. The sampling density mixes 75% of this distribution with 25% uniform, falling back to uniform for an empty pilot. A missed bright direction still has support. This does not guarantee its discovery before adaptive termination.

With feedback disabled, the marginal and conditional CDFs stay frozen for subsequent blocks. Both coordinates are remapped inside their selected intervals. The actual PDF weights the SH and cosine estimates and enters both sides of emissive MIS. The guide leaves DSC training, later bounces and probe sampling unchanged. Stable task indices survive compaction, and the pilot and CDF scratch space costs 4.25 MiB per 8192-task chunk, reused across the atlas. No guide data enters the FLM file.

**Guide feedback** is on by default when gathering is guided. At 256, 1024 and 4096 cumulative samples, surviving tasks pool the latest complete snapshots and rebuild their CDFs for the next block. Each guided path contributes its squared RGB length divided by the density relative to uniform, using the bin and PDF that generated the path. The first 64 samples have unit relative density. The independently sampled light at the receiver stays outside these moments. No feedback is collected beyond the last usable update.

During a rebuild, a group reads its neighbors' snapshots and writes only its own private cumulative sums. The dispatch before each rebuild publishes those sums, including the latest 64 rays, under stable task indices. The accumulation buffer barrier makes the snapshots visible to the next dispatch. Retired texels retain their last published statistics. This uses 2 MiB of extra storage per 8192-task chunk. The estimator still averages all paths equally after applying their own PDF and MIS weights.

**Adaptive gather** uses independently randomized 64-path blocks covering the full hemisphere. The GPU tests the standard error of L0, joint L1 and the reference RGB against a relative target (1% in the Editor) with an absolute floor (0.00005) after the minimum and at least four complete blocks. All three estimates must pass. These tests measure gather noise conditional on the frozen cache. They cannot detect spatial bias or missed rare contributions. Each texel is normalized by its actual path count. The serialized sample setting remains the upper bound, while the Editor reports actual mean samples, capped texels and the fraction of gather paths that reused a surface.

The optional live diagnostics reuse each chunk's existing readback. Training and gathering update a 32 × 32 grid in atlas coordinates. Refinement scans hash slots and reports a histogram of occupied cells by extra 64-path blocks. For RGB sum S, sum of squared RGB lengths Q and n paths, the squared relative standard error per nonblack cell is max(0, nQ − |S|²) / ((n − 1)|S|²). A final check distinguishes cells that passed on the last block from those still over target. Empty slots and zero-energy cells count separately. Stage times include host polling between submissions and exclude pipeline setup and atlas resolution.

With adaptive gather or surface caching, the Editor retains eight diagnostic bytes per atlas pixel for sample count, convergence, reuse rounded to 0.1% and the largest standard error divided by its allowed error across L0, L1 and Eref. Each allowed error is the larger of the absolute floor and target RSE times the norm of the corresponding mean. A partial last block or insufficient complete blocks leave the final estimate unavailable. These diagnostics stay out of FLM files.

The [scheduler](LightmapBake.cpp) processes up to 8192 texels per chunk, with eight 64-lane dispatches per submission. It shares the [indirect queue](BakeScene.hpp) with APV. Only active texels move to the next round. Adaptive submissions wait for the live counts and fixed batches can queue two submissions. Editor polling and blocking CLI bakes use the same scheduler.

[The integration test](../../../Examples/Renderer/TestLightmap.py) checks unit-sky energy, signed lobes, guided gathering against analytic reflector and emitter integrals, adaptive retirement, cache refinement and reuse against an uncached reference, dispatch boundaries, a second-process export, GLB UVs, corruption, stale sources, automatic packing, repeated and mirrored instances, UV persistence, generated GLB indices and the authored layout path. Follow-up checks include chart seam error, a black enclosure, full Unity import, HDR decode and quality at equal wall time with optional offline denoising.

## Time of day

The spatial representation and the lighting update policy are independent. With fixed geometry, visibility and materials, diffuse transport is linear in source radiance. Blending linear SH coefficients before clamping gives the response to a crossfade of two lighting inputs. A rotating sun follows a different path. Two baked shadow edges can coexist during a crossfade.

Keep moving direct sunlight and its shadows live. For a later experiment, separate invariant lighting from changing sky and sun bounce. Bake the invariant sources into the LM and resolve only the complementary sources through [APV](APV_PLAN.md). Use explicit source masks, a shared lighting convention and matching dynamic-receiver coverage before combining the fields. Compare against fresh bakes at intermediate sun angles, including a narrow window.

[Horizon Zero Dawn](https://80.lv/articles/horizon-zero-dawn-interview-with-the-team) blended four sun-bounce states in irradiance volumes, separately storing static lighting and sky visibility. [The Division](https://www.gdcvault.com/play/1023273/Global-Illumination-in-Tom-Clancy) used radiance transfer probes for changing lights. Both approaches can light receivers throughout space. Their update costs and approximation errors differ.
